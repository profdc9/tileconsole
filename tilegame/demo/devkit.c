/* SPDX-License-Identifier: MIT */
/*
 * The development kit on the board: the Lua environment (lua/tl_env.c, Lua 5.4) and the editor (TDE) in one program, on the files of the SD card (/sd; a RAM disk if there is
 * no usable card). EDIT at the Lua prompt runs TDE on the file; leaving TDE comes back to Lua with the program loaded again. A USB keyboard is needed.
 *
 * Both want more stack than the 4 KB core 0 has (TDE keeps path-sized buffers in its functions), so everything runs on a stack of its own in ordinary RAM.
 *
 * On the desktop (no DEVKIT_BOARD) it is the same program: /sd is a folder of the host (the first argument, default ./devkit_files), the editor's configuration
 * comes from tde/config of the source tree the first time (run from the tilegame directory), and the window is SDL's.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef DEVKIT_BOARD
#include "psram.h"
#include "pool.h"

#include "tdealloc.h"
#include "pico/time.h"
#if PLAT_USB_HID
#include "usblog_board.h"
#ifdef TUSB_LOG
#include "tusblog.h"
#endif
#endif
#include <malloc.h>
#include <unistd.h>
#endif

#include "platform.h"
#include "tde_os.h"
#include "tg_text.h"
#include "tilefs.h"
#include "snd.h"
#include "tilegfx.h"
#include "tl_env.h"

#ifdef DEVKIT_BOARD
#include "embedded.h"
#include "fs_fat.h"
#include "sd_spi_pico.h"
#define SD_HZ 12500000u
#define STACK_BYTES (48 * 1024)
#else
#include <SDL.h>
#include <sys/stat.h>
#include <sys/types.h>
FILE *__real_fopen(const char *name, const char *mode);
int __real_mkdir(const char *path, mode_t mode);   /* the C library's own (the editor's fopen is answered from tilefs) */
#endif

#ifdef DEVKIT_BOARD
/* The text screen (4 KB) is kept where core 0's start-up stack was, in SCRATCH_Y: main moves to the stack below before devkit() runs and
 * nothing goes back to the old one, so the bank would otherwise stand idle. */
extern char __StackBottom[], __StackTop[];
static tg_text_t *screen_p;
#define screen (*screen_p)
#else
static tg_text_t screen;
#endif
static tg_t g;
/* The sound engine (tilesnd): Lua's sound functions queue commands to it, the platform's audio thread (core 1 on the board) mixes. */
static snd_t sound;
#ifdef DEVKIT_BOARD
#include "pico.h"
#define AUDIO_HOT(f) __not_in_flash_func(f)   /* (core 1 calls it 750 times a second, next to the scanout: not through the XIP cache) */
#else
#define AUDIO_HOT(f) f
#endif
static void AUDIO_HOT(audio_cb)(int16_t *lr, int frames, void *user)
{
    (void)user;
    snd_render(&sound, lr, frames);
}
#ifdef DEVKIT_BOARD
static tl_env_t *env_p;   /* (in the PSRAM: it holds the program text) */
#define env (*env_p)
#else
static tl_env_t env;
#endif
#ifdef DEVKIT_BOARD
static fs_fat_t fat;
static fs_ram_t ram;
#define RAM_DISK_BYTES (96 * 1024)
static bool psram_ok;
static uint8_t *ram_disk;
static size_t ram_disk_bytes;
static pool_t *pool;   /* Lua's memory beyond its share of SRAM, and the editor's (it needs about 1 MB, and only while it runs) */
static sd_spi_pico_t port;
static sd_spi_t sd;
static uint8_t stack[STACK_BYTES] __attribute__((aligned(8)));
#else
static fs_posix_t host;
static const char *host_dir = "devkit_files";
void plat_sdl_window_scale(int scale);   /* sdl/plat_sdl.c */
#endif

#ifdef DEVKIT_BOARD
#include "hardware/structs/powman.h"
#include "hardware/structs/watchdog.h"
#include "hardware/watchdog.h"
#include "pico/time.h"

/* What the previous run left in the watchdog scratch registers (they survive the reset): a hard fault (where) or the crumb of how far the editor got (a hang is
 * caught by the platform layer's monitor, which resets the board). Scratch 0 to 3 are the hang monitor's and the fault's, 5 is the crumb. */
#define FAULT_MAGIC 0x464C5421u   /* "FLT!" */
#define CRUMB_MAGIC 0xC4000000u

void tde_crumb(unsigned id)
{
    watchdog_hw->scratch[5] = CRUMB_MAGIC | id;
}

#define KICKSTART_UI_MAGIC 0x17F00FFFu   /* frank-kickstart's "show the launcher" request */

/* The watchdog scratch registers as this run found them, copied before anything can clear or use them (SCRATCH shows them);
 * a firmware that ran before this one can leave a note there, and they survive a reset but not a power cycle. */
static uint32_t scratch_at_start[8];
static uint32_t watchdog_reason_at_start, watchdog_ctrl_at_start;   /* why the chip last reset, and whether the watchdog was armed */
static uint32_t chip_reset_at_start;                                /* the power manager's own record of what reset the chip */
static void __attribute__((constructor(101))) save_scratch_at_start(void)
{
    for (int i = 0; i < 8; i++)
        scratch_at_start[i] = watchdog_hw->scratch[i];
    watchdog_reason_at_start = watchdog_hw->reason;
    watchdog_ctrl_at_start = watchdog_hw->ctrl;
    chip_reset_at_start = powman_hw->chip_reset;
}

/* A line for the first screen: what reset the chip, as the power manager recorded it. A reset that our own code makes (a hang, a panic, a fault,
 * BYE) goes through the watchdog; power-on, brown-out and the RUN pin come from outside the program, so a reset with no note about the last run and
 * one of those here was not the program's doing. */
static const char *reset_note(void)
{
    static const struct { uint32_t bit; const char *name; } causes[] = {
        {POWMAN_CHIP_RESET_HAD_POR_BITS, "power-on (the supply was off, or fell low enough to restart the chip)"},
        {POWMAN_CHIP_RESET_HAD_BOR_BITS, "BROWN-OUT (the core supply dipped)"},
        {POWMAN_CHIP_RESET_HAD_RUN_LOW_BITS, "the RUN pin (the reset button)"},
        {POWMAN_CHIP_RESET_HAD_GLITCH_DETECT_BITS, "the glitch detector"},
        {POWMAN_CHIP_RESET_HAD_DP_RESET_REQ_BITS, "the debugger"},
        {POWMAN_CHIP_RESET_HAD_HZD_SYS_RESET_REQ_BITS, "a system reset request"},
        {POWMAN_CHIP_RESET_HAD_RESCUE_BITS, "a rescue reset"},
        {POWMAN_CHIP_RESET_HAD_SWCORE_PD_BITS, "the core power domain switching off"},
        {POWMAN_CHIP_RESET_HAD_WATCHDOG_RESET_PSM_BITS | POWMAN_CHIP_RESET_HAD_WATCHDOG_RESET_SWCORE_BITS | POWMAN_CHIP_RESET_HAD_WATCHDOG_RESET_POWMAN_BITS |
             POWMAN_CHIP_RESET_HAD_WATCHDOG_RESET_POWMAN_ASYNC_BITS,
         "the watchdog"},
    };
    static char text[200];
    size_t at = (size_t)snprintf(text, sizeof text, "Reset by");
    int n = 0;
    for (size_t i = 0; i < sizeof causes / sizeof *causes && at < sizeof text; i++)
        if (chip_reset_at_start & causes[i].bit)
            at += (size_t)snprintf(text + at, sizeof text - at, "%s %s", n++ ? "," : ":", causes[i].name);
    if (!n && at < sizeof text)
        at += (size_t)snprintf(text + at, sizeof text - at, ": nothing recorded (%08lX)", (unsigned long)chip_reset_at_start);
    if (at < sizeof text)
        snprintf(text + at, sizeof text - at, ".\n");
    return text;
}

void devkit_fault(uint32_t *frame)
{
#if PLAT_USB_HID
    usblog(USBLOG_EV_FAULT, 0, frame[6], frame[5], *(volatile uint32_t *)0xE000ED28u, 0);
    usblog_close_run(USBLOG_CLOSED_FAULT);
#endif
    watchdog_hw->scratch[0] = FAULT_MAGIC;
    watchdog_hw->scratch[1] = frame[6];                              /* the instruction */
    watchdog_hw->scratch[2] = frame[5];                              /* the caller */
    watchdog_hw->scratch[3] = *(volatile uint32_t *)0xE000ED28u;     /* the fault status (CFSR) */
    watchdog_hw->scratch[6] = *(volatile uint32_t *)0xE000ED38u;     /* the bus fault address (BFAR) */
    watchdog_hw->scratch[7] = frame[0];
    watchdog_reboot(0, 0, 0);
    for (;;) {}
}

void __attribute__((naked)) isr_hardfault(void)
{
    __asm volatile("tst lr, #4\n\tite eq\n\tmrseq r0, msp\n\tmrsne r0, psp\n\tb devkit_fault\n");
}

/* A line for the first screen about how the previous run ended, if it did not end by itself; clears what it read. */
static const char *last_run_note(void)
{
    static char text[200];
    const uint32_t magic = watchdog_hw->scratch[0], crumb = watchdog_hw->scratch[5];
    text[0] = 0;
    if (magic == FAULT_MAGIC)
        snprintf(text, sizeof text, "Last run: HARD FAULT at %08lX from %08lX, CFSR %08lX BFAR %08lX R0 %08lX, after step %lu.\n", (unsigned long)watchdog_hw->scratch[1],
                 (unsigned long)watchdog_hw->scratch[2], (unsigned long)watchdog_hw->scratch[3], (unsigned long)watchdog_hw->scratch[6], (unsigned long)watchdog_hw->scratch[7],
                 (unsigned long)(crumb & 0xFFFF));
    else if ((crumb & 0xFF000000u) == CRUMB_MAGIC && (magic == 0x48414E47u || magic == 0x50414E49u))
        snprintf(text, sizeof text, "Last run: %s, after step %lu.\n", magic == 0x48414E47u ? "HUNG" : "PANIC", (unsigned long)(crumb & 0xFFFF));
    watchdog_hw->scratch[5] = 0;
    if (magic == FAULT_MAGIC)
        watchdog_hw->scratch[0] = 0;
    return text[0] ? text : NULL;
}
#endif

static void show(void)
{
    plat_present(&g);
}

static void frame(void)
{
    plat_wait_frame();
    plat_present(&g);
}

static unsigned buttons(int player, int kind)
{
    return kind == 0 ? plat_buttons(player) : kind == 1 ? plat_buttons_pressed(player) : plat_buttons_released(player);
}

#ifdef DEVKIT_BOARD
size_t plat_video_report(char *buf, size_t size);   /* board/plat_board.c: the video watch's log */
uint32_t plat_video_restarts(void);
void plat_video_counts(uint32_t *late_lines, uint32_t *pump_us);   /* lines the scanout found not ready, and the longest audio pump, since power on */
#endif
static void plat_activity_hook(int what)
{
    plat_activity((unsigned)what);
}

#ifdef DEVKIT_BOARD
/* The game's memory (and the sound's: songs, samples): what the display reads in the C library's heap (SRAM), the rest in the PSRAM pool if there is
 * one. Lua's memory is in both places too (lua_alloc), and Lua collects its garbage only when its own memory runs short: so when there is no room
 * here, Lua collects (what a failed program left, say) and this tries again. */
static void *raw_game_alloc(size_t n, int fast)
{
    return fast || !pool ? malloc(n) : pool_malloc(pool, n);
}

static void *game_alloc(size_t n, int fast)
{
    void *p = raw_game_alloc(n, fast);
    if (!p && env_p) {
        tl_env_collect(&env);
        p = raw_game_alloc(n, fast);
    }
    return p;
}

static void game_release(void *p)
{
    const uintptr_t b = (uintptr_t)p;
    if (pool && b >= (uintptr_t)PSRAM_BASE && b < (uintptr_t)PSRAM_BASE + psram_size())
        pool_free(pool, p);
    else
        free(p);
}
#endif

static void idle(void)
{
    frame();
}

#ifdef DEVKIT_BOARD
/* Mounts what holds the files at /sd; returns a line for the first screen if it is not the card. */
static const char *mount_files(void)
{
    sd_spi_pico_init(&port, &sd, spi0, SD_SPI_PICO_EMUBOARD2350, SD_HZ);
    const int e = fs_fat_init(&fat, 0, &sd_spi_dev, &sd);
    if (e == 0 && fs_mount("sd", &fs_fat_ops, &fat) == 0)
        return NULL;
    static char why[100];
    snprintf(why, sizeof why, "No usable SD card (%s): the files are in RAM and are lost at power off.\n", fs_strerror(e < 0 ? e : FS_EIO));
    fs_fat_done(&fat);
    if (ram_disk)
        fs_ram_init(&ram, ram_disk, ram_disk_bytes);
    else if ((ram_disk = malloc(RAM_DISK_BYTES)) != NULL)   /* (no PSRAM: taken from the heap, and only when it is used) */
        fs_ram_init(&ram, ram_disk, RAM_DISK_BYTES);
    fs_mount("sd", &fs_ram_ops, &ram);
    return why;
}

#if PLAT_USB_HID && USBLOG && defined(DEVKIT_BOARD)
static void write_chunk(void *ctx, const void *data, size_t size)
{
    int *fd = ctx;
    if (*fd >= 0 && fs_write(*fd, data, size) != (int)size)
        *fd = -1;
}

/* Writes a USB log to the next free /sd/usblogNN.bin (tools/usblog_decode.py reads it); returns the path, or NULL if it could not be written. */
static const char *write_usblog(const usblog_t *ring)
{
    static char path[32];
    fs_stat_t st;
    int n = 0;
    while (n < 100) {
        snprintf(path, sizeof path, "/sd/usblog%02d.bin", n);
        if (fs_stat(path, &st) != 0)
            break;
        n++;
    }
    const int fd = n < 100 ? fs_open(path, FS_WRONLY | FS_CREAT | FS_TRUNC) : -1;
    int out = fd;
    if (fd >= 0) {
        usblog_serialize(ring, write_chunk, &out);
        fs_close(fd);
    }
#ifdef TUSB_LOG
    if (fd >= 0 && out >= 0) {   /* TinyUSB's own debug text, as /sd/tusbNN.txt with the same number */
        char tpath[32];
        snprintf(tpath, sizeof tpath, "/sd/tusb%02d.txt", n);
        const int tfd = fs_open(tpath, FS_WRONLY | FS_CREAT | FS_TRUNC);
        if (tfd >= 0) {
            static char buf[512];
            size_t off = 0, got;
            while ((got = tusblog_read(off, buf, sizeof buf)) > 0 && fs_write(tfd, buf, got) == (int)got)
                off += got;
            fs_close(tfd);
        }
    }
#endif
    return fd >= 0 && out >= 0 ? path : NULL;
}

/* If the previous run ended in a hang, a panic or a fault, its USB log is saved; returns a line for the screen. */
static const char *save_usblog(void)
{
    const usblog_t *old = usblog_saved();
    if (!old)
        return NULL;
    static char text[160];
    static const char *const how[] = {"?", "hung", "panicked", "faulted"};
    const char *why = old->closed < 4 ? how[old->closed] : how[0];
    const char *path = write_usblog(old);
    if (path)
        snprintf(text, sizeof text, "The last run %s: its %u USB events are in %s.\n", why, (unsigned)usblog_count(old), path);
    else
        snprintf(text, sizeof text, "The last run %s, and its USB log could not be saved.\n", why);
    usblog_saved_free();
    return text;
}
#endif

/* The editor's configuration into /sd/tde the first time (it looks there: TDEHOME). */
static void install_config(void)
{
    fs_stat_t st;
    if (fs_stat("/sd/tde/tde.cfg", &st) == 0)
        return;
    fs_mkdir("/sd/tde");
    for (const embedded_file_t *f = devkit_config_files; f->name; f++) {
        char path[64];
        snprintf(path, sizeof path, "/sd/tde/%s", f->name);
        const int fd = fs_open(path, FS_WRONLY | FS_CREAT | FS_TRUNC);
        if (fd >= 0) {
            fs_write(fd, f->data, f->size);
            fs_close(fd);
        }
    }
}
#else
static const char *mount_files(void)
{
    __real_mkdir(host_dir, 0777);
    if (fs_posix_init(&host, host_dir) != 0 || fs_mount("sd", &fs_posix_ops, &host) != 0) {
        static char why[200];
        snprintf(why, sizeof why, "Cannot use the folder %s.\n", host_dir);
        return why;
    }
    return NULL;
}

static void install_config(void)
{
    static const char *const names[] = {"tde.cfg", "tde.hlp", "tde.shl"};
    static char data[100000];
    fs_stat_t st;
    if (fs_stat("/sd/tde/tde.cfg", &st) == 0)
        return;
    fs_mkdir("/sd/tde");
    for (size_t i = 0; i < sizeof names / sizeof *names; i++) {
        char host_path[100], path[100];
        snprintf(host_path, sizeof host_path, "tde/config/%s", names[i]);
        snprintf(path, sizeof path, "/sd/tde/%s", names[i]);
        FILE *fp = __real_fopen(host_path, "rb");
        if (!fp) {
            fprintf(stderr, "no %s: the editor starts without its configuration files\n", host_path);
            return;
        }
        const size_t n = fread(data, 1, sizeof data, fp);
        fclose(fp);
        const int fd = fs_open(path, FS_WRONLY | FS_CREAT | FS_TRUNC);
        if (fd >= 0) {
            fs_write(fd, data, n);
            fs_close(fd);
        }
    }
}
#endif

static int get_char(void)
{
#ifndef DEVKIT_BOARD
    if (plat_quit_requested())
        exit(0);
#endif
    return plat_getchar();
}

/* The two ways of reading the keyboard (typed characters, key presses) each keep what the other one was given: when one program hands over to the other, what is
 * still queued is what was typed to the first one, and is thrown away. */
static void drain_keys(void)
{
    plat_key_event_t ev;
    while (plat_getkey(&ev)) {}
    while (plat_getchar() >= 0) {}
}

#ifndef DEVKIT_BOARD
void tde_crumb(unsigned id) { (void)id; }
#endif

static void run_editor(const char *name)
{
    static char program[] = "/sd/tde/tde";
    static char file[TL_NAME_MAX + 5];
    char *args[3] = {program, NULL, NULL};
    int n = 1;
    snprintf(file, sizeof file, "%s", name);
    if (*file)
        args[n++] = file;
    plat_activity(3);
    tde_console_attach(&screen, show);
    tde_console_set_idle(idle);
    setenv("TDEHOME", "/sd/tde", 1);
    drain_keys();
    tde_crumb(10);
    tde_main(n, args);
    tde_crumb(11);
    plat_activity(1);
    drain_keys();
}

#ifdef DEVKIT_BOARD
static void *tde_get(size_t n) { return pool_malloc(pool, n); }
static void *tde_resize(void *p, size_t n) { return pool_realloc(pool, p, n); }
static void tde_put(void *p) { pool_free(pool, p); }
static long tde_avail(void) { return (long)pool_free_bytes(pool); }

static int in_psram(const void *p)
{
    const uintptr_t b = (uintptr_t)p;
    return pool && b >= (uintptr_t)PSRAM_BASE && b < (uintptr_t)PSRAM_BASE + psram_size();
}

/* Lua's memory: small blocks in SRAM while its share lasts (the PSRAM is reached through the same 16 KB cache as the code in flash: ordinary code is only a
 * few percent slower with everything there, but making strings is 2.7 times slower), the rest in the PSRAM pool. A block that grows past LUA_SMALL, or a
 * realloc when the share is used up, moves to the PSRAM; one that shrinks may move back. The SRAM share leaves room for the game's graphics, which must be in
 * SRAM. The SRAM blocks go through the SDK's malloc, whose mutex costs more than the allocation itself; the allocators were measured, and the ways around
 * that weighed, in lua/README.md (Speed). */
#ifndef LUA_SRAM_KB
#define LUA_SRAM_KB 64   /* (cmake -DLUA_SRAM_KB=n; 0 puts all of Lua's memory in the PSRAM) */
#endif
#define LUA_SRAM_SHARE (LUA_SRAM_KB * 1024)
#define LUA_SMALL 512
static size_t lua_sram;   /* what Lua has in SRAM */

static void *lua_alloc(void *ud, void *ptr, size_t osize, size_t nsize)
{
    (void)ud;
    if (!pool) {   /* no PSRAM: all of it in the heap */
        if (nsize == 0) {
            free(ptr);
            return NULL;
        }
        return realloc(ptr, nsize);
    }
    if (!ptr)
        osize = 0;   /* (for a new block Lua passes the kind of object there) */
    const int was_ps = ptr && in_psram(ptr);
    if (nsize == 0) {
        if (was_ps)
            pool_free(pool, ptr);
        else if (ptr) {
            free(ptr);
            lua_sram -= osize;
        }
        return NULL;
    }
    const size_t keep = osize < nsize ? osize : nsize;
    const size_t sram_after = lua_sram - (ptr && !was_ps ? osize : 0) + nsize;
    if (nsize <= LUA_SMALL && sram_after <= LUA_SRAM_SHARE) {
        void *q = ptr && !was_ps ? realloc(ptr, nsize) : malloc(nsize);
        if (q) {
            if (was_ps) {
                memcpy(q, ptr, keep);
                pool_free(pool, ptr);
            }
            lua_sram = sram_after;
            return q;
        }
    }
    void *q = was_ps ? pool_realloc(pool, ptr, nsize) : pool_malloc(pool, nsize);
    if (q && ptr && !was_ps) {
        memcpy(q, ptr, keep);
        free(ptr);
        lua_sram -= osize;
    }
    return q;   /* (NULL: the old block is as it was, as Lua wants) */
}

/* The PSRAM, after the self-test has used it: a quarter is the RAM disk (when there is no card), the rest is one pool for the
 * the Lua environment (its program text, and Lua's memory beyond its SRAM share) and the editor. Without PSRAM, everything stays in the C library's heap. */
static void setup_memory(void)
{
    static const tde_allocator_t from_pool = {tde_get, tde_resize, tde_put, tde_avail};
    const size_t size = psram_ok ? psram_size() : 0;
    if (size >= (1u << 20)) {
        uint8_t *base = PSRAM_BASE;
        const size_t quarter = size / 4;
        ram_disk = base;
        ram_disk_bytes = quarter;
        pool = pool_create(base + quarter, size - quarter);
        if (pool) {
            tde_state_set_allocator(&from_pool);
        }
    }
    env_p = pool ? pool_calloc(pool, 1, sizeof *env_p) : calloc(1, sizeof *env_p);
    if (!env_p)   /* (malloc does not panic in this build: this does, so the next start says what went wrong) */
        panic("no memory for the environment");
}

#define STACK_FILL 0xA5

/* the most the stack has been used: the lowest byte that is no longer the fill main() painted */
static size_t stack_peak(void)
{
    size_t free_bytes = 0;
    while (free_bytes < sizeof stack && stack[free_bytes] == STACK_FILL)
        free_bytes++;
    return sizeof stack - free_bytes;
}

extern char __HeapLimit;

/* STACK and HEAP at the Lua prompt */
static int board_info(const char *what, char *out, size_t size)
{
    if (!strcmp(what, "scratchmark")) {   /* a test pattern for the next run to find (does the launcher keep them?) */
        for (int i = 1; i < 8; i++)
            watchdog_hw->scratch[i] = 0xC0DE0000u | (unsigned)i;
        snprintf(out, size, "scratch 1-7 set to C0DE0001..C0DE0007; BYE, relaunch, SCRATCH");
        return 1;
    }
    if (!strcmp(what, "scratch")) {
        snprintf(out, size, "scratch at start: %08lX %08lX %08lX %08lX %08lX %08lX %08lX %08lX  wdog reason %lX ctrl %08lX  chip reset %08lX", (unsigned long)scratch_at_start[0],
                 (unsigned long)scratch_at_start[1], (unsigned long)scratch_at_start[2], (unsigned long)scratch_at_start[3], (unsigned long)scratch_at_start[4],
                 (unsigned long)scratch_at_start[5], (unsigned long)scratch_at_start[6], (unsigned long)scratch_at_start[7], (unsigned long)watchdog_reason_at_start,
                 (unsigned long)watchdog_ctrl_at_start, (unsigned long)chip_reset_at_start);
        return 1;
    }
    if (!strcmp(what, "stack")) {
#ifdef USBLOG_TEST_PANIC
        panic("usblog test %d\n", 42);   /* (a test build: the USB log must survive this and be saved at the next start) */
#endif
        snprintf(out, size, "stack: peak %u of %u bytes used", (unsigned)stack_peak(), (unsigned)sizeof stack);
        return 1;
    }
#if PLAT_USB_HID && USBLOG
    if (!strcmp(what, "usblog")) {   /* the log as it is now, for a problem that does not end in a reset */
        const usblog_t *live = usblog_live();
        const char *path = write_usblog(live);
        if (path)
            snprintf(out, size, "USB log: %u events saved in %s", (unsigned)usblog_count(live), path);
        else
            snprintf(out, size, "USB log: could not be saved");
        return 1;
    }
#endif
    if (!strcmp(what, "video")) {
        /* the report is made only for this command: its buffer comes from the PSRAM pool (the heap without one) and goes back after it is saved */
        const size_t bytes = 12288;
        char *report = pool ? pool_malloc(pool, bytes) : malloc(bytes);
        int ok = report != NULL;
        if (ok) {
            plat_video_report(report, bytes);
            const int fd = fs_open("/sd/VIDEO.LOG", FS_WRONLY | FS_CREAT | FS_TRUNC);
            ok = fd >= 0;
            if (ok) {
                const size_t n = strlen(report);
                ok = fs_write(fd, report, n) == (int)n;
                fs_close(fd);
            }
            if (pool)
                pool_free(pool, report);
            else
                free(report);
        }
        uint32_t late, pump_us;
        plat_video_counts(&late, &pump_us);
        snprintf(out, size, "video since power on: %lu picture restarts, %lu late lines, audio pump at most %lu us; %s", (unsigned long)plat_video_restarts(),
                 (unsigned long)late, (unsigned long)pump_us, ok ? "details saved in VIDEO.LOG" : report ? "VIDEO.LOG could not be saved" : "no memory for the report");
        return 1;
    }
    if (!strcmp(what, "heap")) {
        const struct mallinfo mi = mallinfo();
        const long system = (long)mi.fordblks + (long)(&__HeapLimit - (char *)sbrk(0));
        if (pool)
            snprintf(out, size, "heap: %ld bytes free in the PSRAM pool, %ld in the system heap; Lua has %lu of its %u in SRAM", (long)pool_free_bytes(pool), system,
                     (unsigned long)lua_sram, (unsigned)LUA_SRAM_SHARE);
        else
            snprintf(out, size, "heap: %ld bytes free in the system heap", system);
        return 1;
    }
    return 0;
}

#endif

/* Every 16 ms a running Lua program is made to look at the keys (Ctrl+C) and, with the game's picture up, to keep the machine going: on the board
 * from a timer interrupt, on the desktop from SDL's timer thread. */
#ifdef DEVKIT_BOARD
static repeating_timer_t tick_timer;
static bool lua_tick(repeating_timer_t *t)
{
    (void)t;
    tl_env_tick();
    return true;
}

static int start_ticks(void)
{
    return add_repeating_timer_ms(16, lua_tick, NULL, &tick_timer);
}
#else
static Uint32 lua_tick(Uint32 interval, void *param)
{
    (void)param;
    tl_env_tick();
    return interval;
}

static int start_ticks(void)
{
    return SDL_InitSubSystem(SDL_INIT_TIMER) == 0 && SDL_AddTimer(16, lua_tick, NULL) != 0;
}
#endif

static void devkit(void)
{
#ifdef DEVKIT_BOARD
    _Static_assert(sizeof(tg_text_t) <= 4096, "the text screen must fit in SCRATCH_Y");
    if ((size_t)(__StackTop - __StackBottom) < sizeof(tg_text_t))
        for (;;) {}
    screen_p = (tg_text_t *)__StackBottom;
    memset(screen_p, 0, sizeof *screen_p);
#endif
#ifdef DEVKIT_BOARD
    tl_hooks_t hooks = {.getchar = get_char, .frame = frame, .millis = plat_millis, .info = board_info, .wait_frame = plat_wait_frame,
                        .present = plat_present, .buttons = buttons, .mouse = plat_mouse, .set_mouse = plat_mouse_set_position,
                        .alloc = game_alloc, .release = game_release,
                        .activity = plat_activity_hook, .poll = plat_poll, .lua_alloc = lua_alloc};
#else
    tl_hooks_t hooks = {.getchar = get_char, .frame = frame, .millis = plat_millis, .wait_frame = plat_wait_frame, .present = plat_present,
                        .buttons = buttons, .mouse = plat_mouse, .set_mouse = plat_mouse_set_position, .poll = plat_poll};
#endif
#ifdef DEVKIT_BOARD
    static char note_copy[200];
    const char *last = last_run_note();   /* (before plat_init, which clears the hang report) */
    if (last)
        snprintf(note_copy, sizeof note_copy, "%s", last);
#endif
    if (!plat_init()) {
#ifdef DEVKIT_BOARD
        for (;;) {}
#else
        exit(1);
#endif
    }
    tg_text_load_cp437(&screen);
    tg_text_init(&screen);
    tg_init(&g);
    g.mode = TG_MODE_TEXT;
    g.text = &screen;
#ifdef DEVKIT_BOARD
    char psram_note[120];
    {
        const size_t sz = psram_size();
        if (sz) {
            uint32_t w = 0, r = 0;
            const uint32_t bad = psram_selftest(1, &w, &r);
            snprintf(psram_note, sizeof psram_note, "PSRAM: %u MB, %s (%u bad), write %u KB/s, read %u KB/s\n", (unsigned)(sz >> 20),
                     bad ? "FAILED" : "ok", (unsigned)bad, (unsigned)w, (unsigned)r);
            psram_ok = bad == 0;   /* (a memory that does not hold what is written to it is not used) */
        } else {
            snprintf(psram_note, sizeof psram_note, "PSRAM: none found\n");
        }
    }
    setup_memory();
#endif
    const char *note = mount_files();
    fs_chdir("/sd");
    install_config();
#if PLAT_USB_HID && USBLOG && defined(DEVKIT_BOARD)
    const char *usb_note = save_usblog();
#endif
    hooks.async_ticks = start_ticks();
    snd_init(&sound, PLAT_AUDIO_RATE);
    if (plat_audio_start(audio_cb, NULL))
        hooks.snd = &sound;
    tl_env_init(&env, &screen, &hooks);
#if PLAT_USB_HID && USBLOG && defined(DEVKIT_BOARD)
    if (usb_note)
        tg_console_puts(&env.con, usb_note);
#endif
    if (note)
        tg_console_puts(&env.con, note);
#ifdef DEVKIT_BOARD
    if (note_copy[0])
        tg_console_puts(&env.con, note_copy);
#endif
#ifdef DEVKIT_BOARD
    tg_console_puts(&env.con, psram_note);
    tg_console_puts(&env.con, reset_note());
#endif
    for (;;) {
        const int r = tl_env_run(&env);
        if (r == TL_EXIT_EDIT) {
            run_editor(env.edit_name);
            if (tl_env_load(&env, env.edit_name) < 0)
                env.path[0] = env.name[0] = 0;   /* (no program) */
            tg_console_puts(&env.con, "\n");
        } else {
#ifdef DEVKIT_BOARD
            /* FRANK Kickstart: its UI magic in scratch[0] makes its boot redirect show the launcher instead of
             * starting this firmware again. Flashed without Kickstart this is simply a restart. */
            tg_console_puts(&env.con, "Back to the launcher...\n");
            sleep_ms(300);
            watchdog_hw->scratch[0] = KICKSTART_UI_MAGIC;
            watchdog_reboot(0, 0, 0);
            for (;;) {}
#else
            break;
#endif
        }
    }
}

int main(int argc, char **argv)
{
#ifdef DEVKIT_BOARD
    (void)argc;
    (void)argv;
    /* the stack grows down from the top of the array; interrupt handlers use it too */
    uint8_t *top = stack + sizeof stack;
    memset(stack, STACK_FILL, sizeof stack);   /* (main is still on the boot stack) */
    __asm volatile("msr msp, %0\n\tbx %1\n" ::"r"(top), "r"(devkit) : "memory");
    __builtin_unreachable();
#else
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-2") || !strcmp(argv[i], "--double")) {
            plat_sdl_window_scale(2);
        } else if (!strcmp(argv[i], "--scale") && i + 1 < argc) {
            plat_sdl_window_scale(atoi(argv[++i]));
        } else if (argv[i][0] == '-' && argv[i][1]) {
            fprintf(stderr, "usage: devkit [-2 | --double | --scale 1..4] [folder]\n");
            return 1;
        } else {
            host_dir = argv[i];
        }
    }
    devkit();
    tl_env_close(&env);
    plat_shutdown();
    return 0;
#endif
}
