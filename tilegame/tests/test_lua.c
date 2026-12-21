/* SPDX-License-Identifier: MIT */
/* Tests of the Lua environment: it is typed at with scripted keys on a RAM disk and the screen and the files are looked at. */
#include <malloc.h>
#include <math.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "lua.h"
#include "platform.h"
#include "snd.h"
#include "tg_fonts.h"
#include "tg_text.h"
#include "tilefs.h"
#include "tl_env.h"

const char *__asan_default_options(void) { return "detect_leaks=0"; }

static int checks;
#define CHECK(cond)                                                          \
    do {                                                                     \
        checks++;                                                            \
        if (!(cond)) {                                                       \
            printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond);           \
            show();                                                          \
            exit(1);                                                         \
        }                                                                    \
    } while (0)

static tg_text_t screen;
static tl_env_t env;
static fs_ram_t disk;
static uint8_t pool[512 * 1024];

static int script[8192], script_len, script_pos, idle_frames;
static jmp_buf cut;
static int cut_armed;
static uint32_t now_ms;

static int presents;

/* The sound engine, and an audio thread played by the hooks: every frame, poll and frame wait mixes a block (the machine's thread would, now and then) */
static snd_t tsnd;
static int sound_on = 1;
static int audio_stalled;   /* the audio thread does not run (the machine's core 1 held up) */
static int16_t sbuf[2 * 4800];
static void pump(void)
{
    if (env.hooks.snd && !audio_stalled)
        snd_render(&tsnd, sbuf, 64);
}

static int get_char(void)
{
    if (script_pos >= script_len) {
        return -1;
    }
    idle_frames = 0;
    return script[script_pos++];
}

static int frame_while_game;   /* the text screen was put up while the game was on screen */
static int frame_text_kept;    /* ... and while the graphics were kept but not on screen (textmode) */
static int polls;              /* the poll hook was called (a program ran with the game's picture up) */

static void frame(void)
{
    pump();
    now_ms += 17;
    if (env.game_active)
        frame_while_game++;
    else if (env.game)
        frame_text_kept++;
    if (++idle_frames > 100000 && script_pos >= script_len && cut_armed)   /* (a running program calls this now and then too, and may run a while) */
        longjmp(cut, 1);
}

static uint32_t millis(void) { return now_ms += 1; }

static void poll_hook(void)
{
    pump();
    polls++;
    if (++idle_frames > 1000000 && script_pos >= script_len && cut_armed)
        longjmp(cut, 1);
}

static void show(void)
{
    for (int r = 0; r < 25; r++) {
        char row[81];
        for (int c = 0; c < 80; c++)
            row[c] = (char)(screen.cells[r * 80 + c] & 255);
        row[80] = 0;
        printf("|%s\n", row);
    }
}

static const char *row(int r)
{
    static char text[4][81];
    static int which;
    char *out = text[which = (which + 1) & 3];
    int n = 0;
    for (int c = 0; c < 80; c++)
        out[n++] = (char)(screen.cells[r * 80 + c] & 255);
    while (n > 0 && out[n - 1] == ' ')
        n--;
    out[n] = 0;
    return out;
}

static int shows(const char *text)
{
    for (int r = 0; r < 25; r++)
        if (strstr(row(r), text))
            return 1;
    return 0;
}

static int row_of(const char *prefix)
{
    for (int r = 0; r < 25; r++)
        if (!strncmp(row(r), prefix, strlen(prefix)))
            return r;
    return -1;
}

static int last_row_of(const char *prefix)
{
    int found = -1;
    for (int r = 0; r < 25; r++)
        if (!strncmp(row(r), prefix, strlen(prefix)))
            found = r;
    return found;
}

/* Keys: a character is itself, \n is Enter, ^A..^Z Ctrl, {NAME} others. */
static void type(const char *spec)
{
    static const struct { const char *name; int key; } names[] = {
        {"UP", PLAT_KEY_UP}, {"DOWN", PLAT_KEY_DOWN}, {"LEFT", PLAT_KEY_LEFT}, {"RIGHT", PLAT_KEY_RIGHT}, {"HOME", PLAT_KEY_HOME}, {"END", PLAT_KEY_END},
        {"ESC", 27}, {"BS", 8}, {"DEL", 127}, {"PGUP", PLAT_KEY_PAGEUP}, {"PGDN", PLAT_KEY_PAGEDOWN}, {"INS", PLAT_KEY_INSERT}, {"F1", PLAT_KEY_F(1)},
        {"F12", PLAT_KEY_F(12)}, {"F2", PLAT_KEY_F(2)}, {"F3", PLAT_KEY_F(3)}, {"F4", PLAT_KEY_F(4)}, {"F5", PLAT_KEY_F(5)}, {"DOT", 0x12E}, {"TAB", 9}, {"CR", 13}, {"NUL", 0}, {"FS", 28}, {"X128", 128}, {"X200", 0x200},
    };
    while (*spec) {
        int key = -1;
        if (*spec == '{') {
            const char *close = strchr(spec, '}');
            const size_t n = (size_t)(close - spec - 1);
            for (size_t i = 0; i < sizeof names / sizeof *names; i++)
                if (strlen(names[i].name) == n && !strncmp(spec + 1, names[i].name, n))
                    key = names[i].key;
            CHECK(key >= 0);
            spec = close + 1;
        } else if (*spec == '^' && spec[1] >= 'A' && spec[1] <= 'Z') {
            key = spec[1] - '@';
            spec += 2;
        } else {
            key = (unsigned char)*spec++;
        }
        CHECK(script_len < 8192);
        script[script_len++] = key;
    }
}

/* what the machine says about itself (STACK and HEAP); `info_on` off gives an environment without it */
static int info_on = 1;
static int test_info(const char *what, char *out, size_t size)
{
    if (!strcmp(what, "stack"))
        snprintf(out, size, "stack: peak 1234 of 4096");
    else if (!strcmp(what, "heap"))
        snprintf(out, size, "heap: 5678 free");
    else if (!strcmp(what, "usblog"))
        snprintf(out, size, "usblog: saved");
    else
        return 0;
    return 1;
}

/* the tile screen: a frame counter that moves by frame_jump at each wait, the last picture that was presented (as palette indices), and the buttons */
static int game_hooks_on = 1;
static int async_on;          /* ticks from a thread instead of the count hook */
static uint32_t game_frame;
static int frame_jump = 1;
static tg_t shown_g;
static uint8_t image[TG_HEIGHT][TG_WIDTH];
static unsigned held, went_down;
static int allocs, releases, fast_allocs;
static int press_b_after;   /* B is held from this many frames on (0: never): the example programs end when it is pressed */

static uint32_t t_wait_frame(void)
{
    pump();
    now_ms += 17;
    if (++idle_frames > 100000 && script_pos >= script_len && cut_armed)
        longjmp(cut, 1);
    game_frame += (uint32_t)frame_jump;
    if (press_b_after && game_frame >= 100 + (uint32_t)press_b_after)
        held |= PLAT_BTN_B;
    return game_frame;
}

static void t_present(const tg_t *g)
{
    presents++;
    shown_g = *g;
    for (int line = 0; line < TG_HEIGHT; line++)
        tg_render_line_indices(&shown_g, line, image[line]);
}

static unsigned t_buttons(int player, int kind)
{
    return player == 0 ? (kind == 0 ? held : kind == 1 ? went_down : 0) : 0;
}

/* the mouse: plat_mouse gives what the test puts in tmouse, and plat_mouse_set_position moves it there (kept on the screen, as the machine does); with
 * mouse_on 0 the environment has no mouse hooks */
static int mouse_on = 1;
static plat_mouse_t tmouse;
static int mouse_sets;

static plat_mouse_t t_mouse(void) { return tmouse; }

static void t_set_mouse(int x, int y)
{
    mouse_sets++;
    tmouse.x = (int16_t)(x < 0 ? 0 : x > TG_WIDTH - 1 ? TG_WIDTH - 1 : x);
    tmouse.y = (int16_t)(y < 0 ? 0 : y > TG_HEIGHT - 1 ? TG_HEIGHT - 1 : y);
}

static size_t lua_bytes;   /* what Lua has through the allocator hook */
static size_t shared_limit;   /* nonzero: the game's memory and Lua's share this much, as the board's PSRAM pool does (Lua's own does not fail) */
static int shared_collect;    /* ... and when it is full, the hook has Lua collect and tries again, as the devkit's game_alloc does */

static void *t_alloc(size_t n, int fast)
{
    if (shared_limit && lua_bytes + n > shared_limit && shared_collect)
        tl_env_collect(&env);
    if (shared_limit && lua_bytes + n > shared_limit)
        return NULL;
    allocs++;
    fast_allocs += fast;
    return malloc(n);
}

static void t_release(void *p)
{
    releases++;
    free(p);
}

static size_t lua_limit;   /* Lua's memory may not grow past this (0: no limit): it collects its garbage then, and tries again */
static size_t lua_peak;    /* the most it had (set to lua_bytes to start counting) */

static void *t_lua_alloc(void *ud, void *ptr, size_t osize, size_t nsize)
{
    (void)ud;
    if (ptr)
        lua_bytes -= osize;
    if (nsize == 0) {
        free(ptr);
        return NULL;
    }
    if (lua_limit && nsize > (ptr ? osize : 0) && lua_bytes + nsize > lua_limit) {
        if (ptr)
            lua_bytes += osize;
        return NULL;
    }
    void *p = realloc(ptr, nsize);
    if (p)
        lua_bytes += nsize;
    else if (ptr)
        lua_bytes += osize;
    if (lua_bytes > lua_peak)
        lua_peak = lua_bytes;
    return p;
}

/* A fresh environment (the program, the screen and the files are new). */
static void fresh(void)
{
    fs_reset();
    CHECK(fs_ram_init(&disk, pool, sizeof pool) == 0 && fs_mount("sd", &fs_ram_ops, &disk) == 0);
    fs_chdir("/sd");
    memset(&screen, 0, sizeof screen);
    tg_text_load_cp437(&screen);
    tg_text_init(&screen);
    tl_hooks_t hooks = {.getchar = get_char, .frame = frame, .millis = millis, .info = info_on ? test_info : NULL, .poll = poll_hook,
                        .lua_alloc = t_lua_alloc, .async_ticks = async_on};
    if (game_hooks_on) {
        hooks.wait_frame = t_wait_frame;
        hooks.present = t_present;
        hooks.buttons = t_buttons;
        hooks.alloc = t_alloc;
        hooks.release = t_release;
    }
    if (mouse_on) {
        hooks.mouse = t_mouse;
        hooks.set_mouse = t_set_mouse;
    }
    tmouse = (plat_mouse_t){.x = TG_WIDTH / 2, .y = TG_HEIGHT / 2};
    mouse_sets = 0;
    lua_bytes = 0;   /* (the state from before is not closed, as a cut may have left it half way: what it had does not count) */
    allocs = releases = fast_allocs = 0;
    snd_init(&tsnd, PLAT_AUDIO_RATE);
    hooks.snd = sound_on ? &tsnd : NULL;
    tl_env_init(&env, &screen, &hooks);
    game_frame = 100;
    press_b_after = 0;
    frame_jump = 1;
    presents = 0;
    polls = 0;
    held = went_down = 0;
    memset(image, 0xEE, sizeof image);
    script_len = script_pos = 0;
}

/* Runs the environment with what is in the script: the exit code if it left the prompt, -1 if the keys ran out. */
static int go(void)
{
    idle_frames = 0;
    cut_armed = 1;
    if (setjmp(cut)) {
        cut_armed = 0;
        return -1;
    }
    const int r = tl_env_run(&env);
    cut_armed = 0;
    return r;
}

static int put_data(const char *path, const void *data, size_t len)
{
    const int fd = fs_open(path, FS_WRONLY | FS_CREAT | FS_TRUNC);
    if (fd < 0)
        return fd;
    const int w = fs_write(fd, data, len);
    fs_close(fd);
    return w;
}

static int put_file(const char *path, const char *text) { return put_data(path, text, strlen(text)); }

static int file_is(const char *path, const char *text)
{
    char buf[4096];
    const int fd = fs_open(path, FS_RDONLY);
    if (fd < 0)
        return 0;
    const int n = fs_read(fd, buf, sizeof buf);
    fs_close(fd);
    return n == (int)strlen(text) && !memcmp(buf, text, (size_t)n);
}

static void test_basics(void)
{
    fresh();
    type("print(2 + 2)\n");
    CHECK(go() == -1);
    CHECK(strcmp(row(0), "TILEGAME LUA  " LUA_RELEASE) == 0);
    CHECK(strcmp(row(1), "Type HELP for the commands, or Lua at once.") == 0);
    CHECK(strcmp(row(3), "] print(2 + 2)") == 0 && strcmp(row(4), "4") == 0 && strcmp(row(5), "]") == 0);
    /* an expression is shown; variables stay from one line to the next; strings; integer and float division */
    type("x = 5\nx * x\n= \"ab\" .. \"cd\"\nb = \"x\"; print(b .. b)\nprint(7 / 2, 7 // 2, 7 % 2)\nprint(zz)\n");
    CHECK(go() == -1);
    CHECK(shows("25") && shows("abcd") && shows("xx") && shows("3.5     3       1") && shows("nil"));
    /* several values, and a function's results */
    type("CLS\n1, 2, \"three\"\nmath.max(3, 9, 4)\n");
    CHECK(go() == -1 && shows("1       2       three") && strcmp(row(row_of("] math.max") + 1), "9") == 0);
    /* a statement over several lines: the prompt is ">>" until it is finished */
    type("CLS\nfor i = 1, 3 do\nprint(i * 10)\nend\n");
    CHECK(go() == -1);
    CHECK(strcmp(row(1), ">> print(i * 10)") == 0 && strcmp(row(2), ">> end") == 0 && strcmp(row(3), "10") == 0 && strcmp(row(5), "30") == 0);
    type("CLS\nfunction sq(n)\nreturn n * n\nend\nsq(12)\n");
    CHECK(go() == -1 && shows("144"));
    type("CLS\ns = [[one\ntwo]]\nprint(#s)\n");     /* a long string that goes on */
    CHECK(go() == -1 && shows("7"));
    type("CLS\nif true then\n^Cprint(5)\n");        /* Ctrl+C gives up the unfinished statement */
    CHECK(go() == -1 && shows(">> ^C") && strcmp(row(3), "5") == 0);
    /* an error shows its message, and the prompt comes back */
    type("CLS\nprint(1 +)\n");
    CHECK(go() == -1);
    CHECK(shows("Error:") && shows("unexpected symbol") && last_row_of("]") > row_of("Error:"));
    type("CLS\nnothing()\n");
    CHECK(go() == -1 && shows("Error:") && shows("attempt to call a nil value (global 'nothing')"));
    type("CLS\nerror(true)\n");                     /* an error that is not a string */
    CHECK(go() == -1 && shows("Error: (the error is a boolean)"));
    /* a Lua name that is a command's word with something after it that makes it Lua is Lua */
    type("CLS\nlist = 7\nlist + 1\nrun = 3\nrun * 2\n");
    CHECK(go() == -1 && shows("8") && shows("6") && !shows("No program"));
    /* HELP and CLS */
    fresh();
    type("HELP\n");
    CHECK(go() == -1 && shows("Commands:") && shows("EDIT [file]") && shows("Anything else is Lua"));
    type("cls\n");
    CHECK(go() == -1 && strcmp(row(0), "]") == 0 && !shows("Commands:"));   /* cleared, and the prompt is at the top */
    type("ver\n");
    CHECK(go() == -1 && shows(LUA_RELEASE ", with 32-bit integers and floats"));
    type("math.maxinteger\n");
    CHECK(go() == -1 && shows("2147483647"));
    type("bye\n");
    CHECK(go() == TL_EXIT_BYE);
}

static const char hello_lua[] =
    "print(\"Hello, world\")\n"
    "for i = 1, 3 do\n"
    "  print(i * i)\n"
    "end\n"
    "kept = 42\n";

static void test_programs(void)
{
    fresh();
    CHECK(put_file("/sd/hello.lua", hello_lua) > 0);
    type("RUN\n");                                  /* nothing in memory yet */
    type("LOAD hello\nLIST\nRUN\n");
    CHECK(go() == -1);
    CHECK(shows("No program"));
    CHECK(shows("Loaded hello.lua, "));
    CHECK(row_of("   1  print(\"Hello, world\")") >= 0);
    CHECK(row_of("   2  for i = 1, 3 do") >= 0 && row_of("   3    print(i * i)") >= 0 && row_of("   4  end") >= 0);
    const int hello = row_of("Hello, world");
    CHECK(hello >= 0 && strcmp(row(hello + 1), "1") == 0 && strcmp(row(hello + 2), "4") == 0 && strcmp(row(hello + 3), "9") == 0 && strcmp(row(hello + 4), "Ready.") == 0);
    /* what the program left can be looked at from the prompt; RUN starts afresh, and NEW forgets it */
    type("kept\nx = 1\nRUN\nx\nNEW\nkept\n");
    CHECK(go() == -1);
    CHECK(strcmp(row(last_row_of("] kept") - 9), "42") == 0 || shows("42"));
    CHECK(strcmp(row(last_row_of("] x") + 1), "nil") == 0 && strcmp(row(last_row_of("] kept") + 1), "nil") == 0);
    type("RUN\n");
    CHECK(go() == -1 && last_row_of("No program") > last_row_of("] kept"));
    /* LIST ranges */
    type("LOAD hello.lua\nCLS\nLIST 2 3\n");
    CHECK(go() == -1);
    CHECK(row_of("   1  ") == -1 && row_of("   2  for i") >= 0 && row_of("   3    print") >= 0 && row_of("   4  ") == -1);
    type("CLS\nLIST 4\n");
    CHECK(go() == -1 && row_of("   4  end") >= 0 && row_of("   3  ") == -1);
    /* a program with a function, a list and a dictionary, a while loop and string functions */
    const char *rich =
        "local function fib(n)\n"
        "  if n < 2 then return n end\n"
        "  return fib(n - 1) + fib(n - 2)\n"
        "end\n"
        "print(fib(20))\n"
        "local l = {1, 2, 3}\n"
        "table.insert(l, 4)\n"
        "local t = \"\"\n"
        "for _, x in ipairs(l) do\n"
        "  t = t .. x .. \",\"\n"
        "end\n"
        "print(#l .. \" \" .. t)\n"
        "local d = {a = 1, b = 2}\n"
        "local n = 0\n"
        "for _ in pairs(d) do n = n + 1 end\n"
        "print(n)\n"
        "local s, i = \"\", 0\n"
        "while i < 5 do\n"
        "  s = s .. i\n"
        "  i = i + 1\n"
        "end\n"
        "print(s .. \" \" .. s:sub(1, 2) .. \" \" .. s:sub(3, 4))\n"
        "print(string.format(\"%5.2f|%d|%s\", 3.14159, 7, \"x\"))\n";
    CHECK(put_file("/sd/rich.lua", rich) > 0);
    type("CLS\nLOAD rich\nRUN\n");
    CHECK(go() == -1);
    const int out = row_of("6765");
    CHECK(out >= 0 && strcmp(row(out + 1), "4 1,2,3,4,") == 0 && strcmp(row(out + 2), "2") == 0 && strcmp(row(out + 3), "01234 01 23") == 0);
    CHECK(strcmp(row(out + 4), " 3.14|7|x") == 0 && strcmp(row(out + 5), "Ready.") == 0);
    /* a runtime error says where; the program stops and the prompt returns */
    CHECK(put_file("/sd/bad.lua", "print(1)\nprint(nothing(3))\nprint(2)\n") > 0);
    type("CLS\nLOAD bad\nRUN\n");
    CHECK(go() == -1);
    CHECK(shows("Error: bad.lua:2: attempt to call a nil value (global 'nothing')") && !shows("Ready.") && last_row_of("]") > row_of("Error:"));
    CHECK(row_of("1") >= 0 && row_of("1") < row_of("Error:") && row_of("2") == -1);   /* the line before the error ran, the line after did not */
    /* a mistake in the program text is found before anything runs */
    CHECK(put_file("/sd/syntax.lua", "print(1)\nif x then\n") > 0);
    type("CLS\nLOAD syntax\nRUN\n");
    CHECK(go() == -1 && shows("Error: syntax.lua:3:") && row_of("1") == -1);
    /* os.exit ends a program as its end would */
    CHECK(put_file("/sd/stop.lua", "print(1)\nos.exit()\nprint(2)\n") > 0);
    type("CLS\nLOAD stop\nRUN\n");
    CHECK(go() == -1 && row_of("1") >= 0 && row_of("2") == -1 && shows("Ready.") && !shows("Error"));
}

/* STACK and HEAP show what the machine's hook says; without one they say so */
static void test_info_commands(void)
{
    fresh();
    type("CLS\nSTACK\n");
    CHECK(go() == -1 && shows("stack: peak 1234 of 4096") && !shows("heap:"));
    type("CLS\nheap\n");
    CHECK(go() == -1 && shows("heap: 5678 free") && shows("Lua is using ") && !shows("stack:"));
    type("CLS\nusblog\n");
    CHECK(go() == -1 && shows("usblog: saved") && !shows("heap:"));
    type("CLS\nHELP\n");
    CHECK(go() == -1 && shows("STACK") && shows("HEAP") && shows("USBLOG"));
    info_on = 0;
    fresh();
    type("CLS\nSTACK\nHEAP\n");
    CHECK(go() == -1 && shows("No stack on this machine") && shows("Lua is using "));
    info_on = 1;
}

static void test_files(void)
{
    fresh();
    CHECK(put_file("/sd/hello.lua", hello_lua) > 0);
    /* LOAD finds NAME.lua for NAME; errors for what is not there */
    type("LOAD nothing\nLOAD\nLOAD hello\n");
    CHECK(go() == -1);
    CHECK(shows("Cannot load nothing: no such file or directory") && shows("Usage: LOAD file") && shows("Loaded hello.lua, "));
    char loaded[60];
    snprintf(loaded, sizeof loaded, "Loaded hello.lua, %u bytes.", (unsigned)strlen(hello_lua));
    CHECK(shows(loaded) && strcmp(env.name, "hello.lua") == 0 && strcmp(env.path, "/sd/hello.lua") == 0);
    /* the program is its file: RUN compiles what is in it now; SAVE with no name has nothing to do */
    CHECK(put_file("/sd/hello.lua", "print(\"changed on disk\")\n") > 0);
    type("SAVE\nRUN\n");
    CHECK(go() == -1 && shows("The program is hello.lua itself: nothing to save") && shows("changed on disk"));
    CHECK(fs_stat("/sd/hello.lua.TMP", &(fs_stat_t){0}) == FS_ENOENT);
    CHECK(put_file("/sd/hello.lua", hello_lua) > 0);
    /* SAVE with a name copies it there, and that is the program's file from then on */
    type("SAVE copy.lua\n");
    CHECK(go() == -1 && file_is("/sd/copy.lua", hello_lua) && strcmp(env.name, "copy.lua") == 0 && strcmp(env.path, "/sd/copy.lua") == 0);
    CHECK(fs_stat("/sd/copy.lua.TMP", &(fs_stat_t){0}) == FS_ENOENT);
    type("NEW\nSAVE\n");
    CHECK(go() == -1 && shows("Usage: SAVE file") && env.path[0] == 0 && env.name[0] == 0);
    type("SAVE empty.lua\n");                        /* an empty program saves as an empty file */
    CHECK(go() == -1 && file_is("/sd/empty.lua", ""));
    /* FILES, with sizes and folders */
    CHECK(fs_mkdir("/sd/games") == 0);
    type("CLS\nFILES\n");
    CHECK(go() == -1);
    CHECK(shows("copy.lua") && shows("empty.lua") && shows("hello.lua") && shows("games") && shows("<DIR>"));
    char want[40];
    snprintf(want, sizeof want, "%9lu", (unsigned long)strlen(hello_lua));
    CHECK(shows(want));
    type("CLS\nFILES games\n");
    CHECK(go() == -1 && shows("(empty)"));
    type("CLS\nFILES nothere\n");
    CHECK(go() == -1 && shows("Cannot list nothere:"));
    /* CD */
    type("CLS\nCD\nCD games\nCD\nSAVE g.lua\nFILES\nCD /sd\nCD nowhere\n");
    CHECK(go() == -1);
    CHECK(shows("/sd/games") && shows("g.lua") && shows("Cannot go to nowhere:") && strcmp(fs_getcwd(), "/sd") == 0 && file_is("/sd/games/g.lua", ""));
    /* KILL asks first */
    type("CLS\nKILL copy.lua\nn\n");
    CHECK(go() == -1 && shows("Delete copy.lua? (Y/N)") && file_is("/sd/copy.lua", hello_lua));
    type("CLS\nKILL copy.lua\ny\nKILL copy.lua\ny\nKILL\n");
    CHECK(go() == -1 && fs_stat("/sd/copy.lua", &(fs_stat_t){0}) == FS_ENOENT && shows("Cannot delete copy.lua:") && shows("Usage: KILL file"));
    /* no limit but Lua's memory: 200 KB of comments and a print (the text is read a piece at a time, never all of it at once) */
    static char big[200 * 1024 + 40];
    memset(big, '-', sizeof big);
    for (size_t i = 70; i < sizeof big; i += 71)
        big[i] = '\n';
    snprintf(big + 200 * 1024, 40, "\nprint(\"a big program\")\n");
    int fd = fs_open("/sd/big.lua", FS_WRONLY | FS_CREAT);
    CHECK(fd >= 0 && fs_write(fd, big, strlen(big)) == (int)strlen(big) && fs_close(fd) == 0);
    type("CLS\nLOAD big\nRUN\n");
    CHECK(go() == -1 && shows("a big program") && shows("Loaded big.lua, 204824 bytes."));
}

static void test_editing_keys(void)
{
    fresh();
    /* the keys of the line editor, each shown by what the line then gives (a number on its own is shown) */
    type("12{LEFT}{LEFT}34\n");                                           /* inserts in the middle: 3412 */
    CHECK(go() == -1 && strcmp(row(3), "] 3412") == 0 && strcmp(row(4), "3412") == 0);
    type("99{BS}1\n");                                                    /* Backspace: 91 */
    CHECK(go() == -1 && strcmp(row(5), "] 91") == 0 && strcmp(row(6), "91") == 0);
    type("{LEFT}{LEFT}{HOME}5{RIGHT}{RIGHT}\n");                          /* Left and Right at the ends do nothing */
    CHECK(go() == -1 && strcmp(row(7), "] 5") == 0 && strcmp(row(8), "5") == 0);
    type("X100{HOME}{DEL}{END}0\n");                                      /* Home, Delete, End: 1000 */
    CHECK(go() == -1 && strcmp(row(9), "] 1000") == 0 && strcmp(row(10), "1000") == 0);
    type("10XYZ{LEFT}{LEFT}{LEFT}^K\n");                                  /* Ctrl+K: to the end of the line */
    CHECK(go() == -1 && strcmp(row(11), "] 10") == 0 && strcmp(row(12), "10") == 0);
    type("9^U\n7\n");                                                     /* Ctrl+U: the whole line (Enter on the empty line gives a prompt again) */
    CHECK(go() == -1 && strcmp(row(13), "]") == 0 && strcmp(row(14), "] 7") == 0 && strcmp(row(15), "7") == 0);
    type(" + 5^A1^E\n");                                                  /* Ctrl+A and Ctrl+E */
    CHECK(go() == -1 && strcmp(row(16), "] 1 + 5") == 0 && strcmp(row(17), "6") == 0);
    type("6{DEL}{DEL}\n");                                                /* Delete at the end does nothing */
    CHECK(go() == -1 && strcmp(row(18), "] 6") == 0 && strcmp(row(19), "6") == 0);
    /* history: Up goes back through the lines run (a line the same as the last one is kept once), Down forward again and to an empty line */
    fresh();
    type("1\n2\n3\n{UP}\n{UP}{UP}\n{UP}{DOWN}\n");
    CHECK(go() == -1);
    CHECK(strcmp(row(3), "] 1") == 0 && strcmp(row(5), "] 2") == 0 && strcmp(row(7), "] 3") == 0);
    CHECK(strcmp(row(9), "] 3") == 0 && strcmp(row(10), "3") == 0);       /* Up: the last line */
    CHECK(strcmp(row(11), "] 2") == 0 && strcmp(row(12), "2") == 0);      /* Up, Up: the one before it */
    CHECK(strcmp(row(13), "]") == 0 && strcmp(row(14), "]") == 0);        /* Up, Down: an empty line again, which does nothing */
    type("{UP}{UP}{UP}{UP}{UP}{UP}\n");                                   /* far more than there are: the oldest */
    CHECK(go() == -1 && strcmp(row(14), "] 1") == 0 && strcmp(row(15), "1") == 0);
    type("{DOWN}{DOWN}{UP}{DOWN}x\n");                                    /* Down with nothing newer: the empty line, typed on */
    CHECK(go() == -1 && strcmp(row(16), "] x") == 0);
    /* the line is as long as the screen line allows and no more */
    fresh();
    char longline[200];
    memset(longline, 'x', sizeof longline);
    longline[199] = 0;
    type(longline);
    type("\n");
    CHECK(go() == -1);
    const int pr = row_of("] xxxx");
    CHECK(pr >= 0 && strlen(row(pr)) == 79);                             /* 2 for the prompt, 77 typed: one column is left free */
    CHECK(strcmp(row(pr + 1), "nil") == 0);                              /* (a variable that has no value) */
    /* Ctrl+C at the prompt gives the line up */
    fresh();
    type("1^C\n2\n");
    CHECK(go() == -1 && shows("] 1^C") && shows("] 2") && strcmp(row(row_of("] 2") + 1), "2") == 0);
}

static int ticker_on;
static void *ticker(void *arg)
{
    (void)arg;
    while (ticker_on) {
        tl_env_tick();
        usleep(1000);
    }
    return NULL;
}

static void test_input_and_break(void)
{
    fresh();
    CHECK(put_file("/sd/ask.lua", "io.write(\"Name: \")\nlocal n = io.read()\nprint(\"Hi \" .. n)\nio.write(\"Age: \")\nlocal a = io.read(\"n\")\nprint(a + 1)\nname = n\n") > 0);
    type("LOAD ask\nRUN\nBob\n41\nname\n");
    CHECK(go() == -1);
    const int ask = row_of("Name: Bob");
    CHECK(ask >= 0 && strcmp(row(ask + 1), "Hi Bob") == 0 && strcmp(row(ask + 2), "Age: 41") == 0 && strcmp(row(ask + 3), "42") == 0 && strcmp(row(ask + 4), "Ready.") == 0);
    CHECK(strcmp(row(last_row_of("] name") + 1), "Bob") == 0);   /* what the program kept is there at the prompt */
    /* not a number for "n": nil */
    type("CLS\nRUN\nAnn\nold\n");
    CHECK(go() == -1 && shows("Age: old") && shows("attempt to perform arithmetic on a nil value"));
    /* Ctrl+C at io.read ends the program */
    type("CLS\nRUN\n^C\n");
    CHECK(go() == -1 && shows("Name: ^C") && shows("Break") && !shows("Ready."));
    /* Ctrl+C stops a program that runs on for ever, and the prompt is back: nothing waits for it to end by itself */
    CHECK(put_file("/sd/loop.lua", "local i = 0\nwhile true do\n  i = i + 1\nend\n") > 0);
    type("CLS\nLOAD loop\nRUN\n^C");
    CHECK(go() == -1 && shows("Break"));
    type("1\n");                                    /* and the prompt works */
    CHECK(go() == -1 && last_row_of("1") > row_of("Break"));
    /* the same with a pcall in the way: it cannot keep the program from stopping */
    CHECK(put_file("/sd/loop2.lua", "while true do\n  pcall(function() for i = 1, 100000 do end end)\nend\n") > 0);
    type("CLS\nLOAD loop2\nRUN\n^C");
    CHECK(go() == -1 && shows("Break"));
    /* and with ticks from another thread (as the board's timer interrupt and the desktop's SDL timer give them) instead of counting instructions */
    async_on = 1;
    fresh();
    CHECK(put_file("/sd/loop.lua", "local i = 0\nwhile true do\n  i = i + 1\nend\n") > 0);
    ticker_on = 1;
    pthread_t th;
    CHECK(pthread_create(&th, NULL, ticker, NULL) == 0);
    type("LOAD loop\nRUN\n^C1 + 1\n");
    CHECK(go() == -1 && shows("Break") && strcmp(row(last_row_of("] 1 + 1") + 1), "2") == 0);
    ticker_on = 0;
    pthread_join(th, NULL);
    async_on = 0;
    /* keys typed while a program runs are kept for its io.read */
    fresh();
    CHECK(put_file("/sd/wait.lua", "for k = 1, 1000000 do end\nio.write(\"x? \")\nlocal x = io.read(\"n\")\nprint(x * 2)\n") > 0);
    type("LOAD wait\nRUN\n21\n");
    CHECK(go() == -1 && shows("x? 21") && shows("42"));
}

static void test_edit_and_exit(void)
{
    fresh();
    CHECK(put_file("/sd/hello.lua", hello_lua) > 0);
    type("EDIT hello.lua\n");
    CHECK(go() == TL_EXIT_EDIT && strcmp(env.edit_name, "hello.lua") == 0);
    fresh();
    CHECK(put_file("/sd/hello.lua", hello_lua) > 0);
    type("EDIT hello\n");                           /* NAME for NAME.lua, as for LOAD */
    CHECK(go() == TL_EXIT_EDIT && strcmp(env.edit_name, "hello.lua") == 0);
    fresh();
    CHECK(put_file("/sd/plain", "x\n") > 0);
    type("EDIT plain\n");                           /* a file that is there under that name, as it is */
    CHECK(go() == TL_EXIT_EDIT && strcmp(env.edit_name, "plain") == 0);
    fresh();
    type("EDIT fresh\n");                           /* a new name without an extension is a .lua file */
    CHECK(go() == TL_EXIT_EDIT && strcmp(env.edit_name, "fresh.lua") == 0);
    fresh();
    type("EDIT dotted.txt\n");
    CHECK(go() == TL_EXIT_EDIT && strcmp(env.edit_name, "dotted.txt") == 0);
    fresh();
    type("EDIT\n");                                 /* with no program there is nothing to edit */
    CHECK(go() == -1 && shows("Usage: EDIT file"));
    CHECK(put_file("/sd/prog.lua", hello_lua) > 0);
    type("LOAD prog\nEDIT\n");                      /* the program's own file */
    CHECK(go() == TL_EXIT_EDIT && strcmp(env.edit_name, "prog.lua") == 0);
    /* back from the editor: the file is loaded again and the prompt continues */
    CHECK(put_file("/sd/prog.lua", "print(\"edited\")\n") > 0);
    CHECK(tl_env_load(&env, env.edit_name) == 0);
    script_len = script_pos = 0;
    type("RUN\nBYE\n");
    CHECK(go() == TL_EXIT_BYE && shows("edited"));
    CHECK(env.exit_code == TL_EXIT_BYE);
    /* QUIT and EXIT are BYE too, in any case */
    fresh();
    type("quit\n");
    CHECK(go() == TL_EXIT_BYE);
    fresh();
    type("  Exit  \n");
    CHECK(go() == TL_EXIT_BYE);
}

static void test_gaps(void)
{
    /* edges of the line editor */
    fresh();
    type("X1{HOME}{RIGHT}{BS}\n");                                       /* Backspace at position 1 removes the first character */
    CHECK(go() == -1 && strcmp(row(3), "] 1") == 0 && strcmp(row(4), "1") == 0);
    type("12{LEFT}{DEL}\n");                                             /* Delete of the last character with the cursor before it */
    CHECK(go() == -1 && strcmp(row(5), "] 1") == 0 && strcmp(row(6), "1") == 0);
    type("10XYZ{LEFT}{LEFT}{LEFT}^K2\n");                                /* typing on after Ctrl+K appends at the new end */
    CHECK(go() == -1 && strcmp(row(7), "] 102") == 0);
    type("9^U8\n");                                                      /* typing on after Ctrl+U starts at the left */
    CHECK(go() == -1 && row_of("] 8") >= 0 && strcmp(row(row_of("] 8") + 1), "8") == 0);
    fresh();
    type("1\n2\n{DOWN}{UP}\n");                                          /* Down with nothing newer does not go below the empty line */
    CHECK(go() == -1 && strcmp(row(7), "] 2") == 0);
    /* LOAD of what is not a program leaves the program alone; the program's file gone: RUN and LIST say so */
    fresh();
    CHECK(put_file("/sd/keep.lua", "print(\"kept\")\n") > 0 && fs_mkdir("/sd/folder") == 0 && fs_mkdir("/sd/dir.lua") == 0);
    CHECK(tl_env_load(&env, "keep") == 0 && tl_env_load(&env, "nothere") == FS_ENOENT && tl_env_load(&env, "dir.lua") == FS_EISDIR);
    CHECK(strcmp(env.name, "keep.lua") == 0 && strcmp(env.path, "/sd/keep.lua") == 0);
    type("CD folder\nRUN\nCD ..\n");                  /* (the program is found from another folder) */
    CHECK(go() == -1 && shows("kept"));
    CHECK(fs_unlink("/sd/keep.lua") == 0);
    type("RUN\nLIST\n");
    CHECK(go() == -1 && shows("Cannot load keep.lua: no such file") && shows("Cannot read keep.lua: no such file"));
    /* a failed SAVE leaves no temporary file */
    fresh();
    CHECK(put_file("/sd/x.lua", "print(1)\n") > 0 && fs_mkdir("/sd/dir.lua") == 0);
    CHECK(tl_env_load(&env, "x") == 0);
    type("SAVE dir.lua\n");
    CHECK(go() == -1 && shows("Cannot save"));
    fs_stat_t st;
    CHECK(fs_stat("/sd/dir.lua.TMP", &st) != 0);
    /* paging of LIST and FILES: 22 rows, then "-- more --"; q (or Esc, Ctrl+C) stops, any other key goes on */
    fresh();
    char prog[2048];
    int n = 0;
    for (int i = 1; i <= 60; i++)
        n += snprintf(prog + n, sizeof prog - (size_t)n, "-- L%d\n", i);
    CHECK(put_file("/sd/long.lua", prog) > 0);
    type("LOAD long\nCLS\nLIST\n");
    CHECK(go() == -1 && shows("-- more --") && shows("-- L22") && !shows("-- L23"));
    fresh();                                        /* (the keys run out inside "-- more --", so each case is run again from the start) */
    CHECK(put_file("/sd/long.lua", prog) > 0);
    type("LOAD long\nCLS\nLIST\n ");
    CHECK(go() == -1 && shows("-- L44") && !shows("-- L45") && shows("-- more --"));
    fresh();
    CHECK(put_file("/sd/long.lua", prog) > 0);
    type("LOAD long\nCLS\nLIST\nq");
    CHECK(go() == -1 && !shows("-- L23") && !shows("-- more --") && last_row_of("]") > row_of("  22"));
    const int keys[] = {'q', 'Q', 27, 3};
    for (int k = 0; k < 4; k++) {
        fresh();
        CHECK(put_file("/sd/long.lua", prog) > 0);
        type("LOAD long\nCLS\nLIST\n");
        script[script_len++] = keys[k];
        CHECK(go() == -1 && !shows("-- L23") && !shows("-- more --"));
    }
    fresh();
    CHECK(put_file("/sd/long.lua", prog) > 0);
    type("LOAD long\nCLS\nLIST 5 7\nLIST 9\n");                       /* a range, and a single line */
    CHECK(go() == -1 && shows("-- L5") && shows("-- L7") && !shows("-- L8") && shows("-- L9") && !shows("-- L10"));
    /* a line longer than 72 characters shows its first 72; a last line with no end of line shows too */
    fresh();
    char wide[160];
    memset(wide, 'x', 100);
    snprintf(wide + 100, sizeof wide - 100, "\n-- the last line");
    CHECK(put_file("/sd/wide.lua", wide) > 0);
    type("LOAD wide\nCLS\nLIST\n");
    char seventy_two[80];
    snprintf(seventy_two, sizeof seventy_two, "   1  %.72s", wide);
    CHECK(go() == -1 && row_of(seventy_two) >= 0 && strlen(row(row_of(seventy_two))) == 6 + 72 && row_of("   2  -- the last line") >= 0);
    fresh();
    for (int i = 0; i < 30; i++) {
        char name[32];
        snprintf(name, sizeof name, "/sd/f%02d.txt", i);
        CHECK(put_file(name, "x") > 0);
    }
    type("CLS\nFILES\n");
    CHECK(go() == -1 && shows("-- more --") && !shows("f22.txt"));
    fresh();
    for (int i = 0; i < 30; i++) {
        char name[32];
        snprintf(name, sizeof name, "/sd/f%02d.txt", i);
        CHECK(put_file(name, "x") > 0);
    }
    type("CLS\nFILES\nq");
    CHECK(go() == -1 && !shows("f23.txt") && !shows("-- more --"));
}

/* ---- the game functions ---- */

#define R8(x) x x x x x x x x
#define R64(x) R8(R8(x))

/* Runs a program. Leaves the environment as the run left it. */
static int run_jump = 1;   /* the frames that pass at each waitframe */
static unsigned run_held, run_down;   /* the buttons a run sees */

static struct { const char *path, *text; size_t len; } seeds[8];   /* files every run_program starts with (fresh empties the disk) */
static int seed_count;

static void seed_data(const char *path, const void *data, size_t len)
{
    for (int i = 0; i < seed_count; i++)
        if (!strcmp(seeds[i].path, path)) {
            seeds[i].text = data;
            seeds[i].len = len;
            return;
        }
    CHECK(seed_count < 8);
    seeds[seed_count].path = path;
    seeds[seed_count].text = data;
    seeds[seed_count++].len = len;
}

static void seed_file(const char *path, const char *text) { seed_data(path, text, strlen(text)); }

static void run_program(const char *text)
{
    fresh();
    for (int i = 0; i < seed_count; i++) {
        char dir[64];
        snprintf(dir, sizeof dir, "%s", seeds[i].path);
        char *slash = strrchr(dir, '/');
        if (slash && slash > dir + 3) {   /* (a file in a folder: the folder first) */
            *slash = 0;
            fs_mkdir(dir);
        }
        CHECK(put_data(seeds[i].path, seeds[i].text, seeds[i].len) > 0);
    }
    frame_jump = run_jump;
    held = run_held;
    went_down = run_down;
    CHECK(put_file("/sd/t.lua", text) > 0);
    type("LOAD t\nRUN\n");
    CHECK(go() == -1);
}

static int printed(const char *line)   /* a line of the program's output is on the screen */
{
    return row_of(line) >= 0;
}

static int pixels(int idx)            /* how many pixels of the last picture have this palette index */
{
    int n = 0;
    for (int y = 0; y < TG_HEIGHT; y++)
        for (int x = 0; x < TG_WIDTH; x++)
            n += image[y][x] == idx;
    return n;
}

/* the rows after the one that starts with `first`, compared with want[] */
static int rows_after(const char *first, const char *const *want, int n)
{
    const int r = row_of(first);
    if (r < 0)
        return 0;
    for (int i = 0; i < n; i++)
        if (strcmp(row(r + 1 + i), want[i]))
            return 0;
    return 1;
}

/* NEW frees the game's state: what the graphics took is all given back */
static int freed_by_new(void)
{
    type("NEW\n");
    return go() == -1 && env.game == NULL && allocs == releases;
}

static void test_game_draw(void)
{
    run_program(
        "gfx(8)\n"
        "palette(\"4\", 255, 0, 0)\n"
        "tiledef(1, \"" R64("4") "\")\n"
        "sprdef(1, \"" R64("7") "\")\n"
        "newmap(20, 20)\n"
        "tile(0, 0, 1)\n"
        "tile(2, 1, 1)\n"
        "a = actor(1, 100, 50)\n"
        "waitframe()\n"
        "print(gettile(2, 1))\n"
        "print(gettile(5, 5))\n"
        "print(a)\n");
    CHECK(printed("1") && printed("0") && printed("Ready."));
    CHECK(env.game != NULL && !env.game_active);                    /* kept for the prompt, and the text screen is back */
    CHECK(shown_g.palette['4'] == 0xF800);
    CHECK(pixels('4') == 128 && pixels('7') == 64 && pixels(0) == TG_WIDTH * TG_HEIGHT - 192);
    CHECK(image[0][0] == '4' && image[7][7] == '4' && image[0][8] == 0 && image[8][16] == '4' && image[15][23] == '4' && image[16][16] == 0);
    CHECK(image[50][100] == '7' && image[57][107] == '7' && image[58][100] == 0 && image[50][108] == 0);
    CHECK(shown_g.sprites[0].above == TG_MAX_LAYERS);                  /* in front of the map (0 would put the actors behind its tiles) */
    CHECK(presents == 1);                                            /* waitframe; nothing is shown after the program ends */
    CHECK(allocs > 0 && fast_allocs > 0 && allocs > releases);
    type("gettile(2, 1)\n");                                         /* the graphics are there to look at from the prompt */
    CHECK(go() == -1 && strcmp(row(last_row_of("] gettile") + 1), "1") == 0);
    CHECK(freed_by_new());

    /* the camera: the picture moves the other way; a negative camera too */
    run_program(
        "gfx(8); palette(\"4\", 255, 0, 0); tiledef(1, \"" R64("4") "\"); newmap(20, 20); tile(0, 0, 1)\n"
        "camera(4, 3)\n"
        "waitframe()\n");
    CHECK(pixels('4') == 20 && image[4][3] == '4' && image[4][4] == 0 && image[5][3] == 0 && image[0][0] == '4');
    run_program(
        "gfx(8); tiledef(1, \"" R64("4") "\"); newmap(20, 20); tile(0, 0, 1)\n"
        "camera(-10, -10)\n"
        "waitframe()\n");
    CHECK(pixels('4') == 64 && image[10][10] == '4' && image[17][17] == '4' && image[9][10] == 0 && image[10][9] == 0);

    /* flips and single pixels, any colour 0 to 255 */
    run_program(
        "gfx(8); tiledef(2, \"9" R8(R8(".")) "\"); tilepix(3, 2, 1, 200)\n"
        "newmap(8, 8); tile(0, 0, 2, 1); tile(1, 0, 2, 2); tile(2, 0, 2, 3); tile(3, 0, 3)\n"
        "waitframe()\n");
    CHECK(image[0][7] == '9' && image[0][0] == 0);                   /* flipped across */
    CHECK(image[7][8] == '9' && image[0][8] == 0);                   /* flipped down */
    CHECK(image[7][23] == '9');                                      /* both */
    CHECK(image[1][26] == 200);

    /* a colour is named by a character, the same one a graphics string uses; a number is the entry itself */
    run_program(
        "gfx(8); palette(\"A\", 255, 0, 0); palette(66, 0, 255, 0); palette(\"a\", 0, 0, 255)\n"
        "tiledef(1, \"" R64("A") "\"); tiledef(2, \"" R64("B") "\"); tiledef(3, \"" R64("a") "\"); newmap(8, 8); tile(0, 0, 1); tile(1, 0, 2); tile(2, 0, 3)\n"
        "waitframe()\n");
    CHECK(shown_g.palette[65] == 0xF800 && shown_g.palette[66] == 0x07E0 && shown_g.palette[97] == 0x001F);
    CHECK(image[0][0] == 65 && image[0][8] == 66 && image[0][16] == 97);                   /* the character's code is the entry */

    /* the colours at the start: the PC's text colours on the hex digits, the rest black, and entry 0 the backdrop */
    run_program(
        "gfx(8); tiledef(1, \"" R64("C") "\"); newmap(8, 8); tile(0, 0, 1)\n"
        "waitframe()\n");
    CHECK(shown_g.palette['0'] == 0 && shown_g.palette['1'] == 0x0015 && shown_g.palette['9'] == 0x52BF && shown_g.palette['C'] == 0xFAAA && shown_g.palette['F'] == 0xFFFF);
    CHECK(shown_g.palette[0] == 0 && shown_g.palette['G'] == 0 && image[0][0] == 'C');

    /* the see-through character is "." at first, and a negative colour makes another one it: the old one is then an ordinary colour */
    run_program(
        "gfx(8); palette(\"@\", -1, -1, -1); palette(\".\", 10, 20, 30)\n"
        "tiledef(1, \"@.@.@.@." R8("@") R8("@") R8("@") R8("@") R8("@") R8("@") "\"); newmap(8, 8); tile(0, 0, 1)\n"
        "waitframe()\n");
    CHECK(image[0][0] == 0 && image[0][1] == '.' && image[0][2] == 0 && shown_g.palette['.'] == (uint16_t)(((10 >> 3) << 11) | ((20 >> 2) << 5) | (30 >> 3)));
    run_program("gfx(8); palette(2, -1, 0, 0)\n");
    CHECK(shows("needs a character"));
    run_program("gfx(8); palette(\"ab\", 1, 2, 3)\n");
    CHECK(shows("one character"));
    run_program("gfx(8); palette(256, 1, 2, 3)\n");
    CHECK(shows("0 to 255"));

    /* 16 pixel tiles, and no map at all: only the actors */
    run_program(
        "gfx(16)\n"
        "for y = 0, 15 do\n"
        "  sprrow(5, y, \"3333333333333333\")\n"
        "end\n"
        "a = actor(5, 10, 20)\n"
        "waitframe()\n");
    CHECK(pixels('3') == 256 && image[20][10] == '3' && image[35][25] == '3' && image[36][10] == 0);

    /* tilerow with row 0 and a string for every pixel of the tile makes the whole tile, row by row; anything shorter, or any other row, is one row */
    run_program(
        "gfx(8); newmap(8, 8); tile(0, 0, 1); tile(1, 0, 2); tile(2, 0, 3); tile(3, 0, 4)\n"
        "tilerow(1, 0, \"" R8("1") R8("2") R8("3") R8("4") R8("5") R8("6") R8("7") R8("8") "\")\n"
        "tilerow(2, 0, \"" R8("9") R8("8") "\")\n"                         /* 16 characters: row 0, and the first 8 of them */
        "tilerow(3, 1, \"" R8("7") R8("7") R8("7") R8("7") R8("7") R8("7") R8("7") R8("7") "\")\n"   /* a whole tile of characters, but at row 1 */
        "waitframe()\n");
    CHECK(image[0][0] == '1' && image[1][7] == '2' && image[2][3] == '3' && image[7][0] == '8' && image[7][7] == '8' && image[4][5] == '5');
    CHECK(image[0][8] == '9' && image[0][15] == '9' && image[1][8] == 0 && image[7][15] == 0);
    CHECK(image[1][16] == '7' && image[1][23] == '7' && image[0][16] == 0 && image[2][16] == 0 && image[7][23] == 0);

    /* a 16 pixel tile in one call, made with string functions */
    run_program(
        "gfx(16)\n"
        "sprrow(1, 0, string.rep(string.rep(\"1\", 8) .. string.rep(\"2\", 8), 16))\n"   /* 16 rows of 16: rows alternating 1 and 2 by 8 */
        "a = actor(1, 0, 0)\n"
        "waitframe()\n");
    CHECK(image[0][0] == '1' && image[0][7] == '1' && image[0][8] == '2' && image[0][15] == '2' && image[15][0] == '1' && image[15][15] == '2' && image[16][0] == 0);
}

static void test_game_tilestr(void)
{
    /* the bytes of the string are tile numbers, width to a row */
    run_program(
        "gfx(8); newmap(8, 8)\n"
        "tilestr(1, 2, 3, \"ABCDE\")\n"
        "print(\"tiles\")\n"
        "for _, p in ipairs({{1, 2}, {3, 2}, {1, 3}, {2, 3}, {3, 3}, {0, 2}, {4, 2}, {1, 4}}) do print(gettile(p[1], p[2])) end\n");
    {
        static const char *const want[] = {"65", "67", "68", "69", "0", "0", "0", "0"};
        CHECK(rows_after("tiles", want, 8));
    }

    /* the offset: a space is tile 0 with -32, and it replaces what was there; flips are not kept */
    run_program(
        "gfx(8); newmap(8, 8); tilefill(0, 0, 8, 1, 9); tile(1, 0, 9, 3)\n"
        "tilestr(0, 0, 4, \" !]\", -32)\n"
        "print(\"tiles\")\n"
        "for x = 0, 3 do print(gettile(x, 0)) end\n");
    {
        static const char *const want[] = {"0", "1", "61", "9"};
        CHECK(rows_after("tiles", want, 4));
    }
    run_program(
        "gfx(8); newmap(8, 8)\n"
        "tilestr(0, 0, 2, \"AB\", 10)\n"
        "print(gettile(0, 0) .. \" \" .. gettile(1, 0))\n"
        "tilestr(0, 0, 2, \"\")\n"
        "print(gettile(0, 0))\n");
    CHECK(printed("75 76") && printed("75"));                  /* (an empty string changes nothing) */
    /* a Lua string can hold a zero byte: tile 0 without an offset */
    run_program("gfx(8); newmap(4, 4); tilefill(0, 0, 4, 4, 9); tilestr(0, 0, 4, \"\\0\\1\\0\")\nprint(gettile(0, 0) .. gettile(1, 0) .. gettile(2, 0) .. gettile(3, 0))\n");
    CHECK(printed("0109"));

    /* off the edge of the map is the map's business, as with tile */
    run_program("gfx(8); newmap(4, 4); tilestr(2, 2, 4, \"AAAAAAAAAA\"); print(gettile(3, 3))\n");
    CHECK(printed("65"));

    /* mistakes */
    run_program("gfx(8); newmap(4, 4); tilestr(0, 0, 0, \"A\")\n");
    CHECK(shows("the width is 1 or more"));
    run_program("gfx(8); newmap(4, 4); tilestr(0, 0, 2, \"AB\", 190)\n");
    CHECK(shows("character 2 is tile 256") && shows("tiles are 0 to 255"));
    run_program("gfx(8); newmap(4, 4); tilestr(0, 0, 2, \"AB\", -66)\n");
    CHECK(shows("character 1 is tile -1"));
    run_program("tilestr(0, 0, 2, \"AB\")\n");
    CHECK(shows("there is no map"));
}

static void test_game_textmode(void)
{
    /* textmode() puts the text screen up at once; the graphics are kept, and the next waitframe shows the picture again */
    frame_text_kept = frame_while_game = 0;
    run_program(
        "gfx(8); newmap(4, 4); tile(1, 1, 7); waitframe()\n"
        "textmode()\n"
        "print(gettile(1, 1))\n"
        "print(55)\n");
    CHECK(printed("7") && printed("55") && printed("Ready.") && frame_text_kept >= 1 && frame_while_game == 0 && presents == 1);
    frame_text_kept = 0;
    run_program(
        "gfx(8); newmap(4, 4); tile(1, 1, 7); waitframe()\n"
        "textmode()\n"
        "textmode()\n"
        "waitframe()\n"
        "print(gettile(1, 1))\n");
    CHECK(printed("7") && frame_text_kept >= 1 && presents == 2);
    CHECK(!env.game_active && freed_by_new());
    /* with no picture up it does nothing, and does not make the graphics */
    frame_text_kept = 0;
    run_program("textmode()\nprint(8)\n");
    CHECK(printed("8") && env.game == NULL && frame_text_kept == 0);
}

static void test_game_actors(void)
{
    /* velocity is per frame that went by: 3 frames at a wait, and no more than 4 */
    run_jump = 3;
    run_program(
        "gfx(8); a = actor(1, 10, 20); actorvel(a, 2, 0.5)\n"
        "print(\"v\")\n"
        "print(waitframe())\n"                  /* the first one has no frame before it to count from: 1 */
        "print(waitframe())\n"
        "print(actorx(a))\n"
        "print(actory(a))\n"
        "print(frames())\n"
        "print(actorvel(a))\n"
        "print(actorpos(a))\n");
    {
        static const char *const want[] = {"1", "3", "18", "22", "106", "2       0.5", "18      22"};
        CHECK(rows_after("v", want, 7));
    }
    run_jump = 9;
    run_program("gfx(8); a = actor(1, 10, 20); actorvel(a, 2, 0)\nwaitframe()\nn = waitframe()\nprint(n)\nprint(actorx(a))\n");
    CHECK(printed("4") && printed("20"));                                                 /* 9 frames went by: no more than 4 are counted */
    run_jump = 1;
    /* a fraction of a pixel stays a fraction */
    run_program("gfx(8); a = actor(1, 10.25, 0)\nprint(actorx(a))\nprint(math.type(actorx(a)) .. \" \" .. math.type(actory(a)))\n");
    CHECK(printed("10.25") && printed("float integer"));

    /* several tiles, flips: the grid is read row by row and mirrored */
    run_program(
        "gfx(8); sprdef(1, \"" R64("1") "\"); sprdef(2, \"" R64("2") "\"); sprdef(3, \"" R64("3") "\"); sprdef(4, \"" R64("4") "\")\n"
        "a = actor(1, 20, 30); actorsize(a, 2, 2)\n"
        "waitframe()\n");
    CHECK(image[30][20] == '1' && image[30][28] == '2' && image[38][20] == '3' && image[38][28] == '4' && image[46][36] == 0);
    run_program(
        "gfx(8); sprdef(1, \"" R64("1") "\"); sprdef(2, \"" R64("2") "\"); sprdef(3, \"" R64("3") "\"); sprdef(4, \"" R64("4") "\")\n"
        "a = actor(1, 20, 30); actorsize(a, 2, 2); actorflip(a, 1)\n"
        "waitframe()\n");
    CHECK(image[30][20] == '2' && image[30][28] == '1' && image[38][20] == '4' && image[38][28] == '3');

    /* priority, hiding, and freeing: the front actor is the lower priority number */
    run_program(
        "gfx(8); sprdef(1, \"" R64("1") "\"); sprdef(2, \"" R64("2") "\")\n"
        "a = actor(1, 10, 10); b = actor(2, 14, 10); actorprio(a, 5); actorprio(b, 9)\n"
        "waitframe()\n");
    CHECK(image[10][10] == '1' && image[10][18] == '2' && image[10][14] == '1' && image[10][16] == '1');           /* a is in front where they overlap */
    run_program(
        "gfx(8); sprdef(1, \"" R64("1") "\"); sprdef(2, \"" R64("2") "\")\n"
        "a = actor(1, 10, 10); b = actor(2, 14, 10); actorprio(a, 9); actorprio(b, 5)\n"
        "waitframe()\n");
    CHECK(image[10][14] == '2');
    run_program(
        "gfx(8); sprdef(1, \"" R64("1") "\")\n"
        "a = actor(1, 10, 10); b = actor(1, 40, 10); actorhide(a, true); actorfree(b); c = actor(1, 70, 10)\n"
        "waitframe()\n"
        "print(\"c=\" .. c)\n");
    CHECK(pixels('1') == 64 && image[10][70] == '1' && image[10][10] == 0 && image[10][40] == 0);
    CHECK(printed("c=1"));                                                               /* b's number was used again by c */

    /* only 128 actors: then actor() gives nil */
    run_program(
        "gfx(8)\n"
        "local n = 0\n"
        "for i = 1, 130 do\n"
        "  if actor(1, i, 0) then n = n + 1 end\n"
        "end\n"
        "print(\"n=\" .. n .. \" \" .. tostring(actor(1, 0, 0)))\n");
    CHECK(printed("n=128 nil"));

    /* what the program keeps in an actor */
    run_program("gfx(8); a = actor(1, 0, 0); print(actoruser(a)); actoruser(a, 4321); print(actoruser(a))\n");
    CHECK(printed("0") && printed("4321"));
}

static void test_game_anim(void)
{
    /* a looping table: 5 for 2 frames, 6 for 2, 7 for 2; waitframe() moves it on by the frames that went by */
    run_program(
        "gfx(8)\n"
        "print(\"anim\")\n"
        "print(animdef(1, \"loop\", 2, \"5 6 7\"))\n"
        "a = actor(1, 0, 0)\n"
        "print(actoranim(a))\n"
        "print(actoranim(a, 1))\n"
        "print(actortile(a))\n"
        "waitframe()\n"
        "print(actortile(a))\n"
        "waitframe()\n"
        "print(actortile(a))\n"
        "waitframe()\n"
        "print(actortile(a))\n"
        "waitframe()\n"
        "print(actortile(a))\n"
        "print(animframe(a))\n"
        "print(actoranim(a, 1))\n"                 /* already playing: not restarted */
        "print(actortile(a))\n"
        "print(actoranim(a, 1, true))\n"           /* restart */
        "print(actortile(a))\n"
        "print(actoranim(a, 0))\n"
        "waitframe()\n"
        "waitframe()\n"
        "print(actortile(a))\n");
    {
        static const char *const want[] = {"3", "0", "1", "5", "5", "6", "6", "7", "2", "1", "7", "1", "5", "0", "5"};
        CHECK(rows_after("anim", want, 15));
    }

    /* a table of one-shot frames with their own times, a ping-pong one given as a Lua table, the finished test */
    run_program(
        "gfx(8)\n"
        "print(\"once\")\n"
        "animdef(2, \"once\", 1, \"1:2 2 3:3\")\n"
        "animdef(3, 2, 1, {10, 11, 12})\n"
        "a = actor(1, 0, 0); b = actor(1, 0, 0)\n"
        "actoranim(a, 2); actoranim(b, 3)\n"
        "for i = 1, 7 do\n"
        "  waitframe()\n"
        "  print(actortile(a) .. \" \" .. tostring(animdone(a)) .. \" \" .. actortile(b) .. \" \" .. animframe(b))\n"
        "end\n");
    {
        /* after 1, 2 ... 7 frames. a: 1 for 2 frames, 2 for 1, 3 for 3 (done at 6). b: 10 11 12 11 10 ..., one frame each */
        static const char *const want[] = {"1 false 11 1", "2 false 12 2", "3 false 11 1", "3 false 10 0", "3 false 11 1", "3 true 12 2", "3 true 11 1"};
        CHECK(rows_after("once", want, 7));
    }
    /* a table with times of its own for some frames */
    run_program("gfx(8)\nprint(animdef(4, \"once\", 2, {7, {8, 5}, 9}))\na = actor(1, 0, 0); actoranim(a, 4)\nfor i = 1, 3 do waitframe() end\nprint(\"t=\" .. actortile(a))\n");
    CHECK(printed("3") && printed("t=8"));
    static const char *const bad[] = {
        "gfx(8); animdef(0, 0, 1, \"1\")\n", "gfx(8); animdef(1, \"spin\", 1, \"1\")\n", "gfx(8); animdef(1, 0, 1, \"1 x\")\n", "gfx(8); animdef(1, 0, 1, \"1:0\")\n",
        "gfx(8); animdef(1, 0, 1, \"300\")\n", "gfx(8); animdef(1, 0, 1, {1, \"two\"})\n", "gfx(8); animdef(1, 0, 1, {{1, 0}})\n",
        "gfx(8); a = actor(1, 0, 0); actoranim(a, 33)\n", "gfx(8); print(animdone(5))\n",
    };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        run_program(bad[i]);
        CHECK(shows("Error: t.lua:1:"));
    }
}

static void test_game_world(void)
{
    /* collisions: flags, and an actor that stops flush against a wall */
    run_program(
        "gfx(8); newmap(30, 20); settileflags(1, 1)\n"
        "tilefill(6, 0, 1, 10, 1)\n"
        "a = actor(1, 10, 10)\n"
        "print(\"w\")\n"
        "print(actormove(a, 100, 0))\n"
        "print(actorx(a))\n"
        "print(actormove(a, 0, 100))\n"
        "print(actory(a))\n"
        "print(tileflag(50, 4))\n"
        "print(tileflag(10, 4))\n"
        "print(tilebox(0, 0, 60, 10))\n"
        "print(actorhit(a, a))\n");
    {
        static const char *const want[] = {"2", "40", "0", "110", "1", "0", "1", "true"};
        CHECK(rows_after("w", want, 8));
    }
    /* flag 2 is one-way: solid from above only, so an actor goes up through a row of it and stops on it going down; flag 3 (both) is solid from every side */
    run_program(
        "gfx(8); newmap(30, 20); settileflags(1, 2); settileflags(2, 3); tilefill(0, 10, 30, 1, 1); tile(20, 10, 2)\n"
        "a = actor(1, 10, 30)\n"
        "print(\"w\")\n"
        "print(actormove(a, 0, 100))\n"
        "print(actory(a))\n"
        "print(actormove(a, 0, -100))\n"
        "print(actory(a))\n"
        "b = actor(1, 160, 100)\n"
        "print(actormove(b, 0, -100))\n"
        "print(actory(b))\n"
        "print(tileflag(10, 82))\n"
        "print(tileflag(160, 82))\n"
        "print(tilebox(0, 82, 200, 1))\n");
    {
        static const char *const want[] = {"8", "72", "0", "-28", "4", "88", "2", "3", "3"};   /* down: stopped on it at 72; up: through it; the solid one stops it from below, flush */
        CHECK(rows_after("w", want, 9));
    }

    /* the tile that stopped an actor is recorded as it was then: where, its number and its flags, per side; a later change of the map does not touch it */
    run_program(
        "gfx(8); newmap(30, 20); settileflags(7, 1); settileflags(8, 2); tile(6, 2, 7); tile(2, 8, 8)\n"
        "a = actor(1, 10, 16); b = actor(1, 16, 30)\n"
        "actormove(a, 100, 0)\n"
        "print(\"w\")\n"
        "print(hitx(a, \"right\"))\n"
        "print(hity(a, 2))\n"
        "print(hittile(a, \"RIGHT\"))\n"
        "print(hitflags(a, 2))\n"
        "print(hitx(a, \"left\"))\n"
        "tile(6, 2, 0)\n"
        "print(hittile(a, 2))\n"
        "print(gettile(6, 2))\n"
        "actormove(a, -5, 0)\n"
        "print(hitx(a, 2))\n"
        "actormove(b, 0, 100)\n"
        "print(hitx(b, 8))\n"
        "print(hity(b, \"down\"))\n"
        "print(hittile(b, 8))\n"
        "print(hitflags(b, 8))\n");
    {
        static const char *const want[] = {"6", "2", "7", "1", "0", "7", "0", "6", "2", "8", "8", "2"};
        CHECK(rows_after("w", want, 12));
    }
    /* a trigger tile (flag 4) stops nothing: actormove says it was touched (16), the record is the tile as it was, and lastx/lasty are the position before */
    run_program(
        "gfx(8); newmap(30, 20); settileflags(9, 4); tile(6, 2, 9)\n"
        "a = actor(1, 10, 16); b = actor(1, 100, 100); actorvel(b, 2, 0)\n"
        "actormove(a, 30, 0)\n"
        "print(\"w\")\n"
        "print(actormove(a, 4, 0))\n"
        "print(hitx(a, \"touch\"))\n"
        "print(hity(a, 16))\n"
        "print(hittile(a, \"touch\"))\n"
        "print(hitflags(a, 16))\n"
        "print(lastx(a))\n"
        "print(lasty(a))\n"
        "actorpos(a, lastx(a), lasty(a))\n"
        "print(actorx(a))\n"
        "print(lastx(a))\n"
        "print(actormove(a, 40, 0))\n"
        "print(actorx(a))\n"
        "tile(6, 2, 0)\n"
        "print(hittile(a, 16))\n"
        "print(gettile(6, 2))\n"
        "waitframe()\n"
        "print(lastx(b))\n"
        "print(actorx(b))\n");
    {
        static const char *const want[] = {"16", "6", "2", "9", "4", "40", "16", "40", "44", "16", "80", "9", "0", "100", "102"};
        CHECK(rows_after("w", want, 15));
    }
    run_program("gfx(8); a = actor(1, 0, 0); print(hitx(a, 3))\n");
    CHECK(shows("the side is 1"));
    run_program("gfx(8); a = actor(1, 0, 0); print(hittile(a, \"over\"))\n");
    CHECK(shows("the side is 1"));
    run_program("gfx(8); print(hitflags(5, 2))\n");
    CHECK(shows("there is no actor 5"));

    /* a box of its own inside the picture */
    run_program(
        "gfx(8); newmap(30, 20); settileflags(1, 1); tilefill(6, 0, 1, 10, 1)\n"
        "a = actor(1, 10, 10); actorbox(a, 2, 0, 4, 8)\n"
        "actormove(a, 100, 0)\n"
        "print(actorx(a))\n");
    CHECK(printed("42"));                                                   /* the box is x + 2 to x + 6, and stops at 48 */

    /* infinite scrolling: the map repeats, the camera is kept within one map, the actors wrap */
    run_program(
        "gfx(8); palette(\"4\", 255, 0, 0); tiledef(1, \"" R64("4") "\"); sprdef(1, \"" R64("7") "\"); newmap(64, 32); tile(0, 0, 1)\n"
        "print(\"w\")\n"
        "print(wrap(true))\n"
        "camera(512, 256)\n"
        "a = actor(1, 600, 300)\n"
        "waitframe()\n"
        "print(camx())\n"
        "print(camy())\n"
        "camera(1000000, 5000)\n"
        "print(camx())\n"
        "print(camy())\n"
        "b = actor(1, 510, 5); actorvel(b, 4, 0)\n"
        "waitframe()\n"
        "print(actorx(b))\n");
    {
        static const char *const want[] = {"true", "0", "0", "64", "136", "2"};
        CHECK(rows_after("w", want, 6));
    }
    run_program(
        "gfx(8); palette(\"4\", 255, 0, 0); tiledef(1, \"" R64("4") "\"); sprdef(1, \"" R64("7") "\"); newmap(64, 32); tile(0, 0, 1); wrap(1)\n"
        "camera(512, 256)\n"
        "a = actor(1, 600, 300)\n"
        "waitframe()\n");
    CHECK(image[0][0] == '4' && image[7][7] == '4');                             /* the tile at the origin again after one map */
    CHECK(image[44][88] == '7' && image[51][95] == '7');                         /* an actor 88, 44 from the camera, whatever the lap */
    run_program("gfx(8); newmap(10, 10); print(wrap(1))\n");             /* 80 x 80 pixels: too small for the actors to wrap */
    CHECK(printed("false"));
}

static void test_game_input_and_errors(void)
{
    run_held = PLAT_BTN_LEFT;
    run_down = PLAT_BTN_START;
    run_program(
        "print(\"b\")\n"
        "print(btn(0, \"left\"))\n"
        "print(btn(0, 4))\n"
        "print(btn(0, \"a\"))\n"
        "print(btn(0, 4 + 16))\n"
        "print(btn(1, \"left\"))\n"
        "print(pressed(0, \"START\"))\n"
        "print(pressed(0, 256))\n"
        "if btn(0, \"left\") then print(\"held\") end\n");
    {
        static const char *const want[] = {"true", "true", "false", "true", "false", "true", "true", "held"};
        CHECK(rows_after("b", want, 8));
    }
    run_held = run_down = 0;
    CHECK(env.game == NULL && presents == 0);                               /* these did not need the graphics */
    run_program("print(btn(0, \"jump\"))\n");
    CHECK(shows("btn(player, button): a number, or"));
    run_program("print(btn(2, 1))\n");
    CHECK(shows("the player is 0 to 1"));

    /* mistakes are reported with what to do and where, and the program stops */
    run_program("gfx(8)\na = actor(1, 0, 0)\nprint(actorx(7))\nprint(99)\n");
    CHECK(shows("Error: t.lua:3: actorx: there is no actor 7") && !printed("99"));
    CHECK(!env.game_active && freed_by_new());
    /* an error after a picture was shown: no waiting for a key, the text screen with the error is there at once */
    run_program("gfx(8)\nwaitframe()\nprint(actorx(7))\n");
    CHECK(shows("there is no actor 7") && !env.game_active);
    run_program("tile(0, 0, 1)\n");
    CHECK(shows("there is no map"));
    run_program("gfx(7)\n");
    CHECK(shows("the size of a tile is 8 or 16"));
    run_program("gfx(8); tiledef(300, \"1\")\n");
    CHECK(shows("n is 0 to 255"));
    run_program("gfx(8); print(actor(1, 0, 0)); actorsize(0, 5, 1)\n");
    CHECK(shows("1 to 4 of each"));
    run_program("gfx(8); newmap(0, 5)\n");
    CHECK(shows("at most"));
    run_program("gfx(8); newmap(4, 4); tile(\"x\", 0, 1)\n");
    CHECK(shows("bad argument #1 to 'tile' (number expected, got string)"));
    /* a number with a fraction where a whole one is wanted is rounded down (a pixel position divided by 8 is a tile position) */
    run_program("gfx(8); newmap(8, 8); tile(17 / 8, 2.9, 5); print(gettile(2, 2))\n");
    CHECK(printed("5"));

    /* without a tile screen the graphics functions still work, and waitframe says so */
    game_hooks_on = 0;
    run_program("gfx(8); newmap(4, 4); tile(1, 1, 2); print(gettile(1, 1)); waitframe()\nprint(99)\n");
    CHECK(printed("2") && shows("no tile screen") && !printed("99"));
    game_hooks_on = 1;

    /* Ctrl+C stops a program that loops over waitframe, and the text screen is back */
    fresh();
    CHECK(put_file("/sd/t.lua", "gfx(8)\nwhile true do\n  waitframe()\nend\n") > 0);
    type("LOAD t\nRUN\n^C");
    type("6 * 7\n");
    CHECK(go() == -1);
    CHECK(shows("Break") && row_of("42") >= 0 && !env.game_active && freed_by_new());

    /* the picture goes away when the program ends, with no key: the run is over and the text screen is back (nothing is presented after the last waitframe) */
    fresh();
    CHECK(put_file("/sd/t.lua", "gfx(8); waitframe()\n") > 0);
    type("LOAD t\nRUN\n");
    CHECK(go() == -1);
    CHECK(presents == 1 && !env.game_active && shows("Ready."));
    tl_env_close(&env);
    CHECK(allocs == releases && env.game == NULL && lua_bytes == 0);   /* everything given back, Lua's memory too */
    /* a long computation with the picture up: the poll hook keeps the machine going (on the board the hang monitor would reset it otherwise) */
    run_program("gfx(8); waitframe()\nlocal s = 0\nfor i = 1, 2000000 do s = s + i end\nprint(\"s=\" .. s)\n");
    CHECK(printed("s=") && polls > 0);
}

static char *read_example(const char *name)
{
    static char text[65536];
    char path[64];
    snprintf(path, sizeof path, "lua/examples/%s", name);
    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    const size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    text[n] = 0;
    CHECK(n > 200 && n < sizeof text - 200);
    return text;
}

/* The example program: a ball that walks around a room and stops at the walls. */
static void test_game_example(void)
{
    const char *text = read_example("walk.lua");
    /* left for 21 frames: 2 pixels a frame; the camera follows, so the ball stays in the middle of the screen */
    fresh();
    frame_jump = 1;
    held = PLAT_BTN_LEFT;
    press_b_after = 21;
    frame_while_game = 0;
    CHECK(put_file("/sd/walk.lua", text) > 0);
    type("LOAD walk\nRUN\n");
    CHECK(go() == -1);
    CHECK(printed("118") && printed("Ready."));                       /* 160 - 21 * 2: B was down after the 21st wait */
    CHECK(pixels('4') == 52 && image[123][160] == '4' && image[120][160] == '2' && image[120][162] == '4');   /* the ball: 8 x 8 without its corners (the floor shows there), in the middle */
    CHECK(image[100][10] == 0 && image[100][100] == '2' && image[100][44] == '1');   /* left of the map is the backdrop (the camera is at -42), then its wall, then the floor */
    /* left for ever: it stops at the wall (the floor starts at x = 8) */
    fresh();
    frame_jump = 1;
    held = PLAT_BTN_LEFT | PLAT_BTN_UP;
    press_b_after = 150;
    CHECK(put_file("/sd/walk.lua", text) > 0);
    type("LOAD walk\nRUN\n");
    CHECK(go() == -1);
    {
        const int r = row_of("8");
        CHECK(r >= 0 && !strcmp(row(r + 1), "8"));
    }
    CHECK(frame_while_game == 0);                                     /* the running program never put the text screen up over the game */
}

/* examples/walk2.lua: walk.lua with the frame loop in run(); B ends it */
static void test_game_example2(void)
{
    static char text[8192];
    snprintf(text, sizeof text, "%s\nprint(\"cam=\" .. camx())\n", read_example("walk2.lua"));   /* the room is bigger than the screen, so the camera has to have moved */
    seed_count = 0;
    run_held = PLAT_BTN_RIGHT | PLAT_BTN_B;
    run_program(text);
    run_held = 0;
    CHECK(printed("Ready.") && !shows("Error"));
    CHECK(presents >= 1);
    CHECK(printed("cam=") && !printed("cam=0"));
}

/* examples/anim.lua: the walk cycle follows the arrow keys */
static void test_game_example_anim(void)
{
    static char text[8192];
    snprintf(text, sizeof text, "%s\nprint(\"anim=\" .. actoranim(p) .. \" x=\" .. actorx(p))\n", read_example("anim.lua"));
    seed_count = 0;
    run_held = PLAT_BTN_RIGHT | PLAT_BTN_B;
    run_program(text);
    run_held = 0;
    CHECK(printed("Ready.") && !shows("Error"));
    CHECK(printed("anim=2 x=161"));
}

/* examples/tiletest.lua: a program that checks the tile flags itself */
static void test_tile_flags_program(void)
{
    seed_count = 0;
    run_program(read_example("tiletest.lua"));
    CHECK(printed("done") && printed("Ready.") && !shows("FAIL"));
    int oks = 0;
    for (int r = 0; r < 25; r++)
        oks += !strncmp(row(r), "ok   ", 5);
    CHECK(oks >= 20);
    type("RUN\n");                                   /* and again: the second run must not find anything left by the first */
    CHECK(go() == -1);
    CHECK(printed("done") && !shows("FAIL"));
}

/* ---- onframe and run: the routine the system calls once a frame ---- */

static void test_game_callbacks(void)
{
    seed_count = 0;
    /* a function: it gets the frames that went by, the actors move between calls, and a result that is not nil or false ends run */
    run_program(
        "gfx(8)\n"
        "newmap(20, 12)\n"
        "a = actor(1, 10, 10)\n"
        "actorvel(a, 1, 0)\n"
        "function update(k)\n"
        "  actoruser(a, actoruser(a) + k)\n"
        "  if actoruser(a) >= 5 then\n"
        "    return 7\n"
        "  end\n"
        "end\n"
        "onframe(update)\n"
        "print(\"run=\" .. run())\n"
        "print(\"x=\" .. actorx(a))\n"
        "print(\"u=\" .. actoruser(a))\n");
    CHECK(printed("run=7") && printed("x=15") && printed("u=5") && printed("Ready."));
    CHECK(presents == 5);
    run_jump = 2;                                   /* the frames that went by arrive in the argument; a name in a string is the function of that name */
    run_program(
        "gfx(8)\n"
        "a = actor(1, 0, 0)\n"
        "function update(k)\n"
        "  actoruser(a, actoruser(a) + k)\n"
        "  return actoruser(a) >= 6\n"
        "end\n"
        "onframe(\"update\")\n"
        "run()\n"
        "print(\"u=\" .. actoruser(a))\n");
    run_jump = 1;
    CHECK(printed("u=7") && printed("Ready."));   /* (the first frame counts as 1, then 2 each: 1 3 5 7) */

    /* the routine changes the program's variables; its locals are its own */
    run_program("gfx(8)\nc = 10\nonframe(function(k)\n  c = c + 1\n  local d = 5\n  return c >= 13\nend)\nrun()\nprint(\"c=\" .. c .. \" d=\" .. tostring(d))\n");
    CHECK(printed("c=13 d=nil") && printed("Ready."));
    /* a closure keeps what it was made with */
    run_program("gfx(8)\nlocal function make(n)\n  return function(k) return n + k end\nend\nonframe(make(3))\nprint(\"r=\" .. run())\nonframe(make(40))\nprint(\"t=\" .. run())\n");
    CHECK(printed("r=4") && printed("t=41") && printed("Ready."));
    /* a coroutine: a game written as a straight loop, moved on one frame at a time by the routine */
    run_program(
        "gfx(8)\n"
        "local game = coroutine.wrap(function()\n"
        "  for i = 1, 3 do coroutine.yield() end\n"
        "  return \"over\"\n"
        "end)\n"
        "onframe(function(k) return game() end)\n"
        "print(\"g=\" .. run())\n");
    CHECK(printed("g=over") && presents == 4);

    /* waitframe inside the loop is an error, and so is a second run or onframe */
    run_program("gfx(8)\nonframe(function(k) waitframe() end)\nrun()\nprint(\"after\")\n");
    CHECK(shows("waitframe cannot be used while run() is looping") && !printed("after") && !printed("Ready."));
    run_program("gfx(8)\nonframe(function(k) run() end)\nrun()\n");
    CHECK(shows("run cannot be used while run is looping") && !printed("Ready."));
    run_program("gfx(8)\nonframe(function(k) onframe(nil) end)\nrun()\n");
    CHECK(shows("onframe cannot be used while run() is looping") && !printed("Ready."));
    run_program("gfx(8)\nonframe(function(k) return true end)\nrun()\nwaitframe()\nprint(\"ok\")\n");   /* after run it is allowed again */
    CHECK(printed("ok") && printed("Ready."));
    /* an error in the routine caught by the program: run can be used again */
    run_program("gfx(8)\nonframe(function(k) error(\"inside\") end)\nprint(pcall(run))\nonframe(function(k) return 1 end)\nprint(\"again=\" .. run())\n");
    CHECK(shows("inside") && printed("again=1") && printed("Ready."));

    /* mistakes: no routine, a name that is not one, a number, a routine forgotten */
    run_program("gfx(8)\nrun()\n");
    CHECK(shows("run(): onframe(routine) says what to call each frame") && !printed("Ready."));
    run_program("gfx(8)\nonframe(\"nothing\")\n");
    CHECK(shows("there is no function called \"nothing\"") && !printed("Ready."));
    run_program("gfx(8)\nonframe(5)\n");
    CHECK(shows("onframe(routine): a function, or the name of one") && !printed("Ready."));
    run_program("gfx(8)\nonframe(function(k) return 1 end)\nonframe(nil)\nrun()\n");
    CHECK(shows("onframe(routine) says what to call each frame") && !printed("Ready."));

    /* an error inside the routine stops the program, once; os.exit inside it ends the program */
    run_program("gfx(8)\nonframe(function(k)\n  actorpos(99, 1, 1)\nend)\nrun()\nprint(\"after\")\n");
    CHECK(shows("Error: t.lua:3: actorpos: there is no actor 99") && !printed("after") && !printed("Ready."));
    run_program("gfx(8)\nonframe(function(k)\n  print(\"in\")\n  os.exit()\nend)\nrun()\nprint(\"after\")\n");
    CHECK(printed("in") && !printed("after") && printed("Ready.") && !shows("Error"));

    /* Ctrl+C ends a loop whose routine never asks to stop; run() can be used again at the prompt */
    fresh();
    CHECK(put_file("/sd/t.lua", "gfx(8)\nonframe(function(k) end)\nrun()\nprint(\"after\")\n") > 0);
    type("LOAD t\nRUN\n^C");
    CHECK(go() == -1 && shows("Break") && !shows("after"));
    type("1\nonframe(function(k) return 5 end)\nrun()\n");
    CHECK(go() == -1 && last_row_of("1") > row_of("Break") && strcmp(row(last_row_of("] run()") + 1), "5") == 0);

    /* a long run that makes a string every frame: Lua's memory must not grow with the number of frames (compared after 500 frames and after 4000) */
    {
        size_t kb[2];
        const int frames[2] = {500, 4000};
        for (int i = 0; i < 2; i++) {
            char prog[600];
            snprintf(prog, sizeof prog,
                     "gfx(8)\n"
                     "a = actor(1, 0, 0)\n"
                     "onframe(function(k)\n"
                     "  local n = actoruser(a) + 1\n"
                     "  actoruser(a, n)\n"
                     "  local s = \"frame \" .. n .. \" of the long run\"\n"
                     "  return n >= %d\n"
                     "end)\n"
                     "run()\n"
                     "collectgarbage()\n"
                     "print(\"u=\" .. actoruser(a))\n",
                     frames[i]);
            run_program(prog);
            char want[24];
            snprintf(want, sizeof want, "u=%d", frames[i]);
            CHECK(printed(want) && printed("Ready."));
            kb[i] = lua_bytes;
        }
        CHECK(kb[0] > 0 && kb[1] < kb[0] + 4 * 1024);   /* 3500 more frames, less than 4 KB more */
    }
}

/* ---- follow: the camera follows an actor ---- */

static void test_game_follow(void)
{
    seed_count = 0;
    /* the middle of the actor in the middle of the screen (320 x 240): an actor of 8 pixels at 400, 300 has its middle at 404, 304 */
    run_program(
        "gfx(8)\n"
        "newmap(100, 80)\n"
        "a = actor(1, 400, 300)\n"
        "follow(a)\n"
        "waitframe()\n"
        "print(\"c1=\" .. camx() .. \",\" .. camy())\n"
        "actorpos(a, 500, 300)\n"
        "waitframe()\n"
        "print(\"c2=\" .. camx() .. \",\" .. camy())\n"
        "actorfree(a)\n"
        "actorpos(0, 0, 0)\n");
    CHECK(printed("c1=244,184") && printed("c2=344,184"));
    CHECK(shows("no actor 0") && !printed("Ready."));                       /* (the actor is gone) */
    run_program(
        "gfx(8)\n"
        "newmap(100, 80)\n"
        "a = actor(1, 400, 300)\n"
        "follow(a)\n"
        "waitframe()\n"
        "actorfree(a)\n"
        "waitframe()\n"
        "waitframe()\n"
        "print(\"c3=\" .. camx() .. \",\" .. camy())\n"
        "camera(10, 20)\n"
        "waitframe()\n"
        "print(\"c4=\" .. camx() .. \",\" .. camy())\n");
    CHECK(printed("c3=244,184") && printed("c4=10,20") && printed("Ready."));   /* freeing the actor ends it, and camera is then the program's */

    /* a dead zone: the camera moves only as far as it must to keep the middle of the actor inside it */
    run_program(
        "gfx(8)\n"
        "newmap(100, 80)\n"
        "a = actor(1, 400, 300)\n"
        "camera(244, 184)\n"
        "follow(a, 100, 60)\n"
        "local function at(x, y, name)\n"
        "  actorpos(a, x, y)\n"
        "  waitframe()\n"
        "  print(name .. \"=\" .. camx() .. \",\" .. camy())\n"
        "end\n"
        "at(400, 300, \"d1\")\n"
        "at(436, 300, \"d2\")\n"
        "at(466, 300, \"d3\")\n"
        "at(466, 360, \"d4\")\n"
        "at(100, 360, \"d5\")\n");
    CHECK(printed("d1=244,184") && printed("d2=244,184") && printed("d3=260,184") && printed("d4=260,214") && printed("d5=0,214"));

    /* the edges of a map that does not repeat; followlimit(false) lets it go past them */
    run_program(
        "gfx(8)\n"
        "newmap(100, 80)\n"
        "a = actor(1, 5, 5)\n"
        "follow(a)\n"
        "waitframe()\n"
        "print(\"e1=\" .. camx() .. \",\" .. camy())\n"
        "actorpos(a, 790, 630)\n"
        "waitframe()\n"
        "print(\"e2=\" .. camx() .. \",\" .. camy())\n"
        "followlimit(false)\n"
        "actorpos(a, 5, 5)\n"
        "waitframe()\n"
        "print(\"e3=\" .. camx() .. \",\" .. camy())\n"
        "newmap(30, 20)\n"
        "followlimit(true)\n"
        "waitframe()\n"
        "print(\"e4=\" .. camx() .. \",\" .. camy())\n");
    CHECK(printed("e1=0,0") && printed("e2=480,400") && printed("e3=-151,-111") && printed("e4=-40,-40"));   /* (a map of 240 x 160 pixels is smaller than the screen both ways: it is centred) */

    /* smooth: a fraction of the way each frame, and all of it in the end */
    run_program(
        "gfx(8)\n"
        "newmap(100, 80)\n"
        "a = actor(1, 400, 300)\n"
        "camera(0, 0)\n"
        "follow(a, 0, 0, 3)\n"
        "waitframe()\n"
        "print(\"s1=\" .. camx() .. \",\" .. camy())\n"
        "for i = 1, 80 do\n"
        "  waitframe()\n"
        "end\n"
        "print(\"s2=\" .. camx() .. \",\" .. camy())\n");
    CHECK(printed("s1=61,46") && printed("s2=244,184") && printed("Ready."));

    /* a map that repeats: the short way round the seam (512 pixels across) */
    run_program(
        "gfx(8); newmap(64, 32); wrap(true)\n"
        "a = actor(1, 500, 100)\n"
        "follow(a)\n"
        "waitframe()\n"
        "print(\"w1=\" .. camx() .. \",\" .. camy())\n"
        "actorpos(a, 8, 100)\n"
        "waitframe()\n"
        "print(\"w2=\" .. camx() .. \",\" .. camy())\n"
        "follow(a, 0, 0, 3)\n"
        "actorpos(a, 500, 100)\n"
        "waitframe()\n"
        "waitframe()\n"
        "actorpos(a, 8, 100)\n"
        "camera(344, 240)\n"
        "waitframe()\n"
        "print(\"w3=\" .. camx() .. \",\" .. camy())\n");
    CHECK(printed("w1=344,240") && printed("w2=364,240") && printed("w3=349,240") && printed("Ready."));

    /* in run() too: the routine moves the actor, the camera follows */
    run_program(
        "gfx(8)\n"
        "newmap(100, 80)\n"
        "a = actor(1, 400, 300)\n"
        "follow(a)\n"
        "onframe(function(k)\n"
        "  actorpos(a, actorx(a) + 10, 300)\n"
        "  return actorx(a) >= 450\n"
        "end)\n"
        "run()\n"
        "print(\"r=\" .. camx() .. \",\" .. camy())\n");
    CHECK(printed("r=284,184") && printed("Ready."));   /* (the camera is set at the start of each frame, before the routine moves the actor: it is where the actor was at 440) */

    /* mistakes */
    run_program("gfx(8)\nfollow(5)\n");
    CHECK(shows("there is no actor 5") && !printed("Ready."));
    run_program("gfx(8)\na = actor(1, 0, 0)\nfollow(a, -1, 0)\n");
    CHECK(shows("width 0-320, height 0-240") && !printed("Ready."));
    run_program("gfx(8)\na = actor(1, 0, 0)\nfollow(a, 10, 10, 300)\n");
    CHECK(shows("smooth 0-255") && !printed("Ready."));
    run_program("gfx(8)\nfollow(-1)\nfollow(nil)\nprint(\"ok\")\n");
    CHECK(printed("ok") && printed("Ready."));
}

/* ---- files: io and os on tilefs, require, dofile, loadfile ---- */

static void test_file_functions(void)
{
    seed_count = 0;
    run_program(
        "local f = assert(io.open(\"data.txt\", \"w\"))\n"
        "print(\"t1=\" .. io.type(f))\n"
        "assert(f:write(\"line one\\n\", \"line two\\n\", 42, \" \", 3.5, \"\\n\") == f)\n"
        "f:close()\n"
        "print(\"t2=\" .. io.type(f) .. \" \" .. tostring(io.type(42)))\n"
        "for l in io.lines(\"data.txt\") do print(\"[\" .. l .. \"]\") end\n"
        "local g = io.open(\"data.txt\")\n"
        "print(\"r1=\" .. g:read(\"l\"))\n"
        "print(\"r2=\" .. tostring(g:read(\"L\") == \"line two\\n\"))\n"
        "local n1, n2 = g:read(\"n\", \"n\")\n"
        "print(\"r3=\" .. n1 .. \" \" .. math.type(n1) .. \" \" .. n2)\n"
        "print(\"r4=\" .. tostring(g:read(\"a\") == \"\\n\") .. \" \" .. tostring(g:read(\"l\")) .. \" \" .. tostring(g:read(0)))\n"
        "print(\"s1=\" .. g:seek(\"set\", 5) .. \" \" .. g:read(3))\n"
        "print(\"s2=\" .. g:seek(\"end\") .. \" \" .. g:seek(\"cur\", -4) .. \" \" .. g:read(\"l\"))\n"
        "g:close()\n"
        "print(\"c=\" .. tostring(select(2, pcall(g.read, g))))\n"
        "local a = io.open(\"data.txt\", \"a\")\n"
        "a:write(\"more\\n\")\n"
        "a:close()\n"
        "local h = io.open(\"data.txt\", \"r+\")\n"
        "h:seek(\"set\", 0)\n"
        "h:write(\"LINE\")\n"
        "h:seek(\"set\", 0)\n"
        "local all = h:read(\"a\")\n"
        "h:close()\n"
        "print(\"len=\" .. #all .. \" \" .. all:sub(1, 8))\n"
        "local count = 0\n"
        "local lf = io.open(\"data.txt\")\n"
        "for a, b in lf:lines(1, 2) do count = count + 1 end\n"
        "lf:close()\n"                                   /* (tilefs does not rename a file that is open) */
        "print(\"pairs=\" .. count)\n"
        "print(\"no=\" .. tostring(io.open(\"nothere.txt\")) .. \" \" .. select(2, io.open(\"nothere.txt\")))\n"
        "print(\"mv=\" .. tostring(os.rename(\"data.txt\", \"d2.txt\")) .. \" \" .. tostring(os.remove(\"d2.txt\")) .. \" \" .. tostring(os.remove(\"d2.txt\")))\n"
        "print(\"bad=\" .. tostring(pcall(io.open, \"x\", \"q\")))\n");
    {
        static const char *const want[] = {"[line one]", "[line two]", "[42 3.5]", "r1=line one", "r2=true", "r3=42 integer 3.5", "r4=true nil nil",
                                           "s1=5 one", "s2=25 21 3.5", "c=attempt to use a closed file", "len=30 LINE one", "pairs=10",
                                           "no=nil nothere.txt: no such file or directory", "mv=true true nil", "bad=false"};
        CHECK(row_of("t1=file") >= 0 && row_of("t2=closed file nil") >= 0);
        CHECK(rows_after("t2=", want, 15));
    }
    /* what a folder holds; making and listing */
    seed_file("/sd/lib/deep.lua", "return {name = \"deep\"}\n");
    seed_file("/sd/mylib.lua", "loads = (loads or 0) + 1\nlocal M = {}\nfunction M.twice(x) return 2 * x end\nreturn M\n");
    seed_file("/sd/other.lua", "local a, b = ...\nreturn 5, 6, a\n");
    run_program(
        "local d = os.dir()\n"
        "local names = {}\n"
        "for _, e in ipairs(d) do names[#names + 1] = e.name .. (e.dir and \"/\" or \"\") end\n"
        "table.sort(names)\n"
        "print(\"dir=\" .. table.concat(names, \",\"))\n"
        "print(\"nodir=\" .. tostring(os.dir(\"nowhere\")))\n"
        "local m = require(\"mylib\")\n"
        "print(\"req=\" .. m.twice(21) .. \" \" .. tostring(require(\"mylib\") == m) .. \" \" .. loads .. \" \" .. tostring(package.loaded.mylib == m))\n"
        "print(\"deep=\" .. require(\"lib.deep\").name)\n"
        "print(\"miss=\" .. tostring(select(2, pcall(require, \"nope\"))))\n"
        "print(\"do=\" .. table.concat({dofile(\"other.lua\")}, \",\"))\n"
        "local f = loadfile(\"other.lua\")\n"
        "print(\"lf=\" .. table.concat({f(\"x\")}, \",\") .. \" \" .. tostring(loadfile(\"nope.lua\")))\n"
        "print(\"clock=\" .. math.type(os.clock()) .. \" \" .. math.type(os.time()))\n");
    CHECK(printed("dir=lib/,mylib.lua,other.lua,t.lua"));
    CHECK(printed("nodir=nil") && printed("req=42 true 1 true") && printed("deep=deep") && printed("do=5,6") && printed("lf=5,6,x nil") && printed("clock=float integer"));
    CHECK(shows("miss=module 'nope' not found: cannot open nope.lua"));
    seed_count = 0;
    /* a program cannot reach the host or run other programs: these are not there */
    run_program("print(\"gone=\" .. tostring(os.execute) .. tostring(io.popen) .. tostring(package.loadlib) .. tostring(debug) .. tostring(os.getenv))\n");
    CHECK(printed("gone=nilnilnilnilnil"));
    /* the libraries that are there */
    run_program("print(\"libs=\" .. type(string.format) .. type(table.sort) .. type(math.floor) .. type(utf8.char) .. type(coroutine.wrap))\nprint(utf8.char(72, 105))\n");
    CHECK(printed("libs=functionfunctionfunctionfunctionfunction") && printed("Hi"));
    /* files a program left open are closed when NEW (or the next RUN) starts afresh */
    run_program("f = io.open(\"keep.txt\", \"w\")\nf:write(\"x\")\n");
    CHECK(fs_unmount("sd") == FS_EBUSY);
    type("NEW\n");
    CHECK(go() == -1 && fs_unmount("sd") == 0 && fs_mount("sd", &fs_ram_ops, &disk) == 0);
}

/* ---- more than one tile layer ---- */

static void test_game_layers(void)
{
    seed_count = 0;
    /* two layers: 1 at the back, 2 in front; a see-through pixel of layer 2 shows layer 1; the map functions work on the layer layer() chose */
    run_program(
        "gfx(8)\n"
        "tiledef(1, string.rep(\"1\", 64))\n"
        "tiledef(2, string.rep(\"....2222\", 8))\n"
        "newmap(8, 8)\n"
        "tile(0, 0, 1)\n"
        "print(\"l\")\n"
        "print(newmap(8, 8, 2))\n"
        "print(layer(2))\n"
        "tile(0, 0, 2)\n"
        "print(layer())\n"
        "print(gettile(0, 0))\n"
        "layer(1)\n"
        "print(gettile(0, 0))\n"
        "waitframe()\n");
    {
        static const char *const want[] = {"2", "1", "2", "2", "1"};
        CHECK(rows_after("l", want, 5));
    }
    CHECK(image[0][0] == '1' && image[0][3] == '1' && image[0][4] == '2' && image[7][7] == '2' && image[0][8] == 0);
    CHECK(shown_g.layers[0].kind == TG_LAYER_TILES && shown_g.layers[1].kind == TG_LAYER_TILES && shown_g.layers[2].kind == TG_LAYER_OFF);

    /* parallax: layer 2 at half the speed of the main camera; then not moving at all, with an offset */
    run_program(
        "gfx(8); tiledef(1, string.rep(\"1\", 64)); tiledef(2, string.rep(\"2\", 64))\n"
        "newmap(64, 32); tile(10, 0, 1)\n"
        "newmap(64, 32, 2); layer(2); tile(10, 1, 2)\n"
        "parallax(2, 0.5)\n"
        "camera(40, 0)\n"
        "print(\"c=\" .. camx())\n"
        "waitframe()\n");
    CHECK(printed("c=40"));
    CHECK(image[0][40] == '1' && image[0][47] == '1' && image[0][39] == 0 && image[0][48] == 0);   /* layer 1: the tile at x 80, camera 40 */
    CHECK(image[8][60] == '2' && image[8][67] == '2' && image[8][59] == 0 && image[8][68] == 0);   /* layer 2: camera 20 */
    run_program(
        "gfx(8); tiledef(2, string.rep(\"2\", 64))\n"
        "newmap(64, 32); newmap(64, 32, 2); layer(2); tile(1, 1, 2)\n"
        "parallax(2, 0, 0, -4, -2)\n"
        "camera(300, 100)\n"
        "waitframe()\n");
    CHECK(image[10][12] == '2' && image[17][19] == '2' && image[9][12] == 0 && image[10][11] == 0);   /* the tile at 8, 8 seen from -4, -2, whatever the camera */

    /* an actor between two layers: in front of layer 1 and behind layer 2, then in front of both */
    static const char draw_between[] =
        "gfx(8); tiledef(1, string.rep(\"1\", 64)); tiledef(2, string.rep(\"2\", 32) .. string.rep(\".\", 32)); sprdef(1, string.rep(\"7\", 64))\n"
        "newmap(8, 8); tile(1, 1, 1)\n"
        "newmap(8, 8, 2); layer(2); tile(1, 1, 2)\n"
        "a = actor(1, 8, 8)\n"
        "print(\"was \" .. actorlayer(a))\n"
        "actorlayer(a, %d)\n"
        "waitframe()\n";
    char prog[600];
    snprintf(prog, sizeof prog, draw_between, 1);
    run_program(prog);
    CHECK(printed("was 4"));
    CHECK(image[8][8] == '2' && image[12][8] == '7');      /* the top half of layer 2's tile hides it; below, it is in front of layer 1 */
    snprintf(prog, sizeof prog, draw_between, 2);
    run_program(prog);
    CHECK(image[8][8] == '7' && image[12][8] == '7');
    snprintf(prog, sizeof prog, draw_between, 0);
    run_program(prog);
    CHECK(image[8][8] == '2' && image[12][8] == '1');      /* behind both */

    /* the solid layer: actormove stops at the tiles of the layer solidlayer() chose; tileflag and tilebox look at the current layer */
    run_program(
        "gfx(8); settileflags(1, 1)\n"
        "newmap(30, 20)\n"
        "newmap(30, 20, 2); layer(2); tilefill(6, 0, 1, 10, 1)\n"
        "a = actor(1, 10, 10)\n"
        "print(\"s\")\n"
        "print(actormove(a, 100, 0) .. \" \" .. actorx(a))\n"
        "actorpos(a, 10, 10)\n"
        "print(solidlayer(2))\n"
        "print(actormove(a, 100, 0) .. \" \" .. actorx(a))\n"
        "print(solidlayer())\n"
        "print(tileflag(50, 4) .. \" \" .. tilebox(0, 0, 60, 10))\n"
        "layer(1)\n"
        "print(tileflag(50, 4) .. \" \" .. tilebox(0, 0, 60, 10))\n");
    {
        static const char *const want[] = {"0 110", "1", "2 40", "2", "1 1", "0 0"};
        CHECK(rows_after("s", want, 6));
    }

    /* wrap on a layer that is not the solid one: it repeats, the actors do not wrap; on the solid one they do */
    run_program(
        "gfx(8); newmap(64, 32); newmap(64, 32, 2)\n"
        "layer(2)\n"
        "print(\"w\")\n"
        "print(wrap(true))\n"
        "a = actor(1, 600, 0)\n"
        "print(actorx(a))\n"
        "layer(1)\n"
        "print(wrap(true))\n"
        "actorpos(a, 600, 0); waitframe()\n"
        "print(actorx(a))\n");
    {
        static const char *const want[] = {"true", "600", "true", "88"};
        CHECK(rows_after("w", want, 4));
    }

    /* follow moves the main camera, and the other layers with it */
    run_program(
        "gfx(8); tiledef(2, string.rep(\"2\", 64))\n"
        "newmap(100, 80); newmap(100, 80, 2); layer(2); tile(30, 12, 2)\n"
        "parallax(2, 0.5)\n"
        "a = actor(1, 400, 300); follow(a)\n"
        "waitframe()\n"
        "print(\"f=\" .. camx() .. \",\" .. camy())\n");
    CHECK(printed("f=244,184"));
    CHECK(image[4][118] == '2' && image[4][117] == 0 && image[3][118] == 0);   /* layer 2's camera at 122, 92: the tile at 240, 96 is at 118, 4 */

    /* mistakes */
    run_program("gfx(8); newmap(8, 8, 5)\n");
    CHECK(shows("newmap(width, height, layer): the layer is 1 to 4"));
    run_program("gfx(8); layer(0)\n");
    CHECK(shows("layer(n): the layer is 1 to 4"));
    run_program("gfx(8); newmap(8, 8); layer(3); tile(0, 0, 1)\n");
    CHECK(shows("there is no map on layer 3"));
    run_program("gfx(8); newmap(8, 8); a = actor(1, 0, 0); solidlayer(3); actormove(a, 1, 0)\n");
    CHECK(shows("actormove: there is no map on layer 3, the solid layer"));
    run_program("gfx(8); parallax(9, 1)\n");
    CHECK(shows("the layer is 1 to 4"));
    run_program("gfx(8); a = actor(1, 0, 0); actorlayer(a, 5)\n");
    CHECK(shows("actorlayer(actor, n): n is 0"));

    /* four layers, all given back by NEW */
    run_program("gfx(8)\nfor n = 1, 4 do newmap(20, 20, n) end\nwaitframe()\nprint(\"four\")\n");
    CHECK(printed("four") && shown_g.layers[3].kind == TG_LAYER_TILES && allocs > releases);
    CHECK(freed_by_new());
}

/* examples/layers.lua: four layers, the ball behind the panel */
static void test_game_example_layers(void)
{
    static char text[8192];
    snprintf(text, sizeof text, "%s\nprint(\"layers=\" .. layer() .. \" \" .. solidlayer())\n", read_example("layers.lua"));
    seed_count = 0;
    run_held = PLAT_BTN_RIGHT | PLAT_BTN_B;
    run_program(text);
    run_held = 0;
    CHECK(printed("Ready.") && !shows("Error") && printed("layers=4 3"));
    for (int i = 0; i < TG_MAX_LAYERS; i++)
        CHECK(shown_g.layers[i].kind == TG_LAYER_TILES);
    CHECK(image[0][0] == '6' && image[14][319] == '6' && image[15][100] == '7');   /* the panel, where it always is */
}

/* examples/platform.lua, the C platformer made again in Lua, played through btn and pressed by a bot (which reads the global `game`):
 *   "jump"    the C game's test bot (tests/test_game.c): runs right, and jumps the walls, the gaps and the walkers;
 *   "walk"    only holds right;
 *   "late"    is "jump", but runs off the edges and jumps `n` frames after (coyote time);
 *   "random"  buttons at random (from the seed n), each held for 1 to 24 frames, mostly right; Start too, so it plays on after a game over;
 *   "left"    only holds left.
 * At the end of the game (but for "random"), or once it has made `stop` frames' buttons (if stop is not -1), the bot holds Select, which ends the
 * program, and the program prints where the game was (its state, the frame ...), with a checksum of where it was before every frame. */
static const char platform_bot[] =
    "local BOT, STOP, N = \"%s\", %d, %d\n"
    "local CODE = {playing = 0, dying = 1, gameover = 2, win = 3}\n"
    "local bot_at, now, before, made, sum, air, seed, hold, cur = nil, {}, {}, 0, 0, 0, N, 0, {}\n"
    "local function solid(x, y)\n"
    "  if x < 0 or x >= 1920 then return true end\n"
    "  local was = layer(2)\n"
    "  local f = tileflag(x, y)\n"
    "  layer(was)\n"
    "  return f & 1 ~= 0\n"
    "end\n"
    "local function think()\n"
    "  if frames() == bot_at then return end\n"
    "  bot_at = frames()\n"
    "  before, now = now, {}\n"
    "  local g = game\n"
    "  local x, y = math.tointeger(actorx(g.p.a) * 256), math.tointeger(actory(g.p.a) * 256)\n"
    "  if (STOP >= 0 and made >= STOP) or (BOT ~= \"random\" and (g.state == \"win\" or g.state == \"gameover\")) then\n"
    "    ended = ended or string.format(\"%%s %%d: coins %%d score %%d lives %%d x %%d y %%d cam %%d sum %%08x\", g.state, g.frame, g.coins,\n"
    "                                   g.score, g.lives, x, y, camx(), sum)\n"
    "    now.select = true\n"
    "    return\n"
    "  end\n"
    "  made = made + 1\n"
    "  sum = (sum * 31 + x + y * 7 + g.score * 13 + g.lives * 17 + CODE[g.state] * 19 + (g.p.on_ground and 23 or 0)) & 0xFFFFFFFF\n"
    "  if BOT == \"random\" then\n"
    "    if hold == 0 then\n"
    "      seed = (seed * 1103515245 + 12345) & 0xFFFFFFFF\n"
    "      local r = seed >> 16\n"
    "      cur = {left = r %% 8 == 0, right = r %% 8 >= 2, b = (r >> 3) & 1 == 1, a = (r >> 4) & 1 == 1, start = (r >> 5) & 1 == 1}\n"
    "      seed = (seed * 1103515245 + 12345) & 0xFFFFFFFF\n"
    "      hold = 1 + (seed >> 16) %% 24\n"
    "    end\n"
    "    hold = hold - 1\n"
    "    for k, v in pairs(cur) do now[k] = v end\n"
    "    return\n"
    "  end\n"
    "  if BOT == \"left\" then now.left = true return end\n"
    "  now.right = true\n"
    "  if BOT == \"walk\" then return end\n"
    "  now.a = true\n"
    "  local p = g.p\n"
    "  local l, t = actorx(p.a) // 1 + p.ox, actory(p.a) // 1 + p.oy\n"
    "  local front, bottom = l + p.w, t + p.h\n"
    "  local wall = solid(front + 3, bottom - 4) or solid(front + 3, t + 2)\n"
    "  local edge = not solid(front + 1, bottom + 2) and not solid(front - 6, bottom + 2)\n"
    "  local enemy = false\n"
    "  for _, e in ipairs(g.enemies) do\n"
    "    local ex, ey = actorx(e.a) // 1 + e.ox, actory(e.a) // 1 + e.oy\n"
    "    if e.alive and ex > front and ex - front < 34 and ey - t < 16 and t - ey < 16 then enemy = true end\n"
    "  end\n"
    "  air = p.on_ground and 0 or air + 1\n"
    "  if BOT == \"late\" then\n"
    "    if (p.on_ground and (wall or enemy)) or air == N then now.b = true\n"
    "    elseif not p.on_ground and p.vy < 0 then now.b = true end\n"
    "    return\n"
    "  end\n"
    "  if p.on_ground and (wall or edge or enemy) then now.b = true\n"
    "  elseif not p.on_ground and p.vy < 0 then now.b = true end\n"
    "end\n"
    "function btn(player, b) think() return now[b] or false end\n"
    "function pressed(player, b) think() return (now[b] and not before[b]) or false end\n";

static void shot(const char *name);

/* lua/examples/platform.tgf and platform.map, platgfx.lua's pictures and level */
static uint8_t platform_tgf[100000], platform_map[16384];   /* (room for a file the editor saved, with all 256 tiles) */
static size_t platform_tgf_len, platform_map_len;

static size_t example_data(const char *name, uint8_t *out, size_t cap)
{
    char path[64];
    snprintf(path, sizeof path, "lua/examples/%s", name);
    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    size_t n = 0;
    if (f) {
        n = fread(out, 1, cap, f);
        fclose(f);
    }
    CHECK(n > 1000 && n < cap);
    return n;
}

static const char *platform_program;   /* the example played: platform.lua, or platgfx.lua (with its two files on the card) */

/* A game of the example with a bot: `before` runs first (after the bot's code), `after` when the program has ended */
static void play_platform(const char *bot, int stop, int n_arg, const char *before, const char *after)
{
    static char text[65536];
    const int n = snprintf(text, sizeof text, platform_bot, bot, stop, n_arg);
    snprintf(text + n, sizeof text - (size_t)n, "%s\n%s\nprint(ended)\n%s\n", before, read_example(platform_program), after);
    seed_count = 0;
    if (!strcmp(platform_program, "platgfx.lua")) {
        seed_data("/sd/platform.tgf", platform_tgf, platform_tgf_len);
        seed_data("/sd/platform.map", platform_map, platform_map_len);
    }
    run_program(text);
}

static void run_platform(const char *bot, int stop, int n_arg, const char *shot_name)
{
    play_platform(bot, stop, n_arg, "", "");
    CHECK(printed("Ready.") && !shows("Error"));
    if (shot_name) {
        char name[64];
        snprintf(name, sizeof name, "%.*s_%s", (int)strcspn(platform_program, "."), platform_program, shot_name);
        shot(name);
    }
}

/* The Lua game's rules are the C game's, to the 256th of a pixel, so with the same buttons it goes as the C game does: the lines are the ones the C
 * game gives with the same bots (test_game.c, test_same_lines_as_lua, checks them there): the state, the frame, the coins, the score, the lives,
 * where the player is (in 256ths of a pixel), the camera, and the checksum of where the player was, whether on the ground, the score, the lives
 * and the state before every frame. */
static void check_platform(const char *program)
{
    platform_program = program;
    run_platform("jump", -1, 0, "win");
    CHECK(printed("win 884: coins 19 score 1390 lives 3 x 467976 y 45056 cam 1600 sum 261aca78"));
    CHECK(pixels('Y') > 200 && pixels(252) > 200);                    /* YOU WIN! in yellow, the score and PRESS START in white */
    CHECK(image[100][247] == 'm' && image[100][248] == 'k' && image[100][246] != 'm');   /* the flag pole, at 1840 - 1600: light, dark */
    CHECK(image[39][240] == 'P' && image[39][246] == 'P' && image[39][247] == 'm');      /* the flag, to the left of it */
    CHECK(image[21][245] == 'O' && image[21][250] == 'O' && image[16][247] != 'm');      /* the gold ball on the top, and nothing above */
    run_platform("walk", -1, 0, "over");                     /* right only: the first walker takes all three lives */
    CHECK(printed("gameover 702: coins 0 score 0 lives 0 x 59992 y 170696 cam 82 sum 94e426ad"));
    CHECK(pixels('Y') > 200);                                          /* GAME OVER */
    run_platform("jump", 300, 0, "300");                     /* in the air over the stairs, after a coin and a walker */
    CHECK(printed("playing 300: coins 3 score 130 lives 3 x 163806 y 14728 cam 487 sum 6cc7fde9"));
    CHECK(pixels('Y') == 0);
    run_platform("late", -1, 4, NULL);                                /* 4 frames after running off an edge a jump still works ... */
    CHECK(printed("win 884: coins 14 score 1240 lives 3 x 468600 y 45056 cam 1600 sum f3116750"));
    run_platform("late", -1, 5, NULL);                                /* ... 5 is too late (a coyote time of 5 or 7 frames fails one of these) */
    CHECK(printed("gameover 822: coins 0 score 300 lives 0 x 111500 y 192544 cam 283 sum c6d5d9c3"));
    run_platform("random", 4000, 1, NULL);                            /* (it played on after a game over) */
    CHECK(printed("playing 94: coins 1 score 10 lives 3 x 49282 y 45056 cam 40 sum 44eff1b1"));
    run_platform("random", 4000, 2, NULL);                            /* (with a stomp that is only just one) */
    CHECK(printed("playing 1168: coins 5 score 150 lives 2 x 140156 y 36864 cam 395 sum 7f15267d"));
    run_platform("left", 100, 0, NULL);                               /* the left end of the level is a wall: the box stops at 0 */
    CHECK(printed("playing 100: coins 0 score 0 lives 3 x -768 y 45056 cam 0 sum 1e80294f"));
    /* the first picture */
    run_platform("jump", 0, 0, "start");
    CHECK(printed("playing 0: coins 0 score 0 lives 3 x 8192 y 45056 cam 0 sum 00000000") && presents == 1);
    CHECK(image[184][40] == 'o' && image[182][42] == 'q');            /* the player at 32, 176: its body, and its eye's white */
    CHECK(image[186][295] == 'u');                                     /* the first walker, a fraction of a pixel to the left of 288 */
    CHECK(image[168][136] == 'H' && image[166][136] == 'J');          /* the first coin, at tile 8, 10 */
    CHECK(image[193][10] == 'c' && image[200][10] != 'c');            /* the grass's light top, and the dirt under it */
    CHECK(image[20][300] == 0 && image[170][0] == 'K' && image[191][0] == 'L');   /* the sky (the backdrop), the far hills, the near ones */
    CHECK(image[8][14 * 16 + 8] == 'H' && image[8][18 * 16 + 8] == 'o');   /* the coin and the player on the line at the top */
    CHECK(pixels('Y') == 0 && pixels(252) > 100);                     /* the score in white, no message */
}

/* platform.lua, and platgfx.lua, which has the same game with its pictures and level in files, so it plays the same */
static void test_game_example_platform(void)
{
    platform_tgf_len = example_data("platform.tgf", platform_tgf, sizeof platform_tgf);
    platform_map_len = example_data("platform.map", platform_map, sizeof platform_map);
    check_platform("platform.lua");
    check_platform("platgfx.lua");
    /* platgfx.lua takes the marks of the player, the coins and the walkers off the map (the goal's stay: they are the flag pole) */
    play_platform("jump", 0, 0, "", "print(\"marks \" .. gettile(2, 11) .. gettile(8, 10) .. gettile(18, 11) .. gettile(115, 2))");
    CHECK(printed("marks 0006"));
    /* the level is the file's: the player's mark moved from column 2 to 5 in the map file moves the player */
    play_platform("jump", 0, 0, "gfx(16) local m = readmap(\"platform.map\") local L = m[2]\n"
                  "L[11 * L.w + 6], L[11 * L.w + 3] = L[11 * L.w + 3], 0 writemap(\"platform.map\", m)\n", "");
    CHECK(printed("playing 0: coins 0 score 0 lives 3 x 20480 y 45056 cam 0 sum 00000000"));
    /* and with no player's mark the program says what is missing */
    play_platform("jump", 0, 0, "gfx(16) local m = readmap(\"platform.map\") m[2][11 * m[2].w + 3] = 0 writemap(\"platform.map\", m)\n", "");
    CHECK(shows("Error") && shows("flag 32"));
}

/* examples/oneway.lua, played through btn and pressed by a script: runs of buttons held for some frames ("rj30" is right and jump for 30
 * frames, "-20" nothing for 20, "d" is down), the player first put at tx, ty if tx is not -1. At the script's end the bot holds Select, which
 * ends the program, and the program prints the state, the frames played, the gems, where the player is and whether it is on the ground. */
static const char oneway_bot[] =
    "local SCRIPT, TX, TY = \"%s\", %d, %d\n"
    "local runs = {}\n"
    "for tok in SCRIPT:gmatch(\"%%S+\") do\n"
    "  local keys, n = tok:match(\"^([%%a%%-]*)(%%d+)$\")\n"
    "  runs[#runs + 1] = {keys, tonumber(n)}\n"
    "end\n"
    "local run_i, left_in_run = 1, runs[1] and runs[1][2] or 0\n"
    "local bot_at, now, before, placed = nil, {}, {}, false\n"
    "local function think()\n"
    "  if frames() == bot_at then return end\n"
    "  bot_at = frames()\n"
    "  before, now = now, {}\n"
    "  local g = game\n"
    "  if TX >= 0 and not placed then actorpos(g.p.a, TX, TY) placed = true end\n"
    "  while run_i <= #runs and left_in_run == 0 do\n"
    "    run_i = run_i + 1\n"
    "    left_in_run = runs[run_i] and runs[run_i][2] or 0\n"
    "  end\n"
    "  if run_i > #runs then\n"
    "    ended = ended or string.format(\"%%s %%d: gems %%d x %%s y %%s ground %%s\", g.state, g.frame, g.got, actorx(g.p.a), actory(g.p.a),\n"
    "                                   tostring(g.p.on_ground))\n"
    "    now.select = true\n"
    "    return\n"
    "  end\n"
    "  local keys = runs[run_i][1]\n"
    "  now.right, now.left, now.b, now.down = keys:find(\"r\") ~= nil, keys:find(\"l\") ~= nil, keys:find(\"j\") ~= nil, keys:find(\"d\") ~= nil\n"
    "  left_in_run = left_in_run - 1\n"
    "end\n"
    "function btn(player, b) think() return now[b] or false end\n"
    "function pressed(player, b) think() return (now[b] and not before[b]) or false end\n";

static void run_oneway(const char *script, int tx, int ty)
{
    static char text[65536];
    const int n = snprintf(text, sizeof text, oneway_bot, script, tx, ty);
    snprintf(text + n, sizeof text - (size_t)n, "%s\nprint(ended)\n", read_example("oneway.lua"));
    seed_count = 0;
    run_program(text);
    CHECK(printed("Ready.") && !shows("Error"));
}

/* Tiles that may be gone through one way only, made of trigger tiles and the program's flags: planks (not entered going down), grates (not
 * going up), and gates to the right only and to the left only (not entered going left, going right). */
static void test_game_example_oneway(void)
{
#define UP3 "j30 -10 j30 -10 j30 -10 "                                   /* from the start, up through the three planks */
    /* planks: jumped up through, and stood on (feet at 176, 128 and 80) */
    run_oneway("j30 -30", -1, -1);
    CHECK(printed("playing 60: gems 0 x 32 y 160 ground true"));
    run_oneway(UP3 "-1", -1, -1);
    CHECK(printed("playing 121: gems 0 x 32 y 64 ground true"));
    shot("oneway_start");
    CHECK(image[72][40] == 'o' && image[80][40] == 'd' && image[176][40] == 'd');   /* the player on the top plank; the plank under it, and the lowest */
    CHECK(image[72][160 + 7] == 'h' && image[72][160 + 1] == 'g');   /* the gate to the right only: an arrow, a stripe */
    CHECK(image[8][4] == 252 && image[200][100] == 0);              /* the line at the top in white; the cave behind */
    /* down and jump on a plank drops through it, into the room under it, to its gem; down alone does not; and it jumps back up through it */
    run_oneway("j30 -10 j30 -10 r50 -20 dj1 -40", -1, -1);
    CHECK(printed("playing 191: gems 1 x 108.8125 y 160 ground true"));
    run_oneway("j30 -10 j30 -10 r50 -20 d20 -20", -1, -1);
    CHECK(printed("playing 190: gems 0 x 108.6016 y 112 ground true"));
    run_oneway("dj1 -40", -1, -1);                                     /* (on stone it is a jump: a hop, back onto the floor) */
    CHECK(printed("playing 41: gems 0 x 32 y 208.9688 ground true"));
    run_oneway("j30 -10 j30 -10 r50 -20 dj1 -40 j30 -30", -1, -1);
    CHECK(printed("playing 251: gems 1 x 108.8125 y 112 ground true"));
    /* the gate to the right only: through it, and back against it (the box's left edge at its right side, 176); half way into it, back out */
    run_oneway(UP3 "r95 -20", -1, -1);
    CHECK(printed("playing 235: gems 0 x 176.0781 y 64 ground true"));
    run_oneway(UP3 "r95 -20 l60 -10", -1, -1);
    CHECK(printed("playing 305: gems 0 x 173 y 64 ground true"));
    run_oneway(UP3 "r90 l90", -1, -1);
    CHECK(printed("playing 300: gems 0 x 52.26562 y 64 ground true"));
    /* the grate: over it to the gem, back and down through it, and up against its underside (the box's top at 96) */
    run_oneway(UP3 "r120 rj30 r20 -20 l40 -40 j17", -1, -1);
    CHECK(printed("playing 407: gems 1 x 221 y 94 ground false"));
    run_oneway(UP3 "r120 rj30 r20 -20 l40 -40 j30 -30", -1, -1);
    CHECK(printed("playing 450: gems 1 x 221 y 144.5312 ground true"));
    /* the gate to the left only: walked into from the start, the box stops with its right edge at its left side (160); from the other side,
     * through it */
    run_oneway("r120", -1, -1);
    CHECK(printed("playing 120: gems 0 x 147.4688 y 208 ground true"));
    run_oneway("l60", 200, 208);
    CHECK(printed("playing 60: gems 0 x 123.6562 y 208 ground true"));
    run_oneway("l36 r60", 200, 208);                                   /* all of the box in it (161 to 170), and back out to the right */
    CHECK(printed("playing 96: gems 0 x 215.7344 y 208 ground true"));
    /* all five gems */
    run_oneway("j30 -10 j30 -10 r50 -20 dj1 -40 j30 -30 j30 -10 l80 r140 rj30 r20 -20 l40 -40 r40 -20 l70 -30 r80 -20", -1, -1);
    CHECK(printed("done 891: gems 5 x 264.3438 y 208 ground true"));
    CHECK(pixels('Y') > 200);                                          /* ALL GEMS! */
    shot("oneway_done");
#undef UP3
}

/* ---- sound ---- */

static uint32_t tone_inc_of(uint32_t hz_q8) { return (uint32_t)(((uint64_t)hz_q8 << 24) / PLAT_AUDIO_RATE); }
static uint32_t note_q8(int note) { return (uint32_t)(440.0f * 256.0f * exp2f(((float)note - 69.0f) / 12.0f) + 0.5f); }   /* as tl_sound.c works it out */
static const snd_voice_t *voice(int v) { return &tsnd.voices[v - 1]; }   /* (Lua's numbering) */

/* the loudest sample of the next `frames` frames the engine mixes */
static int peak(int frames)
{
    int best = 0;
    while (frames > 0) {
        const int n = frames < 2400 ? frames : 2400;
        snd_render(&tsnd, sbuf, n);
        for (int i = 0; i < 2 * n; i++) {
            const int a = sbuf[i] < 0 ? -sbuf[i] : sbuf[i];
            best = a > best ? a : best;
        }
        frames -= n;
    }
    return best;
}

/* run_program, on the disk as it is (with files put there first) */
static void run_here(const char *text)
{
    CHECK(put_file("/sd/t.lua", text) > 0);
    type("LOAD t\nRUN\n");
    CHECK(go() == -1);
}

static int put_bytes(const char *path, const void *data, size_t n)
{
    const int fd = fs_open(path, FS_WRONLY | FS_CREAT | FS_TRUNC);
    if (fd < 0)
        return fd;
    const int w = fs_write(fd, data, n);
    fs_close(fd);
    return w;
}

/* A WAV file: the format (1 is PCM), channels, bits, rate and the sound; `claim` is the size the data chunk says it has (0: the real one); `extra` puts an
 * odd-sized chunk before fmt and another between fmt and data; `no_data` leaves the data chunk out. */
static int put_wav(const char *path, int format, int channels, int bits, int rate, const void *data, uint32_t bytes, uint32_t claim, int extra, int no_data)
{
    static uint8_t b[4096];
    size_t n = 0;
#define PUT4(s) (memcpy(b + n, s, 4), n += 4)
#define LE16(v) (b[n++] = (uint8_t)(v), b[n++] = (uint8_t)((v) >> 8))
#define LE32(v) (LE16(v), LE16((v) >> 16))
    PUT4("RIFF");
    LE32(0);
    PUT4("WAVE");
    if (extra) {
        PUT4("LIST");
        LE32(3);
        b[n++] = 'a', b[n++] = 'b', b[n++] = 'c', b[n++] = 0;   /* (and the pad byte) */
    }
    PUT4("fmt ");
    LE32(16);
    LE16(format);
    LE16(channels);
    LE32((uint32_t)rate);
    LE32((uint32_t)(rate * channels * bits / 8));
    LE16(channels * bits / 8);
    LE16(bits);
    if (extra) {
        PUT4("fact");
        LE32(4);
        LE32(12345);
    }
    if (!no_data) {
        PUT4("data");
        LE32(claim ? claim : bytes);
        memcpy(b + n, data, bytes);
        n += bytes;
    }
    const uint32_t riff = (uint32_t)n - 8;
    memcpy(b + 4, &riff, 4);   /* (the tests run on little-endian machines) */
#undef PUT4
#undef LE16
#undef LE32
    return put_bytes(path, b, n);
}

static void test_sound_notes(void)
{
    /* a tone holds until it is let go; playing() sees it at once, before the audio thread has it */
    run_program("tone(1, \"pulse\", 69)\nprint(playing(1))\nprint(playing(2))\n");
    CHECK(printed("true") && printed("false") && printed("Ready."));
    CHECK(voice(1)->kind == SND_PULSE && voice(1)->inc == tone_inc_of(440 * 256) && voice(1)->duty == 128 && voice(1)->vol == 255);
    CHECK(peak(4800) > 30000);
    type("release(1)\n");
    CHECK(go() == -1 && voice(1)->kind == SND_OFF && peak(4800) == 0);
    type("CLS\nprint(playing(1))\n");
    CHECK(go() == -1 && printed("false") && !printed("true"));

    /* notes by number and by name, and what they sound at */
    run_program("print(\"n\")\nprint(note(\"C4\"))\nprint(note(\"A4\"))\nprint(note(\"Bb3\"))\nprint(note(\"c#\"))\nprint(note(\"C-1\"))\nprint(hz(440))\nprint(hz(880))\n"
                "tone(2, \"triangle\", \"A5\")\ntone(3, \"wave\", 57)\ntone(4, \"noise\", 200)\ntone(5, \"buzz\", 60.5)\n");
    {
        static const char *const want[] = {"60.0", "69.0", "58.0", "61.0", "0.0", "69.0", "81.0"};
        CHECK(rows_after("n", want, 7));
    }
    CHECK(voice(2)->kind == SND_TRIANGLE && voice(2)->inc == tone_inc_of(880 * 256));
    CHECK(voice(3)->kind == SND_WAVE && voice(3)->inc == tone_inc_of(220 * 256) && voice(3)->wave[0] == 0 && voice(3)->wave[8] == 127 && voice(3)->wave[24] == -127);
    CHECK(voice(4)->kind == SND_NOISE && voice(4)->inc == 0xFFFFFFFFu);   /* a noise is clocked at most once a sample */
    CHECK(voice(5)->kind == SND_NOISE_SHORT && voice(5)->inc > tone_inc_of(note_q8(60)) && voice(5)->inc < tone_inc_of(note_q8(61)));

    /* the voice's settings, for the note playing and the next ones; beyond the range is the nearest end */
    run_program("volume(3, 100)\npan(3, -50)\nduty(3, 64)\ntone(3, \"pulse\", 60)\nvolume(4, 999)\npan(4, -999)\nduty(4, -5)\ntone(4, \"pulse\", 60)\n"
                "tone(7, \"pulse\", 60)\nvolume(7, 50)\npan(7, 300)\n"
                "envelope(5, 10, 20, 128, 30)\nenvelope(6, 10, 20, 128, 30)\nenvelope(6)\nmastervolume(128)\n");
    CHECK(voice(3)->vol == 100 && voice(3)->pan == -50 && voice(3)->duty == 64);
    CHECK(voice(4)->vol == 255 && voice(4)->pan == -128 && voice(4)->duty == 0);
    CHECK(voice(7)->vol == 50 && voice(7)->pan == 127);
    CHECK(voice(5)->attack_samples == 480 && voice(5)->decay_samples == 960 && voice(5)->sustain == 128 * 257 && voice(5)->release_samples == 1440);
    CHECK(voice(6)->attack_samples == 0 && voice(6)->decay_samples == 0 && voice(6)->sustain == 65536 && voice(6)->release_samples == 240);
    CHECK(tsnd.master == 129);

    /* a note with a length is let go after it; release lets go at once; silence stops one voice, or all */
    run_program("tone(1, \"pulse\", 60, 100)\ntone(2, \"pulse\", 60)\ntone(3, \"pulse\", 60)\ntone(4, \"pulse\", 60)\nrelease(2)\nsilence(3)\n");
    CHECK(voice(1)->kind == SND_OFF && voice(2)->kind == SND_OFF && voice(3)->kind == SND_OFF && voice(4)->kind == SND_PULSE);
    type("silence()\n");
    CHECK(go() == -1 && voice(4)->kind == SND_OFF);
    run_program("gfx(8)\ntone(1, \"pulse\", 60, 100)\nlocal t = millis()\nwhile playing(1) do waitframe() end\nlocal d = millis() - t\nprint(d >= 100 and d < 250)\n");
    CHECK(printed("true") && !printed("false"));
    /* a note whose envelope decays to nothing ends by itself */
    run_program("gfx(8)\nenvelope(1, 0, 10, 0, 1)\ntone(1, \"pulse\", 60)\nprint(\"p\")\nprint(playing(1))\nfor i = 1, 20 do waitframe() end\nprint(playing(1))\n");
    {
        static const char *const want[] = {"true", "false"};
        CHECK(rows_after("p", want, 2));
    }

    /* slides: to the note over the time; pitch: at once */
    run_program("gfx(8)\ntone(1, \"pulse\", 60)\nslide(1, 72, 200)\nfor i = 1, 30 do waitframe() end\ntone(2, \"pulse\", 60)\npitch(2, \"C5\")\n"
                "tone(3, \"pulse\", 60)\nslide(3, 72, 100000000)\n");
    CHECK(voice(1)->inc == tone_inc_of(note_q8(72)) && voice(2)->inc == tone_inc_of(note_q8(72)));
    CHECK(voice(3)->inc > tone_inc_of(note_q8(60)) && voice(3)->inc < tone_inc_of(note_q8(61)));   /* (a long way to go) */

    /* wavetables */
    run_program("wave(1, \"square\")\ntone(1, \"wave\", 69)\nlocal t = {}\nfor i = 1, 32 do t[i] = (i - 1) / 31 * 2 - 1 end\nwave(2, t)\ntone(2, \"wave\", 69)\n"
                "wave(3, string.rep(\"\\200\", 32))\ntone(3, \"wave\", 69)\nwave(4, \"saw\")\nwave(5, \"triangle\")\n");
    CHECK(voice(1)->wave[0] == 127 && voice(1)->wave[31] == -127 && voice(2)->wave[0] == -127 && voice(2)->wave[31] == 127 && voice(3)->wave[5] == -56);
    CHECK(peak(4800) > 30000);

    /* what is wrong is said */
    run_program("tone(1, \"sine\", 60)\n");
    CHECK(shows("tone: the kind is \"pulse\""));
    run_program("tone(17, \"pulse\", 60)\n");
    CHECK(shows("tone: the voice is 1 to 16"));
    run_program("volume(1.5, 3)\n");
    CHECK(shows("volume: the voice is a whole number"));
    run_program("tone(1, \"pulse\", \"H4\")\n");
    CHECK(shows("tone: a note is a number (60 is middle C)"));
    run_program("tone(1, \"pulse\", 0/0)\n");
    CHECK(shows("tone: a note is a number"));
    run_program("print(note(\"C4x\"))\n");
    CHECK(shows("note: a note is a number"));
    run_program("hz(0)\n");
    CHECK(shows("hz(frequency): the frequency is more than 0"));
    run_program("wave(1, {1, 2})\n");
    CHECK(shows("wave(voice, shape)"));
    run_program("wave(1, \"round\")\n");
    CHECK(shows("wave(voice, shape)"));
}

static void test_sound_samples(void)
{
    /* from a string (8 bits) and from a table (16 bits, looping); a speed */
    run_program("print(sample(1, string.rep(\"\\127\", 100), 8000))\nprint(sample(2, {0, 0.5, -0.5, 1}, 24000, 2, 4))\nplay(1, 1)\nplay(2, 2, 2)\n"
                "print(playing(2))\nsample(3, \"abc\", 8000)\nplay(3, 3)\npitch(3, 0.5)\n");
    CHECK(printed("100") && printed("4") && printed("true") && !shows("Error"));
    const snd_sample_t *s1 = voice(1)->sample, *s2 = voice(2)->sample;
    CHECK(voice(1)->kind == SND_OFF && s1->length == 100 && s1->bits == 8 && s1->rate == 8000 && ((const int8_t *)s1->data)[99] == 127 && s1->loop_end == 0);
    CHECK(voice(2)->kind == SND_PCM && s2->length == 4 && s2->bits == 16 && s2->rate == 24000 && s2->loop_start == 1 && s2->loop_end == 4);
    CHECK(((const int16_t *)s2->data)[1] == 16384 && ((const int16_t *)s2->data)[2] == -16384 && ((const int16_t *)s2->data)[3] == 32767);
    CHECK(voice(2)->inc_int == 1 && voice(2)->inc_frac == 0);   /* 24000 at speed 2 is the 48000 of the output */
    CHECK(voice(3)->sample->length == 3);
    CHECK(allocs == 3 && releases == 0);
    /* a sample made again while it plays: the voice stops first, and the old memory is given back once the audio thread has let go */
    type("sample(2, \"xyz\", 8000)\n");
    CHECK(go() == -1 && voice(2)->kind == SND_OFF && allocs == 4 && releases == 1);
    CHECK(freed_by_new());   /* NEW gives every sample back */

    /* WAV files: 16-bit stereo (made mono), 8-bit mono with a loop, other chunks skipped (one of odd size), a data chunk that is cut off */
    fresh();
    const int16_t st[6] = {1000, 3000, -2000, -4000, 32767, 32767};
    const uint8_t m8[4] = {128, 255, 0, 200};
    const int16_t cut16[2] = {5, -5};
    CHECK(put_wav("/sd/st.wav", 1, 2, 16, 22050, st, sizeof st, 0, 1, 0) > 0);
    CHECK(put_wav("/sd/m8.wav", 1, 1, 8, 11025, m8, sizeof m8, 0, 0, 0) > 0);
    CHECK(put_wav("/sd/cut.wav", 1, 1, 16, 8000, cut16, sizeof cut16, 100, 0, 0) > 0);
    run_here("print(\"w\")\nlocal n, r = loadsample(1, \"st.wav\")\nprint(n)\nprint(r)\nn, r = loadsample(2, \"m8.wav\", 2)\nprint(n)\nprint(r)\n"
             "print(loadsample(3, \"cut.wav\"))\nplay(1, 1)\nplay(2, 2)\nplay(3, 3)\n");
    {
        static const char *const want[] = {"3", "22050", "4", "11025"};
        CHECK(rows_after("w", want, 4) && !shows("Error"));
    }
    const snd_sample_t *w1 = voice(1)->sample, *w2 = voice(2)->sample, *w3 = voice(3)->sample;
    CHECK(w1->bits == 16 && w1->length == 3 && w1->rate == 22050 && ((const int16_t *)w1->data)[0] == 2000 && ((const int16_t *)w1->data)[1] == -3000 &&
          ((const int16_t *)w1->data)[2] == 32767);
    CHECK(w2->bits == 8 && w2->length == 4 && w2->loop_start == 1 && w2->loop_end == 4 && voice(2)->kind == SND_PCM);
    CHECK(((const int8_t *)w2->data)[0] == 0 && ((const int8_t *)w2->data)[1] == 127 && ((const int8_t *)w2->data)[2] == -128 && ((const int8_t *)w2->data)[3] == 72);
    CHECK(w3->length == 2 && ((const int16_t *)w3->data)[1] == -5);

    /* files that are not what loadsample takes */
    const int16_t one[1] = {0};
    CHECK(put_file("/sd/text.wav", "this is not a RIFF file at all") > 0);
    CHECK(put_wav("/sd/f24.wav", 1, 1, 24, 8000, one, 2, 0, 0, 0) > 0);
    CHECK(put_wav("/sd/float.wav", 3, 1, 16, 8000, one, 2, 0, 0, 0) > 0);
    CHECK(put_wav("/sd/nodata.wav", 1, 1, 16, 8000, one, 2, 0, 1, 1) > 0);
    CHECK(put_wav("/sd/empty.wav", 1, 1, 16, 8000, one, 0, 0, 0, 0) > 0);
    static const struct { const char *call, *says; } bad[] = {
        {"loadsample(1, \"text.wav\")", "loadsample: text.wav: not a WAV file"},
        {"loadsample(1, \"f24.wav\")", "f24.wav: not 8- or 16-bit PCM"},
        {"loadsample(1, \"float.wav\")", "float.wav: not 8- or 16-bit PCM"},
        {"loadsample(1, \"nodata.wav\")", "nodata.wav: no sound in it (no data chunk)"},
        {"loadsample(1, \"empty.wav\")", "empty.wav: no sound in it (an empty data chunk)"},
        {"loadsample(1, \"gone.wav\")", "loadsample: cannot open gone.wav"},
        {"loadsample(1, \"m8.wav\", 3, 9)", "loadsample: the loop is two whole numbers, the first and last"},
        {"sample(1, \"\", 8000)", "sample: the data is empty"},
        {"sample(1, \"x\", 50)", "sample: the rate is 100 to 200000"},
        {"sample(33, \"x\", 8000)", "sample: the sample is 1 to 32"},
        {"sample(1, \"xyz\", 8000, 2, 9)", "sample: the loop is two whole numbers"},
        {"sample(1, 5, 8000)", "sample(n, data, rate): the data is"},
        {"play(1, 9)", "play: there is no sample 9"},
        {"sample(1, \"x\", 8000) play(1, 1, 0)", "play: the speed is more than 0"},
        {"sample(1, \"x\", 8000) play(1, 1) pitch(1, -1)", "pitch: a sample's speed is more than 0"},
    };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        type("CLS\n");
        char line[200];
        snprintf(line, sizeof line, "%s\n", bad[i].call);
        type(line);
        CHECK(go() == -1);
        if (!shows(bad[i].says))
            printf("expected: %s\n", bad[i].says);
        CHECK(shows(bad[i].says));
    }
    run_program("sample(1, {1, \"a\"}, 8000)\n");
    CHECK(shows("sample: entry 2 of the table is not a number") && allocs == releases);   /* (what it had taken is given back) */
    CHECK(freed_by_new());
}

static void test_sound_lifetime(void)
{
    /* Ctrl+C stops the sound, in a program and at the prompt */
    fresh();
    CHECK(put_file("/sd/hold.lua", "tone(1, \"pulse\", 60)\nwhile true do end\n") > 0);
    type("LOAD hold\nRUN\n^C");
    CHECK(go() == -1 && shows("Break") && voice(1)->kind == SND_OFF && peak(4800) == 0);
    type("tone(2, \"pulse\", 60)\n");
    CHECK(go() == -1 && voice(2)->kind == SND_PULSE);
    type("^C");
    CHECK(go() == -1 && voice(2)->kind == SND_OFF);
    /* a program that ends, even with an error, leaves what it started */
    run_program("tone(1, \"pulse\", 60)\nerror(\"oops\")\n");
    CHECK(shows("oops") && voice(1)->kind == SND_PULSE);
    /* NEW and RUN: quiet, and every voice as it was at first */
    type("volume(2, 10)\nNEW\ntone(2, \"pulse\", 60)\n");
    CHECK(go() == -1 && voice(1)->kind == SND_OFF && voice(2)->kind == SND_PULSE && voice(2)->vol == 255);
    /* BYE (and EDIT) leave quietly */
    type("BYE\n");
    CHECK(go() == TL_EXIT_BYE && peak(64) == 0 && voice(2)->kind == SND_OFF);

    /* many commands at once: the queue fills, and the functions wait for the audio thread to make room */
    run_program("for i = 1, 300 do volume(1, i % 256) end\nprint(\"done\")\n");
    CHECK(printed("done") && voice(1)->vol == 300 % 256);

    /* an audio thread that stops answering, with the queue full: music() and music() say so, NEW keeps the song that plays (the audio thread still
     * reads it), and once the thread runs again the song plays on and the next music() stops it and gives it back (ASan: no use after free, no leak) */
    fresh();
    type("music(\"L c d e f\")\n");
    CHECK(go() == -1 && !shows("Error") && voice(16)->kind == SND_PULSE);
    audio_stalled = 1;
    type("for i = 1, 64 do volume(1, 1) end\nmusic(\"L g a\")\n");
    CHECK(go() == -1 && shows("music: the sound is not answering"));
    type("music()\n");
    CHECK(go() == -1 && shows("the music plays on"));
    type("NEW\n");
    CHECK(go() == -1);
    audio_stalled = 0;
    type("print(musicplaying())\n");
    CHECK(go() == -1 && printed("true") && voice(16)->kind == SND_PULSE && voice(1)->vol == 1);
    type("music()\nprint(musicplaying())\n");
    CHECK(go() == -1 && printed("false") && voice(16)->kind == SND_OFF && !tsnd.song);

    /* a machine without sound: the functions do nothing, and samples are still made */
    sound_on = 0;
    run_program("tone(1, \"pulse\", 60)\nprint(playing(1))\nprint(sample(1, \"abc\", 8000))\nplay(1, 1)\nslide(1, 2, 100)\nsilence()\nprint(\"quiet\")\n");
    CHECK(printed("false") && printed("3") && printed("quiet") && !shows("Error") && voice(1)->kind == SND_OFF);
    CHECK(freed_by_new());
    sound_on = 1;
}

/* examples/sound.lua: all its buttons pressed at every frame for 30 frames, then B */
static void test_sound_example(void)
{
    const char *text = read_example("sound.lua");
    fresh();
    went_down = PLAT_BTN_A | PLAT_BTN_X | PLAT_BTN_Y | PLAT_BTN_UP | PLAT_BTN_START;
    press_b_after = 30;
    CHECK(put_file("/sd/sound.lua", text) > 0);
    type("LOAD sound\nRUN\n");
    CHECK(go() == -1);
    CHECK(printed("Ready.") && !shows("Error"));
    CHECK(pixels('2') == 5 * 32 * 32);                                 /* every square lit: each of the five voices was playing */
    CHECK(voice(5)->sample && voice(5)->sample->length == 2400 && voice(5)->sample->bits == 16);
    for (int v = 1; v <= 5; v++)
        CHECK(voice(v)->kind == SND_OFF);                               /* silence() at the end */
    CHECK(voice(4)->wave[0] == -127 && voice(4)->wave[16] == 127);      /* (the triangle) */
}

/* the inc of a tone voice at a MIDI note, as tilesnd's music works it out */
static uint32_t music_inc(int note) { return (uint32_t)(((uint64_t)snd_midi_hz(note) << 24) / PLAT_AUDIO_RATE); }

static void test_sound_music(void)
{
    /* one track: on the last voice; musicplaying sees it at once, and after the song's two quarter notes (a second at 120) it has ended */
    run_program("gfx(8)\nmusic(\"c4 d4\")\nprint(\"m\")\nprint(musicplaying())\nfor i = 1, 1000 do waitframe() end\nprint(musicplaying())\n");
    {
        static const char *const want[] = {"true", "false"};
        CHECK(rows_after("m", want, 2) && !shows("Error"));
    }
    /* tracks on the last voices, or from the voice given; a song that loops goes on playing at the prompt */
    run_program("music(\"L c1\", \"L e1\", \"L g1\", \"L c1\")\n");
    CHECK(voice(13)->kind == SND_PULSE && voice(14)->inc == music_inc(64) && voice(15)->inc == music_inc(67) && voice(16)->inc == music_inc(60));
    CHECK(voice(12)->kind == SND_OFF);
    type("print(musicplaying())\n");
    CHECK(go() == -1 && printed("true"));
    run_program("music(3, \"L c1\", \"L e1\")\n");
    CHECK(voice(3)->inc == music_inc(60) && voice(4)->inc == music_inc(64) && voice(16)->kind == SND_OFF);

    /* instruments: a tone's settings, a wavetable, a sample with its root note (it plays as recorded there) */
    run_program("instrument(1, \"triangle\", {volume = 100, attack = 10, decay = 20, sustain = 50, release = 30, pan = -20})\n"
                "instrument(2, \"wave\", {wave = \"square\"})\n"
                "instrument(3, \"pulse\", {duty = 32})\n"
                "sample(4, string.rep(\"\\100\", 1000), 24000, 1)\n"
                "instrument(4, \"sample\", {sample = 4, root = \"C5\"})\n"
                "music(1, \"L @1 c1\", \"L @2 c1\", \"L @3 c1\", \"L @4 o5 c1\", \"L @4 o6 c1\", \"L @0 c1\")\n");
    CHECK(!shows("Error"));
    CHECK(voice(1)->kind == SND_TRIANGLE && voice(1)->vol == 100 && voice(1)->pan == -20 && voice(1)->attack_samples == 480 && voice(1)->decay_samples == 960 &&
          voice(1)->sustain == 50 * 257 && voice(1)->release_samples == 1440);
    CHECK(voice(2)->kind == SND_WAVE && voice(2)->wave[0] == 127 && voice(2)->wave[31] == -127);
    CHECK(voice(3)->kind == SND_PULSE && voice(3)->duty == 32);
    CHECK(voice(4)->kind == SND_PCM && voice(4)->inc_int == 0 && voice(4)->inc_frac == 32768);   /* C5, the root: 24000 as recorded */
    CHECK(voice(5)->kind == SND_PCM && voice(5)->inc_int == 1 && voice(5)->inc_frac == 0);       /* an octave up */
    CHECK(voice(6)->kind == SND_PULSE && voice(6)->duty == 128 && voice(6)->vol == 255);         /* @0, as it is at first */
    /* making a sample again that the music plays stops the music (and gives the song back) */
    const int before = releases;
    type("sample(4, \"abc\", 8000)\nprint(musicplaying())\n");
    CHECK(go() == -1 && printed("false") && voice(4)->kind == SND_OFF && voice(1)->kind == SND_OFF && releases == before + 2);

    /* stopping: music(), silence(), Ctrl+C, NEW; a new song in place of one; the music's volume */
    run_program("music(\"L c1\")\n");
    CHECK(voice(16)->kind == SND_PULSE && allocs == releases + 1);
    type("music()\n");
    CHECK(go() == -1 && voice(16)->kind == SND_OFF && allocs == releases);   /* the song is given back */
    type("music(\"L c1\")\nmusic(\"L e1\", \"L g1\")\n");
    CHECK(go() == -1 && voice(15)->inc == music_inc(64) && voice(16)->inc == music_inc(67) && allocs == releases + 1);
    type("silence()\nprint(musicplaying())\n");
    CHECK(go() == -1 && printed("false") && voice(15)->kind == SND_OFF && voice(16)->kind == SND_OFF);
    type("CLS\nmusic(\"L c1\")\nprint(musicplaying())\n");
    CHECK(go() == -1 && printed("true"));
    type("^C");
    CHECK(go() == -1 && voice(16)->kind == SND_OFF);
    type("musicvolume(128)\nmusic(\"L v15 c1\")\n");
    CHECK(go() == -1 && voice(16)->vol == 128);
    CHECK(freed_by_new() && voice(16)->kind == SND_OFF);

    /* what is wrong is said */
    static const struct { const char *call, *says; } bad[] = {
        {"music(\"c x\")", "music: track 1, at 3: 'x' is not an MML command"},
        {"music(\"c\", \"c5\")", "music: track 2, at 1: a length is a number that divides 384"},
        {"music(16, \"c\", \"e\")", "music: 2 tracks from voice 16 do not fit"},
        {"music(17, \"c\")", "music: the voice is 1 to 16"},
        {"music(1)", "music([first voice,] track, ...): 1 to 16 tracks"},
        {"music(\"c\", 5, nil)", "bad argument #3 to 'music'"},
        {"instrument(32, \"pulse\")", "instrument: the instrument is 0 to 31"},
        {"instrument(1, \"sine\")", "instrument: the kind is"},
        {"instrument(1, \"pulse\", {dutty = 3})", "instrument: there is no setting \"dutty\""},
        {"instrument(1, \"pulse\", {1, 2})", "instrument: the settings have names"},
        {"instrument(1, \"sample\")", "instrument: a \"sample\" instrument says which one"},
        {"instrument(1, \"pulse\", {wave = 5})", "instrument: wave is"},
        {"instrument(1, \"sample\", {sample = 40})", "instrument: the sample is 1 to 32"},
        {"instrument(1, \"pulse\", {root = \"X\"})", "instrument: a note is a number"},
    };
    run_program("print(1)\n");
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        char line[200];
        snprintf(line, sizeof line, "CLS\n%s\n", bad[i].call);
        if (strchr(bad[i].call, '{')) {   /* (type() takes braces as key names: those go through a program) */
            snprintf(line, sizeof line, "%s\n", bad[i].call);
            run_program(line);
        } else {
            type(line);
            CHECK(go() == -1);
        }
        if (!shows(bad[i].says))
            printf("expected: %s\n", bad[i].says);
        CHECK(shows(bad[i].says));
    }

    /* without sound: music is still made (and its mistakes found), and given back by NEW */
    sound_on = 0;
    run_program("music(\"L c1\")\nprint(musicplaying())\nmusicvolume(3)\n");
    CHECK(printed("false") && !shows("Error") && allocs == releases + 1);
    run_program("music(\"c y\")\n");
    CHECK(shows("'y' is not an MML command"));
    CHECK(freed_by_new());
    sound_on = 1;
}

/* examples/music.lua: it starts the music and ends; the music plays on at the prompt */
static void test_sound_example_music(void)
{
    run_program(read_example("music.lua"));
    CHECK(printed("Ready.") && !shows("Error"));
    type("print(musicplaying())\n");
    CHECK(go() == -1 && printed("true"));
    CHECK(voice(14)->kind == SND_PULSE && voice(15)->kind == SND_TRIANGLE);   /* (the harmony and the bass have no rests; the lead has, and the drums end by themselves) */
    type("music()\n");
    CHECK(go() == -1 && freed_by_new());
}

/* examples/midi.lua: a MIDI file (a C major chord on the piano for two bars, a kick and a closed hi-hat) played, and made into a program
 * that plays it */
static void test_sound_midi(void)
{
    static const unsigned char mid[] = {
        'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0, 96,   /* format 0, one track, 96 ticks a quarter */
        'M', 'T', 'r', 'k', 0, 0, 0, 49,
        0x00, 0xFF, 0x51, 0x03, 0x09, 0x27, 0xC0,              /* 600000 us a quarter note: 100 a minute */
        0x00, 0xC0, 0,                                         /* channel 1: the piano */
        0x00, 0x90, 60, 100, 0x00, 64, 100, 0x00, 67, 100,     /* C E G, the second and third by running status */
        0x00, 0x99, 36, 127, 0x00, 42, 80,                     /* channel 10: kick and closed hi-hat */
        0x0A, 0x89, 36, 0, 0x00, 42, 0,
        0x85, 0x76, 0x80, 60, 0, 0x00, 64, 0, 0x00, 67, 0,     /* eight quarter notes after it began (758 ticks after the drums) the chord ends */
        0x00, 0xFF, 0x2F, 0x00,
    };
    static char module[65536];
    snprintf(module, sizeof module, "%s", read_example("midi.lua"));
    seed_file("/sd/midi.lua", module);
    seed_data("/sd/t.mid", mid, sizeof mid);
    run_program("midi = require(\"midi\")\n"
                "print(midi.play(\"t.mid\"))\n"
                "print(musicplaying())\n"
                "print(select(2, pcall(midi.load, \"nothere.mid\")))\n"
                "print(select(2, pcall(midi.load, \"midi.lua\")))\n"
                "print(select(2, pcall(midi.load, \"t.mid\", {grid = 5})))\n"
                "print(midi.load(\"t.mid\", {voices = 2}).summary)\n");
    CHECK(printed("t.mid: 5 tracks, 5 notes, 0:04") && printed("true") && !shows("Error"));
    /* each track's note on its voice, at the track's volume times the instrument's (the notes may have ended: the loads after play() take
     * a while on the test's clock, but a voice keeps what it played last) */
    CHECK(voice(12)->inc == music_inc(67) && voice(13)->inc == music_inc(64) && voice(14)->inc == music_inc(60) && voice(12)->vol == 12 * 17 * 51 / 255);
    CHECK(voice(15)->vol == 51 && voice(16)->vol == 9 * 17 * 51 / 255);
    CHECK(printed("midi: nothere.mid") && printed("midi: midi.lua is not a MIDI file") && printed("midi: the grid is a division of a whole note"));
    CHECK(printed("t.mid: 2 tracks, 2 notes, 0:04, 3 notes left out (more at once than 2 tracks)"));   /* the top of the chord and the kick */

    /* the program it writes: the instruments, and a track for each line, each as long as the others when it loops */
    run_program("midi = require(\"midi\")\n"
                "print(midi.convert(\"t.mid\", \"song.lua\", {loop = true}))\n"
                "dofile(\"song.lua\")\n"
                "print(musicplaying())\n");
    CHECK(printed("t.mid: 5 tracks, 5 notes, 0:04") && printed("true") && !shows("Error"));
    static char text[4096];
    const int fd = fs_open("/sd/song.lua", FS_RDONLY);
    CHECK(fd >= 0);
    const int n = fs_read(fd, text, sizeof text - 1);
    fs_close(fd);
    text[n > 0 ? n : 0] = 0;
    CHECK(strstr(text, "instrument(1, \"pulse\", {duty = 100, decay = 900, sustain = 70, release = 200, volume = 51})   -- Acoustic Grand Piano\n"));
    CHECK(strstr(text, "instrument(2, \"noise\", {decay = 80, sustain = 0, volume = 51})   -- drums: kick\n"));
    CHECK(strstr(text, "instrument(3, \"buzz\", {decay = 30, sustain = 0, volume = 51})   -- drums: hat\n"));
    CHECK(strstr(text, "[=[L l4 t100 @1 v12 o4 g1 | ^1 |]=],") && strstr(text, "[=[L l4 @1 v12 o4 c1 | ^1 |]=],"));   /* (tied at the bar line) */
    CHECK(strstr(text, "[=[L l4 @2 v15 n60,1 | ^1 |]=],") && strstr(text, "[=[L l4 @3 v9 n127,1 | ^1 |]=])"));   /* (a drum lasts to the next) */
    type("music()\n");
    CHECK(go() == -1 && freed_by_new());
    seed_count = 0;
}

static void test_sound(void)
{
    test_sound_notes();
    test_sound_samples();
    test_sound_lifetime();
    test_sound_example();
    test_sound_music();
    test_sound_example_music();
    test_sound_midi();
}

/* reading the graphics back: tilepix, tilerow, tiledef (and the sprite ones) without the last argument, palette(c) */
static void test_game_readback(void)
{
    run_program(
        "local function p(...)\n"                                                  /* (print would put tabs between) */
        "  local t = {}\n"
        "  for i = 1, select(\"#\", ...) do t[i] = tostring((select(i, ...))) end\n"
        "  print(table.concat(t, \" \"))\n"
        "end\n"
        "gfx(8)\n"
        "local s = \"12\" .. string.rep(\".\", 61) .. \"F\"\n"
        "tiledef(3, s)\n"
        "p(\"p \" .. table.concat({tilepix(3, 0, 0), tilepix(3, 1, 0), tilepix(3, 2, 0), tilepix(3, 7, 7)}, \" \"))\n"
        "p(tiledef(3) == s, tilerow(3, 0), tilerow(3, 7), tilerow(3, 3))\n"
        "tilepix(3, 4, 4, 200)\n"
        "p(\"set \" .. tilepix(3, 4, 4), tilerow(3, 4):byte(5), #tiledef(3))\n"
        "p(\"spr \" .. sprpix(3, 0, 0), sprdef(3) == string.rep(\".\", 64))\n"   /* the sprite sheet is separate */
        "sprdef(5, tiledef(3))\n"
        "sprrow(5, 1, \"ABCDEFGH\")\n"
        "p(\"copy \" .. tostring(sprdef(5):sub(1, 8) == \"12......\"), sprrow(5, 1), sprpix(5, 2, 1), tilerow(3, 1))\n"
        "palette(\"@\", -1, -1, -1)\n"                                              /* another see-through character: the strings use it */
        "p(\"bg \" .. tilerow(3, 0))\n"
        "tilepix(3, 0, 2, 64)\n"                                                    /* the entry of @ itself comes back as @ */
        "p(\"at \" .. tilerow(3, 2), tilepix(3, 0, 2))\n"
        "p(\"rgb \" .. table.concat({palette(\"A\")}, \" \"), table.concat({palette(\"0\")}, \" \"), table.concat({palette(0)}, \" \"))\n"
        "palette(\"Z\", 1, 2, 300 - 297)\n"
        "palette(200, 255, 128, 7)\n"
        "p(\"rgb2 \" .. table.concat({palette(\"Z\")}, \" \"), table.concat({palette(90)}, \" \"), table.concat({palette(200)}, \" \"))\n"
        "gfx(16)\n"
        "tiledef(1, string.rep(\"A\", 255) .. \"B\")\n"
        "p(\"big \" .. #tiledef(1), tilerow(1, 15), tilepix(1, 15, 15), tilepix(1, 14, 15), #tilerow(2, 0), tiledef(2) == string.rep(\".\", 256))\n"
        "p(\"fresh \" .. table.concat({palette(\"Z\")}, \" \"))\n");             /* gfx starts the palette afresh */
    CHECK(printed("p 49 50 0 70"));
    CHECK(printed("true 12...... .......F ........"));
    CHECK(printed("set 200 200 64"));
    CHECK(printed("spr 0 true"));
    CHECK(printed("copy true ABCDEFGH 67 ........"));
    CHECK(printed("bg 12@@@@@@"));
    CHECK(printed("at @@@@@@@@ 64"));
    CHECK(printed("rgb 85 255 85 0 0 0 0 0 0"));
    CHECK(printed("rgb2 1 2 3 1 2 3 255 128 7"));
    CHECK(printed("big 256 AAAAAAAAAAAAAAAB 66 65 16 true"));
    CHECK(printed("fresh 0 0 0") && !shows("Error"));

    /* the getters' mistakes */
    run_program("gfx(8)\nprint(tilepix(256, 0, 0))\n");
    CHECK(shows("tilepix(n, x, y): n 0 to 255, x and y 0 to 7"));
    run_program("gfx(16)\nprint(sprpix(1, 16, 0))\n");
    CHECK(shows("sprpix(n, x, y): n 0 to 255, x and y 0 to 15"));
    run_program("gfx(8)\nprint(tilepix(1, 0, 0, nil))\n");                       /* nil is not a colour: only leaving it out reads */
    CHECK(shows("bad argument #4 to 'tilepix'"));
    run_program("gfx(8)\nprint(tilerow(1, 8))\n");
    CHECK(shows("tilerow(n, y): n is 0 to 255, y 0 to 7"));
    run_program("gfx(8)\nprint(sprdef(-1))\n");
    CHECK(shows("sprdef(n): n is 0 to 255"));
    run_program("gfx(8)\ntiledef(300, \"1\")\n");
    CHECK(shows("tiledef(n, graphics): n is 0 to 255"));
    run_program("gfx(8)\nprint(palette(256))\n");
    CHECK(shows("t.lua:2: palette(colour): the colour is one character, or a number"));   /* (the line wraps) */
    run_program("gfx(8)\nprint(palette(\"AB\"))\n");
    CHECK(shows("the colour is one character"));
}

/* reading back a tile's flags (settileflags(n)) and an animation table (animdef(n)) */
static void test_game_readback_tables(void)
{
    run_program(
        "local function p(...)\n"
        "  local t = {}\n"
        "  for i = 1, select(\"#\", ...) do t[i] = tostring((select(i, ...))) end\n"
        "  print(table.concat(t, \" \"))\n"
        "end\n"
        "gfx(8)\n"
        "settileflags(5, 1 + 4)\n"
        "settileflags(255, 200)\n"
        "p(\"flags\", settileflags(5), settileflags(6), settileflags(255), settileflags(0))\n"
        "animdef(3, \"pingpong\", 6, \"1 2:9 3\")\n"
        "local mode, ticks, fr = animdef(3)\n"
        "p(\"anim\", mode, ticks, #fr, fr[1][1], fr[1][2], fr[2][1], fr[2][2], fr[3][1], fr[3][2], #fr[1])\n"
        "fr[1][1] = 50\n"                                                     /* a copy: changing it changes nothing */
        "p(\"kept\", select(3, animdef(3))[1][1])\n"
        "p(\"count\", animdef(4, animdef(3)))\n"                               /* copies table 3 */
        "local m4, t4, f4 = animdef(4)\n"
        "p(\"copy\", m4, t4, #f4, f4[1][1], f4[2][1], f4[2][2], f4[3][2])\n"
        "local m7, t7, f7 = animdef(7)\n"
        "p(\"empty\", m7, t7, #f7, animdef(8, animdef(7)))\n"                  /* one never made: loop, 1, no frames; it copies too */
        "animdef(9, 1, 3, {{9, 7}, 4})\n"
        "local m9, t9, f9 = animdef(9)\n"
        "p(\"once\", m9, t9, f9[1][2], f9[2][1], f9[2][2])\n"                  /* (ticks: the first frame's) */
        "animdef(32, \"loop\", 2, string.rep(\"255 \", 32))\n"                  /* the last table, with the most frames */
        "local _, _, f10 = animdef(32)\n"
        "p(\"full\", #f10, f10[32][1], f10[32][2])\n"
        "animdef(11, select(1, \"PingPong\"), 255, \"0:1\")\n"
        "p(\"edge\", animdef(11))\n");
    CHECK(printed("flags 5 0 200 0"));
    CHECK(printed("anim pingpong 6 3 1 6 2 9 3 6 2"));
    CHECK(printed("kept 1"));
    CHECK(printed("count 3"));
    CHECK(printed("copy pingpong 6 3 1 2 9 6"));
    CHECK(printed("empty loop 1 0 0"));
    CHECK(printed("once once 7 7 4 3"));
    CHECK(printed("full 32 255 2"));
    CHECK(row_of("edge pingpong 1 table: ") >= 0 && !shows("Error"));

    /* an actor plays a copied table as it plays the first: frame for frame */
    run_program(
        "gfx(8)\n"
        "animdef(1, \"loop\", 2, \"4 5:3 6\")\n"
        "animdef(2, animdef(1))\n"
        "local a, b = actor(1, 0, 0), actor(1, 20, 0)\n"
        "actoranim(a, 1)\n"
        "actoranim(b, 2)\n"
        "local same = true\n"
        "for i = 1, 30 do\n"
        "  waitframe()\n"
        "  if animframe(a) ~= animframe(b) or actortile(a) ~= actortile(b) then same = false end\n"
        "end\n"
        "print(same and \"played the same\" or \"played differently\")\n");
    CHECK(printed("played the same"));

    /* the mistakes */
    run_program("gfx(8)\nprint(settileflags(256))\n");
    CHECK(shows("settileflags(n): n is 0 to 255"));
    run_program("gfx(8)\nprint(settileflags(1, nil))\n");
    CHECK(shows("bad argument #2 to 'settileflags'"));
    run_program("gfx(8)\nprint(animdef(0))\n");
    CHECK(shows("animdef(n): n is 1 to 32"));
    run_program("gfx(8)\nprint(animdef(33))\n");
    CHECK(shows("animdef(n): n is 1 to 32"));
}

/* (print would put tabs between) */
#define P_HELPER                                                                  \
    "local function p(...)\n"                                                     \
    "  local t = {}\n"                                                            \
    "  for i = 1, select(\"#\", ...) do t[i] = tostring((select(i, ...))) end\n"  \
    "  print(table.concat(t, \" \"))\n"                                           \
    "end\n"

/* The cell at tile x, y of the last picture shows character c of the 8 x 8 font in `colour` on 0, doubled for tiles of 16 pixels. */
static int cell_shows(int x, int y, int size, uint32_t c, int colour)
{
    const uint8_t *g = tg_font_glyph(&tg_font_unscii8, c);
    const int scale = size / 8;
    for (int r = 0; r < size; r++)
        for (int k = 0; k < size; k++) {
            const int want = (g[r / scale] >> (7 - k / scale)) & 1 ? colour : 0;
            if (image[y * size + r][x * size + k] != want)
                return 0;
        }
    return 1;
}

/* The standard colours, font() into free tiles, text() through the character table, chartile() */
static void test_game_text(void)
{
    run_program(P_HELPER
        "gfx(8)\n"
        "p(\"std\", palette(248)) p(\"std\", palette(252)) p(\"std\", palette(253)) p(\"std\", palette(255))\n"
        "newmap(40, 30)\n"
        "p(\"added\", font(\"SCORE 0123456789\"))\n"
        "p(\"tiles\", chartile(\"S\"), chartile(\"E\"), chartile(\" \"), chartile(\"0\"), chartile(\"9\"))\n"
        "p(\"again\", font(\"SCORE 42\"))\n"
        "p(\"next\", text(2, 3, \"SCORE 100\"))\n"
        "text(0, 5, \"SAX\")\n"                                          /* A and X have no tiles: passed over */
        "p(\"cells\", gettile(0, 5), gettile(1, 5), gettile(2, 5))\n"
        "p(\"lines\", text(5, 10, \"12\\n34\"), gettile(5, 10), gettile(6, 10), gettile(5, 11), gettile(6, 11))\n"
        "p(\"box\", font(\"\\u{2500}\"), chartile(\"\\u{2500}\"), chartile(0x2500), text(30, 0, \"\\u{2500}\\u{2500}\"))\n"
        "p(\"red\", font(\"A\", 254), chartile(\"A\"))\n"
        "text(0, 20, \"A\")\n"
        "tiledef(237, \"1\")\n"                                          /* not transparent: not free */
        "settileflags(235, 1)\n"                                         /* transparent, but with flags: not free either */
        "p(\"skip\", font(\"B\"), chartile(\"B\"), font(\"J\"), chartile(\"J\"))\n"
        "p(\"range\", font(\"D\", 252, 10, 12), chartile(\"D\"), font(\"EF\", 252, 10, 10), chartile(\"F\"))\n"
        "waitframe()\n");
    CHECK(printed("std 0 0 0") && printed("std 255 255 255") && printed("std 255 220 0") && printed("std 40 80 220"));
    CHECK(printed("added 16") && printed("tiles 240 244 245 246 255") && printed("again 0") && printed("next 11"));
    CHECK(printed("cells 240 0 0") && printed("lines 7 247 248 249 250") && printed("box 1 239 239 32"));
    CHECK(printed("red 1 238") && printed("skip 1 236 1 234") && printed("range 1 12 1 10") && !shows("Error"));
    const char *score = "SCORE 100";
    for (int i = 0; score[i]; i++)
        CHECK(cell_shows(2 + i, 3, 8, (uint8_t)score[i], 252));
    CHECK(cell_shows(30, 0, 8, 0x2500, 252) && cell_shows(31, 0, 8, 0x2500, 252) && cell_shows(0, 20, 8, 'A', 254));

    /* not enough free tiles: an error that says how many there are, and nothing changes */
    run_program(P_HELPER
        "gfx(8)\n"
        "font(\"F\", 252, 10, 10)\n"
        "local before = tiledef(11)\n"
        "p(\"ok\", pcall(font, \"GH\", 252, 10, 11))\n"
        "p(\"same\", tiledef(11) == before, chartile(\"G\"), chartile(\"H\"))\n"
        "font(\"GH\", 252, 10, 11)\n");
    CHECK(printed("same true nil nil") && shows("font: 2 new characters, and 1 free tiles among 10 to 11"));
    run_program("gfx(8)\nfont(\"x\", 256)\n");
    CHECK(shows("font(chars, colour): the colour is 0 to 255"));
    run_program("gfx(8)\nfont(\"x\", 1, 5, 4)\n");
    CHECK(shows("font(chars, colour, first, last): first and last are tiles, 0 to"));   /* (the line wraps) */
    run_program("gfx(8)\nfont(\"x\", 1, 0, 256)\n");
    CHECK(shows("first and last are tiles, 0 to"));

    /* tiles of 16 pixels: the font doubled */
    run_program(P_HELPER
        "gfx(16)\n"
        "newmap(20, 15)\n"
        "p(\"big\", font(\"Wq\"), chartile(\"W\"), text(1, 2, \"qW\"))\n"
        "waitframe()\n");
    CHECK(printed("big 2 254 3") && cell_shows(1, 2, 16, 'q', 252) && cell_shows(2, 2, 16, 'W', 252));

    /* chartile: set, read, take out, by string or number; and the mistakes */
    run_program(P_HELPER
        "gfx(8)\n"
        "newmap(10, 10)\n"
        "chartile(\"a\", 40)\n"
        "text(0, 0, \"aa\")\n"
        "p(\"set\", chartile(\"a\"), chartile(97), gettile(1, 0))\n"
        "chartile(97, 5, 6)\n"
        "text(0, 1, \"a\")\n"
        "p(\"tall\", chartile(\"a\"))\n"
        "p(\"cells\", gettile(0, 1), gettile(0, 2))\n"
        "chartile(\"a\", nil)\n"
        "p(\"gone\", chartile(\"a\"), chartile(\"\\u{20AC}\"))\n"
        "chartile(\"\\u{20AC}\", 7)\n"
        "chartile(\"\\u{20AC}\", false)\n"
        "p(\"gone2\", chartile(0x20AC))\n");
    CHECK(printed("set 40 40 40") && printed("tall 5 6") && printed("cells 5 6") && printed("gone nil nil") && printed("gone2 nil"));
    run_program("gfx(8)\nchartile(\"ab\", 1)\n");
    CHECK(shows("chartile: the character is a string of one character"));
    run_program("gfx(8)\nchartile(\"\", 1)\n");
    CHECK(shows("chartile: the character is a string of one character"));
    run_program("gfx(8)\nchartile(\"\\xFF\", 1)\n");
    CHECK(shows("chartile: the character is a string of one character"));
    run_program("gfx(8)\nchartile(0x110000, 1)\n");
    CHECK(shows("a character's number is 0 to 0x10FFFF"));
    run_program("gfx(8)\nchartile(\"a\", 256)\n");
    CHECK(shows("chartile(c, n, lower): the tiles are 0 to 255"));
    run_program("gfx(8)\nchartile(\"a\", 1, 256)\n");
    CHECK(shows("chartile(c, n, lower): the tiles are 0 to 255"));
    /* a full table */
    run_program(P_HELPER
        "gfx(8)\n"
        "for i = 1, 512 do chartile(0x10000 + i, i % 256) end\n"
        "p(\"full\", pcall(chartile, 0x10000 + 513, 1))\n"
        "chartile(0x10001, 9)\n"                                         /* (replacing one is not adding) */
        "p(\"repl\", chartile(0x10001))\n"
        "font(\"Z\")\n");
    CHECK(shows("chartile: the character table is full (512 characters)") && printed("repl 9"));
    CHECK(shows("font: the character table is full (512 characters)"));
}

/* Working tiles: gfx(size, extra) gives tiles 256 and up, which the map functions take and the files never hold */
static void test_game_working_tiles(void)
{
    run_program(P_HELPER
        "gfx(8, 100)\n"
        "newmap(8, 8)\n"
        "tiledef(355, string.rep(\"4\", 64))\n"
        "tile(0, 0, 355)\n"
        "tilefill(1, 0, 2, 1, 300)\n"
        "tilepix(300, 1, 1, 9)\n"
        "settileflags(300, 1)\n"
        "p(\"work\", gettile(0, 0), gettile(2, 0), tilepix(300, 1, 1), tilepix(355, 0, 0), settileflags(300), #tilerow(355, 0))\n"
        "p(\"font\", font(\"Q\", 252, 256, 355), chartile(\"Q\"))\n"
        "tilestr(0, 1, 8, \"\\0\\1\", 299)\n"
        "p(\"str\", gettile(0, 1), gettile(1, 1))\n"
        "p(\"map\", pcall(savemap, \"m.map\"))\n"
        "tile(0, 0, 1) tilefill(1, 0, 2, 1, 2) tilestr(0, 1, 8, \"\\3\\3\")\n"
        "tile(7, 7, 256)\n"                                              /* the first working tile, at the far corner */
        "p(\"edge\", (pcall(savemap, \"m.map\")))\n"
        "tile(7, 7, 255)\n"                                              /* (255 is a file's) */
        "savemap(\"m.map\")\n"
        "font(\"R\")\n"
        "savegfx(\"w.tgf\")\n"
        "gfx(8)\n"
        "loadgfx(\"w.tgf\")\n"
        "p(\"back\", chartile(\"Q\"), chartile(\"R\"))\n"                  /* (Q was in a working tile: not in the file) */
        "waitframe()\n");
    CHECK(printed("work 355 300 9 52 1 8") && printed("font 1 354") && printed("str 299 300") && printed("back nil 255") && printed("edge false"));
    CHECK(shows("savemap: layer 1 has working tile 355 at 0, 0") && !shows("Error"));   /* (the line wraps) */
    run_program("gfx(8, 100)\nnewmap(4, 4)\ntile(0, 0, 356)\n");
    CHECK(shows("tile(x, y, n): n is 0 to 355"));
    run_program("gfx(8, 100)\nsprdef(256, \"1\")\n");
    CHECK(shows("sprdef(n, graphics): n is 0 to 255"));
    run_program("gfx(8, 769)\n");
    CHECK(shows("gfx(size, extra): the working tiles are 0 to 768"));
    run_program("gfx(8, -1)\n");
    CHECK(shows("gfx(size, extra): the working tiles are 0 to 768"));
    run_program(P_HELPER "gfx(16, 768)\ntiledef(1023, string.rep(\"7\", 256))\np(\"last\", tilepix(1023, 15, 15))\n");
    CHECK(printed("last 55"));
    run_program("gfx(8)\ntiledef(256, \"1\")\n");
    CHECK(shows("tiledef(n, graphics): n is 0 to 255"));
}

static long file_bytes(const char *path, uint8_t *out, size_t cap);

/* The character table in files: savegfx writes it, loadgfx adds it to what the game has, and a full table is an error that changes nothing */
static void test_game_char_files(void)
{
    static uint8_t a[64 * 1024], b[64 * 1024];
    run_program(P_HELPER
        "gfx(8)\n"
        "font(\"HELLO\")\n"
        "chartile(\"x\", 3, 4)\n"
        "savegfx(\"c.tgf\")\n"
        "gfx(8)\n"
        "chartile(\"z\", 9)\n"
        "chartile(\"x\", 1)\n"
        "loadgfx(\"c.tgf\")\n"
        "p(\"load\", chartile(\"H\"), chartile(\"O\"), chartile(\"z\"))\n"
        "p(\"x\", chartile(\"x\"))\n"
        "chartile(\"z\", nil)\n"
        "savegfx(\"d.tgf\")\n");
    CHECK(printed("load 252 255 9") && printed("x 3 4") && !shows("Error"));
    const long na = file_bytes("/sd/c.tgf", a, sizeof a), nb = file_bytes("/sd/d.tgf", b, sizeof b);
    CHECK(na > 0 && na == nb && memcmp(a, b, (size_t)na) == 0);   /* saved, loaded and saved again: the same bytes */
    run_program(P_HELPER
        "gfx(8)\n"
        "font(\"AB\")\n"
        "palette(\"1\", 1, 2, 3)\n"
        "savegfx(\"c.tgf\")\n"
        "gfx(8)\n"
        "for i = 1, 511 do chartile(0x10000 + i, 1) end\n"
        "p(\"fail\", pcall(loadgfx, \"c.tgf\"))\n"
        "p(\"kept\", palette(\"1\"))\n"
        "chartile(0x10001, nil)\n"
        "loadgfx(\"c.tgf\")\n"
        "p(\"fits\", chartile(\"A\"), palette(\"1\"))\n");
    CHECK(shows("c.tgf has 2 characters the character table") && shows("room for 1") && printed("kept 0 0 170") && printed("fits 254 1 2 3"));   /* (1 is the PC's blue at first) */
}

static void test_game(void)
{
    test_game_draw();
    test_game_readback();
    test_game_readback_tables();
    test_game_text();
    test_game_working_tiles();
    test_game_char_files();
    test_game_tilestr();
    test_game_textmode();
    test_game_actors();
    test_game_anim();
    test_game_world();
    test_game_input_and_errors();
    test_game_example();
    test_game_callbacks();
    test_game_example_anim();
    test_game_example2();
    test_game_follow();
    test_game_layers();
    test_game_example_layers();
    test_game_example_platform();
    test_game_example_oneway();
    test_file_functions();
    test_tile_flags_program();
}

/* A zip archive of stored files (as zip -0 makes them), in out: its length. */
static size_t zip_of(uint8_t *out, int n, const char *const *names, const char *const *texts, const size_t *lens)
{
    size_t at = 0, local[16], cd;
#define Z16(v) (out[at++] = (uint8_t)(v), out[at++] = (uint8_t)((v) >> 8))
#define Z32(v) (Z16((v) & 0xFFFF), Z16((uint32_t)(v) >> 16))
    for (int i = 0; i < n; i++) {
        const size_t nl = strlen(names[i]), dl = lens ? lens[i] : strlen(texts[i]);
        local[i] = at;
        Z32(0x04034b50u); Z16(10); Z16(0); Z16(0); Z16(0); Z16(0x21); Z32(0); Z32(dl); Z32(dl); Z16(nl); Z16(0);
        memcpy(out + at, names[i], nl);
        at += nl;
        memcpy(out + at, texts[i], dl);
        at += dl;
    }
    cd = at;
    for (int i = 0; i < n; i++) {
        const size_t nl = strlen(names[i]), dl = lens ? lens[i] : strlen(texts[i]);
        Z32(0x02014b50u); Z16(0x031e); Z16(10); Z16(0); Z16(0); Z16(0); Z16(0x21); Z32(0); Z32(dl); Z32(dl); Z16(nl); Z16(0); Z16(0);
        Z16(0); Z16(0); Z32(0); Z32(local[i]);
        memcpy(out + at, names[i], nl);
        at += nl;
    }
    const size_t cd_size = at - cd;
    Z32(0x06054b50u); Z16(0); Z16(0); Z16(n); Z16(n); Z32(cd_size); Z32(cd); Z16(0);
#undef Z16
#undef Z32
    return at;
}

static int put_zip(const char *path, int n, const char *const *names, const char *const *texts)
{
    static uint8_t buf[4096];
    return put_data(path, buf, zip_of(buf, n, names, texts, NULL));
}

/* Zip archives: RUN game.zip as a cartridge (its main.lua run inside it, with require and relative paths finding its files), MOUNT and UNMOUNT,
 * mount() and unmount(), and what cannot be done in an archive */
static void test_archives(void)
{
    static const char *const game_names[] = {"main.lua", "lib.lua", "data.txt", "sub/more.txt"};
    static const char *const game_texts[] = {
        "local lib = require(\"lib\")\nprint(\"main: \" .. lib.hello())\nlocal f = io.open(\"data.txt\")\nprint(\"data: \" .. f:read(\"a\"))\nf:close()\n"
        "print(\"more: \" .. io.open(\"sub/more.txt\"):read(\"a\"))\n",
        "return {hello = function() return \"hi\" end}\n", "from the archive", "and more"};
    static const char *const other_names[] = {"main.lua"};
    static const char *const other_texts[] = {"print(\"the other game\")\n"};
    static const char *const nomain_names[] = {"readme.txt"};
    static const char *const nomain_texts[] = {"no program here"};
    fresh();
    const int allocs_before = allocs, releases_before = releases;
    CHECK(put_zip("/sd/game.zip", 4, game_names, game_texts) > 0 && put_zip("/sd/other.zip", 1, other_names, other_texts) > 0 &&
          put_zip("/sd/nomain.zip", 1, nomain_names, nomain_texts) > 0 && put_file("/sd/notzip.zip", "only text, not an archive at all") > 0 &&
          put_file("/sd/hello.lua", "print(\"hello from the card\")\n") > 0);

    /* the cartridge, twice; the folder is the card's again afterwards */
    type("RUN game.zip\n");
    CHECK(go() == -1 && printed("main: hi") && printed("data: from the archive") && printed("more: and more") && shows("Ready.") && !shows("Error"));
    CHECK(!strcmp(fs_getcwd(), "/sd") && !strcmp(env.cart, "/ar") && !strcmp(env.name, "/ar/main.lua"));
    type("CLS\nRUN\n");
    CHECK(go() == -1 && printed("main: hi") && printed("more: and more") && !strcmp(fs_getcwd(), "/sd"));
    type("CLS\nMOUNT\n");
    CHECK(go() == -1 && shows("/ar") && shows("/sd/game.zip"));
    type("CLS\nFILES /ar\n");
    CHECK(go() == -1 && shows("main.lua") && shows("lib.lua") && shows("data.txt") && shows("sub") && shows("<DIR>"));
    type("CLS\nLIST\n");
    CHECK(go() == -1 && shows("require(\"lib\")"));

    /* nothing can be written there */
    type("CLS\nprint(io.open(\"/ar/new.txt\", \"w\"))\n");
    CHECK(go() == -1 && shows("read-only"));
    type("CLS\nSAVE /ar/copy.lua\n");
    CHECK(go() == -1 && shows("Cannot save /ar/copy.lua: read-only") && !strcmp(env.name, "/ar/main.lua"));
    type("CLS\nLOAD game.zip\n");
    CHECK(go() == -1 && shows("game.zip is an archive: RUN it"));

    /* an open file keeps it mounted; UNMOUNT takes it away, and RUN says the program's archive is gone */
    type("CLS\nf = io.open(\"/ar/data.txt\")\nUNMOUNT\n");
    CHECK(go() == -1 && shows("Cannot unmount /ar: a file in it is open."));
    type("CLS\nf:close()\nUNMOUNT\nRUN\n");
    fs_stat_t st;
    CHECK(go() == -1 && fs_stat("/ar/main.lua", &st) == FS_ENOENT && shows("Cannot go to /ar"));
    type("CLS\nUNMOUNT\nMOUNT\n");
    CHECK(go() == -1 && shows("No archive is mounted at /ar.") && shows("No archives mounted."));

    /* one cartridge in place of another; RUN file for a plain program, which is not a cartridge's */
    type("CLS\nRUN game.zip\nRUN other.zip\n");
    CHECK(go() == -1 && printed("the other game"));
    type("CLS\nMOUNT\n");
    CHECK(go() == -1 && shows("/sd/other.zip") && !shows("/sd/game.zip"));
    type("CLS\nRUN hello\n");
    CHECK(go() == -1 && printed("hello from the card") && env.cart[0] == 0 && !strcmp(env.name, "hello.lua"));

    /* mount() and unmount() in Lua, and a second archive under another name */
    type("CLS\nprint(mount(\"game.zip\", \"cart\"))\nprint(io.open(\"/cart/sub/more.txt\"):read(\"a\"))\n");
    CHECK(go() == -1 && printed("true") && printed("and more"));
    type("CLS\nprint(mount(\"game.zip\", \"cart\"))\n");   /* (the same archive again: nothing to do) */
    CHECK(go() == -1 && printed("true"));
    type("CLS\nprint(unmount(\"cart\"))\nprint(unmount(\"cart\"))\n");
    CHECK(go() == -1 && printed("true") && shows("no archive is mounted at /cart"));
    type("CLS\nprint(mount(\"notzip.zip\"))\n");
    CHECK(go() == -1 && shows("cannot mount notzip.zip: not a zip archive"));

    /* what goes wrong */
    type("CLS\nMOUNT notzip.zip\n");
    CHECK(go() == -1 && shows("Cannot mount notzip.zip: not a zip archive"));
    type("CLS\nRUN missing.zip\n");
    CHECK(go() == -1 && shows("Cannot mount missing.zip: no such file or directory"));
    type("CLS\nRUN nomain.zip\n");
    CHECK(go() == -1 && shows("nomain.zip has no main.lua") && fs_stat("/ar/readme.txt", &st) == 0);
    type("CLS\nMOUNT game.zip sd\nUNMOUNT sd\n");
    CHECK(go() == -1 && shows("that name is taken (and not by an archive)") && shows("No archive is mounted at /sd.") && fs_stat("/sd/hello.lua", &st) == 0);
    type("CLS\nMOUNT game.zip a/b\n");
    CHECK(go() == -1 && shows("not a name for a mount"));
    type("CLS\nMOUNT game.zip g1\nMOUNT other.zip g2\nMOUNT nomain.zip g3\n");   /* (with /ar: four mounts and the card) */
    CHECK(go() == -1 && shows("too many archives mounted"));

    /* all of it let go of, and their memory back */
    type("CLS\nUNMOUNT\nUNMOUNT g1\nUNMOUNT g2\nMOUNT\n");
    CHECK(go() == -1 && shows("No archives mounted.") && allocs - allocs_before == releases - releases_before);
}

static long file_bytes(const char *path, uint8_t *out, size_t cap)
{
    const int fd = fs_open(path, FS_RDONLY);
    if (fd < 0)
        return fd;
    long n = 0;
    int r;
    while ((r = fs_read(fd, out + n, cap - (size_t)n)) > 0)
        n += r;
    fs_close(fd);
    return n;
}

static uint16_t rgb565(int r, int g, int b) { return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)); }

/* loadgfx, loadmap, savegfx, savemap: what is saved comes back the same (saved again, the files are the same bytes), and broken or unfitting files
 * are errors that change nothing */
static void test_tgf_files(void)
{
    static uint8_t a[70000], b[70000];
    fresh();
    CHECK(put_file("/sd/save.lua",
                   "gfx(8)\npalette(\"1\", 10, 200, 30)\npalette(\"A\", 255, 128, 0)\npalette(200, 1, 2, 3)\n"
                   "tiledef(1, string.rep(\"1\", 32) .. string.rep(\"A\", 32))\ntiledef(7, string.rep(\".\", 63) .. \"A\")\nsprdef(2, string.rep(\"A1\", 32))\n"
                   "settileflags(1, 1)\nsettileflags(9, 4)\nanimdef(3, \"pingpong\", 5, \"2 1:7\")\n"
                   "newmap(20, 15)\ntile(0, 0, 1)\ntile(5, 3, 7, 1)\ntile(19, 14, 1, 3)\n"
                   "layer(2)\nnewmap(4, 4)\nwrap(true)\ntile(1, 1, 7, 2)\nlayer(1)\n"
                   "savegfx(\"level.tgf\")\nsavemap(\"level.map\")\nsavemap(\"one.map\", 2)\nprint(\"saved\")\n") > 0);
    CHECK(put_file("/sd/load.lua",
                   "loadgfx(\"level.tgf\")\nloadmap(\"level.map\")\nprint(\"tiles\", gettile(0, 0), gettile(5, 3), gettile(19, 14))\n"
                   "layer(2)\nprint(\"layer 2\", gettile(1, 1), gettile(5, 5))\nlayer(1)\n"
                   "savegfx(\"again.tgf\")\nsavemap(\"again.map\")\nloadmap(\"one.map\", 3)\nsavemap(\"three.map\", 3)\nwaitframe()\nprint(\"loaded\")\n") > 0);
    type("LOAD save\nRUN\n");
    CHECK(go() == -1 && printed("saved") && !shows("Error"));
    type("CLS\nLOAD load\nRUN\n");
    CHECK(go() == -1 && printed("loaded") && !shows("Error"));
    CHECK(printed("tiles   1       7       1") && printed("layer 2 7       7"));   /* (tabs to every 8th column; 5, 5 is 1, 1 again: the map wraps) */
    long na = file_bytes("/sd/level.tgf", a, sizeof a), nb = file_bytes("/sd/again.tgf", b, sizeof b);
    CHECK(na > 0 && na == nb && !memcmp(a, b, (size_t)na));
    CHECK(!memcmp(a, "TGACTGF1\x04\0\0\0\x08\0\0\0", 16));
    if (na != 16 + (12 + 4 + 768) + (12 + 8 + 8 * 64) + (12 + 8 + 3 * 64) + (12 + 4 + 10) + (12 + 4 + 8) + 12)
        printf("level.tgf is %ld bytes\n", na);
    CHECK(na == 16 + (12 + 4 + 768) + (12 + 8 + 8 * 64) + (12 + 8 + 3 * 64) + (12 + 4 + 10) + (12 + 4 + 8) + 12);   /* (tiles to 7, sprites to 2, flags to 9) */
    na = file_bytes("/sd/level.map", a, sizeof a);
    nb = file_bytes("/sd/again.map", b, sizeof b);
    CHECK(na == 16 + (12 + 12 + 2 * 20 * 15) + (12 + 12 + 2 * 4 * 4) + 12 && na == nb && !memcmp(a, b, (size_t)na));
    na = file_bytes("/sd/one.map", a, sizeof a);
    nb = file_bytes("/sd/three.map", b, sizeof b);
    CHECK(na == nb && na == 16 + 12 + 12 + 32 + 12 && a[28] == 2 && b[28] == 3 && a[29] == 1);   /* (the layer, and it wraps) */
    b[28] = 2;
    CHECK(!memcmp(a, b, (size_t)na));
    CHECK(shown_g.palette['1'] == rgb565(10, 200, 30) && shown_g.palette['A'] == rgb565(255, 128, 0) && shown_g.palette[200] == rgb565(1, 2, 3));
    CHECK(image[0][0] == '1' && image[3][7] == '1' && image[4][0] == 'A' && image[7][7] == 'A');

    /* without gfx first, loadgfx makes the graphics, at the file's size */
    CHECK(put_file("/sd/fresh.lua", "loadgfx(\"level.tgf\")\nnewmap(20, 15)\ntile(0, 0, 1)\nwaitframe()\nprint(\"fresh\")\n") > 0);
    type("CLS\nLOAD fresh\nRUN\n");
    CHECK(go() == -1 && printed("fresh") && image[0][0] == '1' && image[7][0] == 'A' && shown_g.palette['1'] == rgb565(10, 200, 30));

    /* what goes wrong, and that it changes nothing */
    CHECK(put_file("/sd/other.lua", "gfx(8)\npalette(\"1\", 1, 1, 1)\ntiledef(1, string.rep(\"A\", 64))\nsavegfx(\"other.tgf\")\nprint(\"other\")\n") > 0);
    type("CLS\nLOAD other\nRUN\n");
    CHECK(go() == -1 && printed("other"));
    na = file_bytes("/sd/other.tgf", a, sizeof a);
    CHECK(put_data("/sd/cut.tgf", a, (size_t)na - 1) > 0 && put_file("/sd/bad.tgf", "this is not a graphics file at all, only text") > 0);
    CHECK(put_file("/sd/errors.lua",
                   "print(pcall(loadgfx, \"nothere.tgf\"))\nprint(pcall(loadgfx, \"bad.tgf\"))\nloadgfx(\"level.tgf\")\nprint(pcall(loadgfx, \"cut.tgf\"))\n"
                   "newmap(20, 15)\ntile(0, 0, 1)\nwaitframe()\n"
                   "print(pcall(loadmap, \"level.tgf\"))\nprint(pcall(loadmap, \"level.map\", 1))\nprint(pcall(savemap, \"x.map\", 4))\n"
                   "print(pcall(loadgfx, \"save.lua\"))\n") > 0);
    type("CLS\nLOAD errors\nRUN\n");
    CHECK(go() == -1 && shows("Ready."));
    CHECK(shows("loadgfx: nothere.tgf: no such file or directory") && shows("loadgfx: bad.tgf: not a TGF file") && shows("loadgfx: cut.tgf: cut short"));
    CHECK(shows("loadmap: level.tgf has no map") && shows("loadmap: level.map has 2 maps") && shows("savemap: there is no map on layer 4"));
    CHECK(image[0][0] == '1' && image[7][0] == 'A' && shown_g.palette['1'] == rgb565(10, 200, 30));   /* (cut.tgf changed nothing) */
    CHECK(put_file("/sd/sizes.lua", "gfx(16)\nprint(pcall(loadgfx, \"level.tgf\"))\nprint(pcall(savemap, \"x.map\"))\n") > 0);
    type("CLS\nLOAD sizes\nRUN\n");
    CHECK(go() == -1 && shows("has tiles of 8 pixels, the graphics now 16 (gfx(8) fi") && shows("savemap: there is no map to save"));
    fs_stat_t st;
    CHECK(fs_stat("/sd/x.map", &st) == FS_ENOENT && fs_stat("/sd/x.map.TMP", &st) == FS_ENOENT);

    /* from a cartridge */
    na = file_bytes("/sd/level.tgf", a, sizeof a);
    static const char *const names[] = {"main.lua", "gfx/level.tgf"};
    const char *texts[] = {"loadgfx(\"gfx/level.tgf\")\nnewmap(20, 15)\ntile(0, 0, 1)\nwaitframe()\nprint(\"cartridge\")\n", (const char *)a};
    const size_t lens[] = {strlen(texts[0]), (size_t)na};
    static uint8_t z[80000];
    CHECK(put_data("/sd/cart.zip", z, zip_of(z, 2, names, texts, lens)) > 0);
    type("CLS\nRUN cart.zip\n");
    CHECK(go() == -1 && printed("cartridge") && image[0][0] == '1' && shown_g.palette['A'] == rgb565(255, 128, 0));
    type("UNMOUNT\n");
    CHECK(go() == -1);
    CHECK(freed_by_new());

    /* examples/gfxfiles.lua, which saves, starts afresh and loads back, until B */
    const char *text = read_example("gfxfiles.lua");
    fresh();
    press_b_after = 40;
    CHECK(put_file("/sd/gfxfiles.lua", text) > 0);
    type("LOAD gfxfiles\nRUN\n");
    CHECK(go() == -1 && shows("Loaded gfxfiles.tgf and gfxfiles.map back") && !shows("Error"));
    CHECK(pixels('1') > 10000 && pixels('2') > 0 && pixels('3') > 0 && pixels('4') > 10000 && shown_g.palette['3'] == rgb565(90, 160, 70));
    CHECK(fs_stat("/sd/gfxfiles.tgf", &st) == 0 && fs_stat("/sd/gfxfiles.map", &st) == 0);
}

/* readmap and writemap: a map file's layers as tables and back, the display's layers left as they are */
static void test_readmap_writemap(void)
{
    static uint8_t a[4000], b[4000];
    fresh();
    CHECK(put_file("/sd/rw.lua",
                   "gfx(8)\nnewmap(5, 3)\ntile(0, 0, 9)\ntile(4, 2, 200, 1)\ntile(2, 1, 17, 3)\n"
                   "layer(3)\nnewmap(2, 2)\nwrap(true)\ntile(1, 0, 6, 2)\nlayer(1)\nsavemap(\"s.map\")\n"
                   "local m = readmap(\"s.map\")\n"
                   "print(\"one\", m[1].w, m[1].h, m[1].wrap, #m[1], m[1][1], m[1][15], m[1][8], m[1][2])\nprint(\"gone\", m[2], m[4])\n"
                   "print(\"three\", m[3].w, m[3].h, m[3].wrap, #m[3], m[3][2], m[3][1])\n"
                   "writemap(\"w.map\", m)\n"
                   "local h = {}\nfor i = 1, 12 do h[i] = i - 1 end\nh[12] = 255 + 1024 + 2048\nh.w, h.h = 4, 3\n"
                   "writemap(\"h.map\", {[2] = h})\nlayer(2)\nloadmap(\"h.map\")\n"
                   "print(\"loaded\", gettile(1, 0), gettile(3, 2), gettile(0, 0))\nlayer(1)\n"
                   "print(\"layers\", gettile(0, 0), gettile(4, 2))\n"
                   "local back = readmap(\"h.map\")\nprint(\"back\", back[2].w, back[2].h, back[2].wrap, back[2][12], back[2][2], back[1])\n"
                   "savegfx(\"g.tgf\")\nprint(\"none\", next((readmap(\"g.tgf\"))))\nprint(\"size\", select(2, readmap(\"s.map\")))\n"
                   "print(\"done\")\n") > 0);
    type("LOAD rw\nRUN\n");
    CHECK(go() == -1 && printed("done") && !shows("Error"));
    CHECK(printed("one     5       3       false   15      9       1224    3089    0") && printed("gone    nil     nil"));   /* (200 + 1024; 17 + 3072) */
    CHECK(printed("three   2       2       true    4       2054    0"));
    CHECK(printed("loaded  1       255     0") && printed("layers  9       200") && printed("back    4       3       false   3327    1       nil"));
    CHECK(printed("none    nil") && printed("size    8"));
    const long na = file_bytes("/sd/s.map", a, sizeof a), nb = file_bytes("/sd/w.map", b, sizeof b);
    CHECK(na > 0 && na == nb && !memcmp(a, b, (size_t)na));   /* written from what readmap gave: the same bytes */

    /* what goes wrong: an error, and no file */
    CHECK(put_file("/sd/bad1.lua",
                   "gfx(8)\nlocal function m(t) t.w, t.h = t.w or 2, t.h or 1 return t end\n"
                   "print(pcall(writemap, \"x.map\", {[1] = m({0, 256})}))\n"
                   "print(pcall(writemap, \"x.map\", {[1] = m({0, -1})}))\n"
                   "print(pcall(writemap, \"x.map\", {[1] = m({0, 4096})}))\n"
                   "print(pcall(writemap, \"x.map\", {[1] = m({0, 1.5})}))\n"
                   "print(pcall(writemap, \"x.map\", {[1] = m({0})}))\n"
                   "print(pcall(writemap, \"x.map\", {[1] = m({0, 0}), [2] = m({0, 300})}))\n") > 0);
    type("CLS\nLOAD bad1\nRUN\n");
    CHECK(go() == -1 && shows("Ready."));
    CHECK(shows("writemap: map 1 at 1, 0 (entry 2): not a tile 0 to 255 with its flips") && shows("writemap: map 2 at 1, 0 (entry 2)"));
    int wrong = 0;
    for (int i = 0; i < 25; i++)
        wrong += strstr(row(i), "not a tile 0 to 255") != NULL;
    CHECK(wrong == 6);   /* 256, -1, 4096, 1.5, nil, and map 2's 300 */
    CHECK(put_file("/sd/bad2.lua",
                   "gfx(8)\nlocal function m(t) t.w, t.h = t.w or 2, t.h or 1 return t end\n"
                   "print(pcall(writemap, \"x.map\", {}))\n"
                   "print(pcall(writemap, \"x.map\", {[5] = m({0, 0})}))\n"
                   "print(pcall(writemap, \"x.map\", {x = m({0, 0})}))\n"
                   "print(pcall(writemap, \"x.map\", {[1] = 7}))\n"
                   "print(pcall(writemap, \"x.map\", {[1] = m({0, 0, w = 0})}))\n"
                   "print(pcall(writemap, \"x.map\", {[1] = m({w = 2048, h = 1024})}))\n"
                   "print(pcall(readmap, \"nothere.map\"))\nprint(pcall(readmap, \"bad1.lua\"))\n") > 0);
    type("CLS\nLOAD bad2\nRUN\n");
    CHECK(go() == -1 && shows("Ready."));
    CHECK(shows("writemap: there is no map to write") && shows("writemap: map 1 is a number, not a table"));
    int numbered = 0, sizes = 0;
    for (int i = 0; i < 25; i++) {
        numbered += strstr(row(i), "writemap: the maps are numbered by their layers, 1 to 4") != NULL;
        sizes += strstr(row(i), "writemap: map 1: w and h are whole numbers from 1, w * h at most 1048576") != NULL;
    }
    CHECK(numbered == 2 && sizes == 2);   /* [5] and x; w = 0 and 2048 * 1024 */
    CHECK(shows("readmap: nothere.map: no such file") && shows("readmap: bad1.lua: not a TGF file"));
    fs_stat_t st;
    CHECK(fs_stat("/sd/x.map", &st) == FS_ENOENT && fs_stat("/sd/x.map.TMP", &st) == FS_ENOENT);
}

/* A program in t.lua, run with these keys typed after RUN (the mouse is as the test set it after fresh, which this calls: set it in `setup`) */
static void run_with_keys(const char *text, const char *keys, void (*setup)(void))
{
    fresh();
    if (setup)
        setup();
    CHECK(put_file("/sd/t.lua", text) > 0);
    type("LOAD t\nRUN\n");
    type(keys);
    CHECK(go() == -1);
}

static void mouse_held(void)
{
    tmouse = (plat_mouse_t){.present = true, .x = 10, .y = 20, .buttons = PLAT_MOUSE_LEFT | PLAT_MOUSE_MIDDLE, .pressed = PLAT_MOUSE_LEFT | PLAT_MOUSE_RIGHT,
                            .wheel = -2};   /* (right went down and up again within the frame: pressed, not held) */
}

/* key(): the keys typed while the program runs, by name; mouse() and click(): the pointer and the buttons, as the machine has them at the frame */
static void test_keys_and_mouse(void)
{
    /* every kind of key, in the order typed; what nothing types is passed over */
    static const char collect[] =
        "local got = {}\n"
        "repeat\n"
        "  local k = key()\n"
        "  got[#got + 1] = k\n"
        "until not k\n"
        "print(#got .. \" keys\")\n"
        "for i = 1, #got, 8 do\n"
        "  print(table.concat(got, \",\", i, math.min(i + 7, #got)))\n"
        "end\n";
    run_with_keys(collect, "aZ 7?{UP}{DOWN}{LEFT}{RIGHT}{HOME}{END}{PGUP}{X128}{PGDN}{INS}{F1}{F12}\n{BS}{TAB}{X200}{ESC}{DEL}^A^Z{NUL}{CR}{FS}", NULL);
    CHECK(printed("26 keys"));
    {
        static const char *const want[] = {"a,Z, ,7,?,up,down,left", "right,home,end,pageup,pagedown,insert,f1,f12",
                                           "enter,backspace,tab,escape,delete,ctrl+a,ctrl+z,ctrl+@", "enter,ctrl+\\", "Ready."};
        CHECK(rows_after("26 keys", want, 5));
    }
    CHECK(env.game == NULL && presents == 0);   /* (no graphics needed) */

    /* Ctrl+C is not a key: it stops the program */
    run_with_keys("local k\nrepeat k = key() until k\nprint(\"got \" .. k)\n", "^C", NULL);
    CHECK(shows("Break") && !shows("got "));

    /* keys typed while the program was busy (kept for it by the environment, as for io.read: the loop is long enough for it to look at the keys) come
     * first, in order */
    run_with_keys("for i = 1, 1000000 do end\nlocal s = \"\"\nrepeat\n  local k = key()\n  s = s .. (k or \"\")\nuntil not k\nprint(\"[\" .. s .. \"]\")\n",
                  "abc", NULL);
    CHECK(printed("[abc]"));

    /* with the picture up */
    run_with_keys("gfx(8)\nlocal n = 0\nrepeat\n  waitframe()\n  n = n + 1\nuntil key() == \"q\" or n > 300\nprint(n <= 300 and \"quit by key\" or \"no key\")\n",
                  "xq", NULL);
    CHECK(printed("quit by key"));

    /* the mouse */
    static const char pointer[] =
        "local function b(...)\n"
        "  local t = {}\n"
        "  for i = 1, select(\"#\", ...) do t[i] = tostring((select(i, ...))) end\n"
        "  return table.concat(t, \" \")\n"
        "end\n"
        "print(\"m \" .. b(mouse()))\n"
        "print(b(click(), click(\"left\"), click(\"right\"), click(2), click(\"Middle\"), click(4), click(6), click(nil)))\n"
        "mouse(700, -5)\n"
        "print(b(mouse()))\n"
        "mouse(12.7, 30)\n"
        "print(b(mouse()))\n";
    run_with_keys(pointer, "", mouse_held);
    {
        static const char *const want[] = {"true true true true false false true true", "319 0 true false true -2", "12 30 true false true -2", "Ready."};
        CHECK(strcmp(row(row_of("m ")), "m 10 20 true false true -2") == 0 && rows_after("m ", want, 4));
    }
    CHECK(mouse_sets == 2 && env.game == NULL && presents == 0);
    /* no mouse: the pointer in the middle, nothing held or clicked, and putting it somewhere does nothing */
    mouse_on = 0;
    run_with_keys("print(\"m \" .. table.concat({tostring(click(\"right\")), mouse()}, \" \", 1, 3))\nprint(select(6, mouse()))\nmouse(1, 2)\nprint(\"m2 \" .. mouse())\n",
                  "", mouse_held);
    mouse_on = 1;
    CHECK(printed("m false 160 120") && printed("0") && printed("m2 160") && !shows("Error"));
    /* mistakes */
    run_with_keys("print(click(\"jump\"))\n", "", NULL);
    CHECK(shows("click(button): \"left\" \"right\" \"middle\", or 1, 2, 4"));
    run_with_keys("print(click(8))\n", "", NULL);
    CHECK(shows("click(button): \"left\" \"right\" \"middle\", or 1, 2, 4"));
    run_with_keys("mouse(\"x\", 1)\n", "", NULL);
    CHECK(shows("bad argument #1 to 'mouse'"));
    run_with_keys("mouse(5)\n", "", NULL);
    CHECK(shows("bad argument #2 to 'mouse'"));
}

/* examples/paint.lua, which runs until Escape: keys given one a frame (so that each frame's picture shows what the one before did), and a mouse that
 * moves as paint_mouse_at says */
static int paint_frame, paint_mouse;
static int feed_keys[128], feed_n, feed_pos;

static void paint_mouse_at(int f)
{
    tmouse.pressed = 0;
    tmouse.wheel = 0;
    if (f == 5) {                                       /* on the blue of the bar (cells 12 to 14): click */
        tmouse = (plat_mouse_t){.present = true, .x = 12 * 8 + 5, .y = 5, .buttons = PLAT_MOUSE_LEFT, .pressed = PLAT_MOUSE_LEFT};
    } else if (f == 6) {
        tmouse.buttons = 0;
    } else if (f >= 10 && f <= 15) {                    /* a stroke along row 10 from cell 2 to cell 22, 4 cells a frame */
        tmouse.x = (int16_t)((2 + (f - 10) * 4) * 8 + 3);
        tmouse.y = 10 * 8 + 3;
        tmouse.buttons = PLAT_MOUSE_LEFT;
        tmouse.pressed = f == 10 ? PLAT_MOUSE_LEFT : 0;
    } else if (f == 16) {
        tmouse.buttons = 0;
    } else if (f == 18) {                               /* 1 chooses black (a key, below) ... */
    } else if (f == 20) {                               /* ... and the right button on a blue cell picks blue up again */
        tmouse.x = 12 * 8 + 1;
        tmouse.buttons = PLAT_MOUSE_RIGHT;
    } else if (f == 21) {
        tmouse.buttons = 0;
        tmouse.wheel = -1;                              /* towards you: the next colour, yellow */
    } else if (f == 22) {
        tmouse.x = 200;
        tmouse.y = 200;
    }
}

static void (*mouse_script)(int f);   /* the mouse of another paced test, frame by frame (NULL: none) */

static uint32_t paced_wait_frame(void)
{
    const int f = ++paint_frame;
    if (paint_mouse)
        paint_mouse_at(f);
    if (mouse_script)
        mouse_script(f);
    if (feed_pos < feed_n) {
        CHECK(script_len < 8192);
        script[script_len++] = feed_keys[feed_pos++];
    }
    return t_wait_frame();
}

/* paint.lua run afresh, with these keys (one a frame from the first; "." is a frame with none) and the mouse if asked; it must end by itself */
static void paint_run(const char *text, const char *keys, int with_mouse)
{
    fresh();
    CHECK(put_file("/sd/paint.lua", text) > 0);
    env.hooks.wait_frame = paced_wait_frame;
    paint_frame = 0;
    paint_mouse = with_mouse;
    type(keys);
    feed_n = script_len;
    CHECK(feed_n <= 128);
    for (int i = 0; i < feed_n; i++)
        feed_keys[i] = script[i] == '.' ? 0x1FF : script[i] == 0x12E ? '.' : script[i];   /* (a code that types nothing; {DOT}: a full stop) */
    feed_pos = 0;
    script_len = 0;
    type("LOAD paint\nRUN\n");
    CHECK(go() == -1 && shows("Painted.") && !shows("Error"));
}

#define CELL(x, y) image[(y) * 8 + 1][(x) * 8 + 7]   /* a pixel of the cell that the pointer's sprite does not cover */

static void test_example_paint(void)
{
    const char *text = read_example("paint.lua");
    fs_stat_t st;
    /* with the keys only: the pointer starts in the middle (160, 120: cell 20, 15); 3 chooses red; two cells right and one down; space paints; s saves */
    paint_run(text, "3{RIGHT}{RIGHT}{DOWN} s{ESC}", 0);
    CHECK(CELL(22, 16) == '3' && CELL(20, 15) == '2' && CELL(23, 16) == '2');     /* the red cell on the white canvas */
    CHECK(image[0][36 * 8] == '3' && image[0][30 * 8] == '4');                   /* red chosen; the bar green: saved */
    CHECK(tmouse.x == 176 && tmouse.y == 128 && image[128][176] == '1');         /* the pointer moved, and is drawn there */
    CHECK(fs_stat("/sd/paint.map", &st) == 0);
    /* c clears */
    paint_run(text, "3{RIGHT}{RIGHT}{DOWN} c{ESC}", 0);
    CHECK(CELL(22, 16) == '2' && image[0][36 * 8] == '3' && image[0][30 * 8] == '9');
    /* save, clear, choose black, load: the red cell is back, and the bar shows black chosen */
    paint_run(text, "3{RIGHT}{RIGHT}{DOWN} sc1l{ESC}", 0);
    CHECK(CELL(22, 16) == '3' && image[0][36 * 8] == '1' && image[0][30 * 8] == '4');
    /* l with nothing saved: the bar turns red, and the program goes on */
    paint_run(text, "l{ESC}", 0);
    CHECK(image[0][30 * 8] == '3');

    /* with the mouse: the bar chooses blue; a stroke fills the cells between where the mouse was at each frame; the right button picks blue up again
     * after 1 chose black; the wheel then gives yellow */
    paint_run(text, "..................1.......{ESC}", 1);
    for (int x = 2; x <= 22; x++)
        CHECK(CELL(x, 10) == '5');
    CHECK(CELL(1, 10) == '2' && CELL(23, 10) == '2' && CELL(12, 11) == '2' && CELL(12, 9) == '2');
    CHECK(image[0][36 * 8] == '6' && image[200][200] == '1');
}
#undef CELL

/* ---- the sprite and tile editor (lua/draw.lua) ---- */

static const char *draw_lua(void)
{
    static char text[131072];
    FILE *f = fopen("lua/draw.lua", "rb");
    CHECK(f != NULL);
    const size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    text[n] = 0;
    CHECK(n > 1000 && n < sizeof text - 200);
    return text;
}

/* The last picture as a PPM file, to look at (when SHOT_DIR is set). */
static void shot(const char *name)
{
    const char *dir = getenv("SHOT_DIR");
    if (!dir)
        return;
    char path[512];
    snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f)
        return;
    fprintf(f, "P6\n%d %d\n255\n", TG_WIDTH, TG_HEIGHT);
    for (int y = 0; y < TG_HEIGHT; y++)
        for (int x = 0; x < TG_WIDTH; x++) {
            const uint16_t c = shown_g.palette[image[y][x]];
            const uint8_t rgb[3] = {(uint8_t)((c >> 11) << 3), (uint8_t)(((c >> 5) & 63) << 2), (uint8_t)((c & 31) << 3)};
            fwrite(rgb, 1, 3, f);
        }
    fclose(f);
}

static int mouse_x, mouse_y;   /* where the scripted mouse is */
static void mouse_to(int x, int y, unsigned buttons, unsigned pressed)
{
    mouse_x = x, mouse_y = y;
    tmouse = (plat_mouse_t){.present = true, .x = (int16_t)x, .y = (int16_t)y, .buttons = (uint8_t)buttons, .pressed = (uint8_t)pressed};
}

/* Lua too long for a line at the prompt, run from a file */
static void run_check(const char *code)
{
    CHECK(put_file("/sd/chk.lua", code) > 0);
    type("dofile(\"chk.lua\")\n");
    CHECK(go() == -1 && !shows("Error"));
}

/* draw.lua run with the files on the disk as they are (fresh() is the caller's), the lines typed at its start (the file's name, ...), then keys one a
 * frame ("." a frame with none) and the mouse as `script` says; it must end by itself. */
static void editor_run(const char *typed, const char *keys, void (*mouse_fn)(int f))
{
    CHECK(put_file("/sd/draw.lua", draw_lua()) > 0);
    env.hooks.wait_frame = paced_wait_frame;
    paint_frame = 0;
    paint_mouse = 0;
    mouse_script = mouse_fn;
    script_len = script_pos = 0;
    type(keys);
    feed_n = script_len;
    CHECK(feed_n <= 128);
    for (int i = 0; i < feed_n; i++)
        feed_keys[i] = script[i] == '.' ? 0x1FF : script[i] == 0x12E ? '.' : script[i];   /* ({DOT}: a full stop typed) */
    feed_pos = 0;
    script_len = 0;
    type("CLS\nLOAD draw\nRUN\n");
    type(typed);
    CHECK(go() == -1 && shows("Left the editor") && !shows("Error"));
    mouse_script = NULL;
}

/* the drawing of tiles of 8 pixels is at 0, 16, 16 screen pixels a tile pixel (8 for tiles of 16) */
#define PIXEL_AT(size, px, py) ((px) * (128 / (size)) + 3), (16 + (py) * (128 / (size)) + 3)

static void script_pen8(int f)
{
    if (f == 1)
        mouse_to(160, 120, 0, 0);
    else if (f == 3)
        mouse_to(PIXEL_AT(8, 2, 3), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);   /* the pen, with colour A (70) */
    else if (f == 4)
        mouse_to(PIXEL_AT(8, 4, 3), PLAT_MOUSE_LEFT, 0);                 /* dragged two pixels on: the one between is drawn too */
    else if (f == 5)
        mouse_to(mouse_x, mouse_y, 0, 0);
}

static void test_editor_new8(void)
{
    fresh();
    editor_run("NEW.TGF\n8\n", "......x.^S.{ESC}", script_pen8);
    CHECK(shows("Left the editor.") && !shows("without saving"));
    shot("editor8");
    /* what is on the screen: the tile flipped across (pixels 3 to 5 of row 3), the letters, the pointer */
    CHECK(image[16 + 3 * 16 + 8][5 * 16 + 8] == 70 && image[16 + 3 * 16 + 8][3 * 16 + 8] == 70 && image[16 + 3 * 16 + 8][2 * 16 + 8] != 70);
    CHECK(image[19][3] == 250 && image[19][19] == 251 && image[19][0] == 249);   /* see-through pixels in grey checks, the grid dark grey */
    int white = 0;
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 24; x++)
            white += image[y][x] == 252;
    CHECK(white > 10);                                                   /* "TIL" in white */
    /* the file: tile 1 flipped, the letters in the top tiles, the standard colours */
    run_check("gfx(8) loadgfx(\"NEW.TGF\")\n"
              "print(\"px \" .. tilepix(1, 5, 3) .. \" \" .. tilepix(1, 4, 3) .. \" \" .. tilepix(1, 3, 3) .. \" \" .. tilepix(1, 2, 3))\n"
              "print(\"font \" .. tostring(chartile(\"A\") > 200 and chartile(\" \") > 200))\n");
    CHECK(printed("px 70 70 70 0") && printed("font true"));
}

static void script_big16(int f)
{
    if (f == 1)
        mouse_to(160, 120, 0, 0);
    else if (f == 3)
        mouse_to(192 + 2 * 16 + 4, 20, PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);   /* tile 2 on the sheet */
    else if (f == 4)
        mouse_to(mouse_x, mouse_y, 0, 0);
    else if (f == 6)
        mouse_to(PIXEL_AT(16, 0, 0), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);     /* (key l at frame 5): a line from the corner ... */
    else if (f == 7)
        mouse_to(PIXEL_AT(16, 8, 8), PLAT_MOUSE_LEFT, 0);
    else if (f == 8)
        mouse_to(PIXEL_AT(16, 15, 15), PLAT_MOUSE_LEFT, 0);                 /* ... to the other */
    else if (f == 9)
        mouse_to(mouse_x, mouse_y, 0, 0);
    else if (f == 11)
        mouse_to(PIXEL_AT(16, 15, 0), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);    /* (key f at 10): fill above the line with A */
    else if (f == 12)
        mouse_to(mouse_x, mouse_y, 0, 0);
    else if (f == 16)
        mouse_to((52 % 16) * 8 + 3, 160 + (52 / 16) * 4 + 1, PLAT_MOUSE_RIGHT, PLAT_MOUSE_RIGHT);   /* colour B: 52 */
    else if (f == 17)
        mouse_to(PIXEL_AT(16, 0, 15), PLAT_MOUSE_RIGHT, PLAT_MOUSE_RIGHT);  /* (key f at 15... still fill): fill below with B */
    else if (f == 18)
        mouse_to(mouse_x, mouse_y, 0, 0);
}

static void test_editor_big16(void)
{
    fresh();
    /* keys: l at 5, f at 10, z (undo the fill) at 13, Z (redo) at 14, 1 (flag solid) at 19, Ctrl+S at 21, Escape at 23 */
    editor_run("BIG.TGF\n16\n", "....l....f..zZ....1.^S.{ESC}", script_big16);
    CHECK(shows("Left the editor.") && !shows("without saving"));
    shot("editor16");
    run_check("gfx(16) loadgfx(\"BIG.TGF\")\n"
              "print(\"line \" .. tilepix(2, 0, 0) .. \" \" .. tilepix(2, 15, 15) .. \" \" .. tilepix(2, 7, 7))\n"
              "print(\"fill \" .. tilepix(2, 15, 0) .. \" \" .. tilepix(2, 9, 2) .. \" \" .. tilepix(2, 0, 15) .. \" \" .. tilepix(2, 2, 9))\n"
              "print(\"flags \" .. settileflags(2) .. \" \" .. settileflags(1))\n");
    CHECK(printed("line 70 70 70") && printed("fill 70 70 52 52") && printed("flags 1 0"));
}

static void test_editor_anim(void)
{
    fresh();
    /* F3: the animation tables; + adds sprite 0; Page Down the next sprite; + adds it; ] its time one more; m the mode (once); Ctrl+S; Escape */
    editor_run("ANIM.TGF\n8\n", "..{F3}.u.+.{PGDN}.+.].m.^S.{ESC}", NULL);   /* (u: dark checks; the row of colours A and B is not there to change) */
    CHECK(shows("Left the editor.") && !shows("without saving"));
    shot("editor_anim");
    int a_swatch = 0;
    for (int y = 144; y < 152; y++)
        for (int x = 0; x < 8; x++)
            a_swatch += image[y][x] == 70;
    CHECK(a_swatch == 0 && image[16 + 3][3] == 248);
    run_check("gfx(8) loadgfx(\"ANIM.TGF\")\n"
              "local m, t, f = animdef(1)\n"
              "print(\"anim \" .. m .. \" \" .. #f .. \" \" .. f[1][1] .. \":\" .. f[1][2] .. \" \" .. f[2][1] .. \":\" .. f[2][2])\n");
    CHECK(printed("anim once 2 0:8 1:9"));
}

/* Leaving with changes asks first: N leaves them unsaved, Y saves them */
static void test_editor_leave(void)
{
    fresh();
    editor_run("NOT.TGF\n\n", "..x.{ESC}.n", NULL);   /* (Enter for the size: 8) */
    CHECK(shows("Left the editor without saving."));
    fs_stat_t st;
    CHECK(fs_stat("/sd/NOT.TGF", &st) != 0);
    fresh();
    editor_run("\n\n", "..x.{ESC}.y", NULL);         /* (Enter for the name: DRAW.TGF) */
    CHECK(shows("Left the editor.") && !shows("without saving") && fs_stat("/sd/DRAW.TGF", &st) == 0);
    /* a file that is not a graphics file */
    fresh();
    CHECK(put_file("/sd/notes.txt", "hello\n") > 0);
    CHECK(put_file("/sd/draw.lua", draw_lua()) > 0);
    type("LOAD draw\nRUN\nnotes.txt\n");
    CHECK(go() == -1 && shows("notes.txt is not a graphics file (TGF).") && !shows("Error"));
}

/* A file with no empty tiles: the letters go in working tiles, and the file is not changed by them */
static void test_editor_full_file(void)
{
    fresh();
    run_program("gfx(8)\nfor i = 1, 255 do tiledef(i, string.rep(\"1\", 64)) end\nsavegfx(\"FULL.TGF\")\nprint(\"made\")\n");
    CHECK(printed("made"));
    static uint8_t before[64 * 1024], after[64 * 1024];
    const long nb = file_bytes("/sd/FULL.TGF", before, sizeof before);
    editor_run("FULL.TGF\n", "...{ESC}", NULL);
    CHECK(shows("Left the editor.") && !shows("without saving"));   /* (nothing changed: it did not ask) */
    shot("editor_full");
    int white = 0;
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 24; x++)
            white += image[y][x] == 252;
    CHECK(white > 10);                                               /* the letters, from working tiles */
    CHECK(file_bytes("/sd/FULL.TGF", after, sizeof after) == nb && memcmp(before, after, (size_t)nb) == 0);
}

/* Without a mouse: the arrows move the pointer (a tile at a time, and a pixel of the drawing at a time on it), space is the left button, a line takes a
 * space at each end; [ and E change colour A */
static void test_editor_keys(void)
{
    fresh();
    /* from 160, 120: five times left (8 pixels) is 120, 120: pixel 7, 6 of the drawing. Space: the pen. l, space, two left (16 pixels each:
     * pixel 5, 6), space: a line. [: colour A is 69; e: its editor; right twice: blue; up: one more; Enter: done. */
    editor_run("KEYS.TGF\n8\n", "..{LEFT}{LEFT}{LEFT}{LEFT}{LEFT} l {LEFT}{LEFT} [e{RIGHT}{RIGHT}{UP}\n^S.{ESC}", NULL);
    CHECK(shows("Left the editor.") && !shows("without saving"));
    shot("editor_keys");
    run_check("gfx(8) loadgfx(\"KEYS.TGF\")\n"
              "print(\"keys \" .. tilepix(1, 4, 6) .. \" \" .. tilepix(1, 5, 6) .. \" \" .. tilepix(1, 6, 6) .. \" \" .. tilepix(1, 7, 6))\n"
              "print(\"colour \" .. table.concat({palette(69)}, \" \"))\n");
    CHECK(printed("keys 0 70 70 70") && printed("colour 255 255 86"));
}

static void script_slope(int f)
{
    if (f == 1)
        mouse_to(160, 120, 0, 0);
    else if (f == 3)
        mouse_to(PIXEL_AT(8, 0, 0), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);   /* (l at frame 2) a line from 0, 0 ... */
    else if (f == 4)
        mouse_to(PIXEL_AT(8, 4, 1), PLAT_MOUSE_LEFT, 0);                 /* ... to 4, 1: down half way along */
    else if (f == 5)
        mouse_to(mouse_x, mouse_y, 0, 0);
}

/* A line that is not straight across or at 45 degrees: each pixel the nearest to the line */
static void test_editor_slope(void)
{
    fresh();
    editor_run("SLOPE.TGF\n8\n", ".l....^S.{ESC}", script_slope);
    run_check("gfx(8) loadgfx(\"SLOPE.TGF\")\n"
              "local t = {}\n"
              "for y = 0, 1 do for x = 0, 4 do t[#t + 1] = tilepix(1, x, y) == 70 and \"#\" or \".\" end end\n"
              "print(\"slope \" .. table.concat(t))\n");
    CHECK(printed("slope ##.....###"));   /* (rows 0 and 1, five pixels each) */
}

static void script_back(int f)
{
    if (f == 1)
        mouse_to(160, 120, 0, 0);
    else if (f == 6)
        mouse_to(128 + 6 * 8 + 3, 208 + 3, PLAT_MOUSE_RIGHT, PLAT_MOUSE_RIGHT);   /* the U button, with the right button: back */
    else if (f == 7)
        mouse_to(mouse_x, mouse_y, 0, 0);
}

/* U: what the see-through pixels show, on the drawing (pixel 0, 0 and its grid line), behind the sheet (tile 0) and in colour B's swatch */
static void test_editor_back(void)
{
    fresh();
    editor_run("BACK.TGF\n8\n", "..u.{ESC}.n", NULL);                  /* dark checks: black and dark grey, a grey grid */
    shot("editor_back_dark");
    CHECK(image[19][3] == 248 && image[19][0] == 250 && image[17][193] == 248 && image[145][65] == 248 && image[19][19] == 249);
    fresh();
    editor_run("BACK.TGF\n8\n", "..UU....{ESC}.n", script_back);       /* back twice from the first: blue, red; the button: yellow */
    shot("editor_back_yellow");
    CHECK(image[19][3] == 253 && image[19][0] == 249 && image[17][193] == 253 && image[145][65] == 253 && image[19][19] == 253);
}

static void script_two_buttons(int f)
{
    if (f == 1)
        mouse_to(160, 120, 0, 0);
    else if (f == 3)
        mouse_to(PIXEL_AT(8, 1, 1), PLAT_MOUSE_RIGHT, PLAT_MOUSE_RIGHT);                     /* the right button (B: see-through) ... */
    else if (f == 4)
        mouse_to(PIXEL_AT(8, 1, 1), PLAT_MOUSE_RIGHT | PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);    /* ... then the left one too: A, 70 */
    else if (f == 5)
        mouse_to(PIXEL_AT(8, 1, 1), PLAT_MOUSE_RIGHT, 0);                                    /* the left one up: its stroke ends */
    else if (f == 6)
        mouse_to(PIXEL_AT(8, 3, 1), PLAT_MOUSE_RIGHT, 0);                                    /* so moving draws nothing */
    else if (f == 7)
        mouse_to(mouse_x, mouse_y, 0, 0);
}

/* Both buttons: a stroke ends when its own button comes up, whatever the other one is doing */
static void test_editor_two_buttons(void)
{
    fresh();
    editor_run("TWO.TGF\n8\n", "........^S.{ESC}", script_two_buttons);
    run_check("gfx(8) loadgfx(\"TWO.TGF\")\n"
              "print(\"two \" .. tilepix(1, 1, 1) .. \" \" .. tilepix(1, 2, 1) .. \" \" .. tilepix(1, 3, 1))\n");
    CHECK(printed("two 70 0 0"));
}

static uint8_t keys_seen[TG_HEIGHT][TG_WIDTH], keys_seen2[TG_HEIGHT][TG_WIDTH];   /* the screen at a frame of the run, and at another */
static int keys_seen_at, keys_seen_at2;
static void script_keys_tab(int f)
{
    if (f == 1)
        mouse_to(160, 120, 0, 0);
    if (f == keys_seen_at)
        memcpy(keys_seen, image, sizeof image);
    if (f == keys_seen_at2)
        memcpy(keys_seen2, image, sizeof image);
}

/* tiles of 16: a click on the page (the next one) at frame 9, the wheel turned away (the one before) at 12 */
static void script_keys_tab16(int f)
{
    script_keys_tab(f);
    if (f == 9)
        mouse_to(160, 120, PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 10 || f == 13)
        mouse_to(160, 120, 0, 0);
    else if (f == 12)
        tmouse.wheel = 1;
}

/* the sprites (F2 at frame 2): a pixel of sprite 0 drawn at 4, so that the preview shows (the keys page must hide it) */
static void script_keys_spr(int f)
{
    script_keys_tab(f);
    if (f == 4)
        mouse_to(PIXEL_AT(8, 0, 0), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 5)
        mouse_to(mouse_x, mouse_y, 0, 0);
}

static int blue_in(const uint8_t (*im)[TG_WIDTH], int x0, int y0, int w, int h)
{
    int n = 0;
    for (int y = y0; y < y0 + h; y++)
        for (int x = x0; x < x0 + w; x++)
            n += im[y][x] == 255;
    return n;
}

/* The keys tab (F5 or ?): the keys a page, the headings on blue; Escape or F1 to F4 go back; every line fits and has its letters */
static void test_editor_keys_tab(void)
{
    /* tiles of 8: two pages of two columns (headings at rows 0, 5, 9, 13, 21 and 0, 3, 8, 13, 18; then 0, 8, 14, 18: the map's and the file's);
     * Page Down turns to the second; Escape goes back */
    fresh();
    keys_seen_at = 6;
    keys_seen_at2 = 12;
    editor_run("KT.TGF\n8\n", "..{F5}.....{PGDN}.....{ESC}...{ESC}.n", script_keys_tab);
    keys_seen_at2 = 0;
    CHECK(image[19][3] == 250 && blue_in(image, 128, 0, 24, 8) == 0 && blue_in(image, 0, 0, 24, 8) > 20);   /* at the end: the tiles again */
    memcpy(image, keys_seen, sizeof image);
    shot("editor_keys8");
    CHECK(blue_in(keys_seen, 128, 0, 24, 8) > 20 && blue_in(keys_seen, 0, 0, 24, 8) == 0);                  /* KEY is the tab, not TIL */
    CHECK(keys_seen[16 + 1][150] == 255 && keys_seen[16 + 5 * 8 + 1][150] == 255 && keys_seen[16 + 21 * 8 + 1][150] == 255);
    CHECK(keys_seen[16 + 18 * 8 + 1][310] == 255 && keys_seen[16 + 22 * 8 + 1][310] == 248 && keys_seen[16 + 1 * 8 + 1][150] == 248);
    CHECK(keys_seen[16 + 25 * 8 + 1][310] == 248);
    CHECK(keys_seen[115][120] == 248);                                                    /* no drawing (past the end of "B BOX   K PICK") */
    CHECK(keys_seen2[16 + 1][150] == 255 && keys_seen2[16 + 8 * 8 + 1][150] == 255 && keys_seen2[16 + 14 * 8 + 1][150] == 255);
    CHECK(keys_seen2[16 + 18 * 8 + 1][150] == 255 && keys_seen2[16 + 22 * 8 + 1][150] == 248);   /* the file's, and nothing after its lines */
    CHECK(keys_seen2[16 + 5 * 8 + 1][150] == 248 && keys_seen2[16 + 1][310] == 248);   /* (the second column empty) */

    /* tiles of 16: four pages, ? to come; Page Down, a click, the wheel away, Page Down: the second, third, second, third (headings at rows 0,
     * 3 and 8, not 5 as on the first and fourth); F2: the sprites */
    fresh();
    keys_seen_at = 18;
    editor_run("KT16.TGF\n16\n", "..?..{PGDN}........{PGDN}.........{F2}...{ESC}.n", script_keys_tab16);
    CHECK(image[19][3] == 250 && blue_in(image, 64, 0, 48, 16) > 40 && blue_in(image, 256, 0, 16, 16) == 0);  /* the sprites */
    memcpy(image, keys_seen, sizeof image);
    shot("editor_keys16");
    CHECK(blue_in(keys_seen, 256, 0, 16, 16) > 40 && blue_in(keys_seen, 192, 0, 48, 16) == 0);   /* the keys tab is "?" */
    CHECK(keys_seen[16 + 1][300] == 255 && keys_seen[16 + 3 * 16 + 1][300] == 255 && keys_seen[16 + 8 * 16 + 1][300] == 255);
    CHECK(keys_seen[16 + 5 * 16 + 1][300] == 248 && keys_seen[16 + 12 * 16 + 1][300] == 248);

    /* from the sprites: the preview (sprite 0 at 144, 16) is hidden on the keys page, and back when Escape goes back to them */
    fresh();
    keys_seen_at = 10;
    editor_run("KS.TGF\n8\n", ".{F2}.....{F5}.....{ESC}...{ESC}.n", script_keys_spr);
    CHECK(image[16][128] == 70 && keys_seen[16][128] == 255 && image[16][144] == 70 && keys_seen[16][144] == 255);   /* (and the group) */

    /* the lines: 19 characters at most, and only those the editor puts in tiles */
    run_check("local f = io.open(\"draw.lua\") local src = f:read(\"a\") f:close()\n"
              "local chars = src:match('local CHARS = \"(.-)\"\\n')\n"
              "local keys = load(\"return \" .. src:match(\"local KEYS = (%b{})\"))()\n"
              "local bad = 0\n"
              "for _, l in ipairs(keys) do\n"
              "  local s = l:gsub(\"^=\", \"\")\n"
              "  if #s > 19 then bad = bad + 1 end\n"
              "  for c in s:gmatch(\".\") do if not chars:find(c, 1, true) then bad = bad + 1 end end\n"
              "end\n"
              "print(\"keys lines \" .. #keys .. \" bad \" .. bad)\n");
    CHECK(printed("keys lines 68 bad 0"));
}

/* tiles of 8: tile 1 drawn at (0, 0) at frame 3; a click on the group of four (at 144, 16) at its bottom left, tile 2, at 6; tile 2 drawn at (7, 7) at 9 */
static void script_group8(int f)
{
    if (f == 1)
        mouse_to(160, 120, 0, 0);
    else if (f == 3)
        mouse_to(PIXEL_AT(8, 0, 0), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 6)
        mouse_to(144 + 3, 24 + 3, PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 9)
        mouse_to(PIXEL_AT(8, 7, 7), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 4 || f == 7 || f == 10)
        mouse_to(mouse_x, mouse_y, 0, 0);
}

/* tiles of 16: tile 6 (Page Down five times) drawn at (0, 0) at frame 10 */
static void script_group16(int f)
{
    if (f == 1)
        mouse_to(160, 120, 0, 0);
    else if (f == 10)
        mouse_to(PIXEL_AT(16, 0, 0), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 11)
        mouse_to(mouse_x, mouse_y, 0, 0);
}

/* The previews of a tile: itself at 128, 16; its group of four (4n to 4n + 3) two by two beside it, 4n and 4n + 1 above 4n + 2 and 4n + 3, a
 * click on one draws it; the tile three by three below them */
static void test_editor_group(void)
{
    fresh();
    editor_run("GROUP.TGF\n8\n", "...........^S.{ESC}", script_group8);
    shot("editor_group8");
    CHECK(image[16][152] == 70 && image[24 + 7][144 + 7] == 70 && image[16][144] == 250);   /* the group: tile 1 top right, 2 bottom left, 0 empty */
    CHECK(image[16 + 7][128 + 7] == 70);                                                     /* tile 2 itself */
    CHECK(image[40 + 7][128 + 7] == 70 && image[56 + 7][144 + 7] == 70);                     /* three by three: the first and the last */
    run_check("gfx(8) loadgfx(\"GROUP.TGF\")\n"
              "print(\"group \" .. tilepix(1, 0, 0) .. \" \" .. tilepix(2, 7, 7) .. \" \" .. tilepix(2, 0, 0))\n");
    CHECK(printed("group 70 70 0"));

    fresh();
    editor_run("GROUP16.TGF\n16\n", "..{PGDN}{PGDN}{PGDN}{PGDN}{PGDN}....11^S.{ESC}", script_group16);   /* (1 twice: the flags drawn last) */
    shot("editor_group16");
    CHECK(image[32][160] == 70 && image[16][160] == 250 && image[16][176] == 250);           /* tile 6 bottom left of 4 to 7 */
    CHECK(image[16][128] == 70 && image[64][128] == 70 && image[96][160] == 70);              /* itself; three by three at 128, 64 ... */
    int gap = 0;
    for (int y = 48; y < 64; y++)
        for (int x = 128; x < 192; x++)
            gap += image[y][x] != 248;
    CHECK(gap == 0);                                                                          /* ... with an empty row above it, */
    int letters = 0;
    for (int y = 96; y < 112; y++)
        for (int x = 128; x < 192; x++)
            letters += image[y][x] == 252;
    CHECK(letters == 0);                                                                      /* and no FLAG label (white letters) where it was */
    run_check("gfx(16) loadgfx(\"GROUP16.TGF\")\n"
              "print(\"group16 \" .. tilepix(6, 0, 0))\n");
    CHECK(printed("group16 70"));
}

/* the sprites (F2 at frame 2): sprite 0 drawn at (0, 0) at 4; a click on its group (at 144, 16) bottom right, sprite 3, at 7; sprite 3 drawn at
 * (7, 7) at 10; the screen kept at 12, before F1 (at 13) goes back to the tiles */
static void script_group_spr(int f)
{
    script_keys_tab(f);
    if (f == 4)
        mouse_to(PIXEL_AT(8, 0, 0), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 7)
        mouse_to(152 + 3, 24 + 3, PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 10)
        mouse_to(PIXEL_AT(8, 7, 7), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 5 || f == 8 || f == 11)
        mouse_to(mouse_x, mouse_y, 0, 0);
}

/* The group of four of the sprites: an actor of two by two sprites beside the sprite, a click on one draws it; not there with the tiles */
static void test_editor_group_sprites(void)
{
    fresh();
    keys_seen_at = 12;
    editor_run("GSPR.TGF\n8\n", ".{F2}..........{F1}..^S.{ESC}", script_group_spr);
    CHECK(image[16][144] == 250 && image[16][128] == 250);                                    /* the tiles: their group (tile 0 empty) */
    memcpy(image, keys_seen, sizeof image);
    shot("editor_group_spr");
    CHECK(keys_seen[16][144] == 70 && keys_seen[24 + 7][152 + 7] == 70 && keys_seen[16][152] == 250);   /* sprite 0 top left, 3 bottom right */
    CHECK(keys_seen[16 + 7][128 + 7] == 70 && keys_seen[16][128] == 250);                    /* sprite 3 itself */
    run_check("gfx(8) loadgfx(\"GSPR.TGF\")\n"
              "print(\"gspr \" .. sprpix(0, 0, 0) .. \" \" .. sprpix(3, 7, 7) .. \" \" .. sprpix(3, 0, 0))\n");
    CHECK(printed("gspr 70 70 0"));
}

/* ---- the map tab (F4) ---- */

#define VIEW8(cx, cy) ((cx) * 8 + 3), (16 + (cy) * 8 + 3)     /* the middle of the map view's cell cx, cy, with tiles of 8 */
#define VIEW16(cx, cy) ((cx) * 16 + 3), (16 + (cy) * 16 + 3)

/* How many entries of a layer, as readmap gives it, are `e` (printed by the check) */
#define COUNT_LUA "local function count(L, e) local n = 0 for i = 1, L.w * L.h do if L[i] == e then n = n + 1 end end return n end\n"

/* tile 1 filled with A (70) at 6; on the map, the pen at 2, 3 at 13; a line dragged from 5, 5 to 9, 5 from 18 to 20; after D D S, a click at
 * the view's 0, 0 at 28 */
static void script_map8(int f)
{
    if (f == 1)
        mouse_to(160, 120, 0, 0);
    else if (f == 6)
        mouse_to(PIXEL_AT(8, 3, 3), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 13)
        mouse_to(VIEW8(2, 3), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 18)
        mouse_to(VIEW8(5, 5), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 19)
        mouse_to(VIEW8(9, 5), PLAT_MOUSE_LEFT, 0);
    else if (f == 28)
        mouse_to(VIEW8(0, 0), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);   /* the view scrolled: the map's 2, 1 (a line of one cell) */
    else if (f == 7 || f == 14 || f == 20 || f == 29)
        mouse_to(mouse_x, mouse_y, 0, 0);
    script_keys_tab(f);
}

/* The map: tile A put down with the pen and a line, shown in the view (a line while it is dragged too), saved in its own file beside the graphics */
static void test_editor_map8(void)
{
    fresh();
    keys_seen_at = 20;    /* the line being dragged */
    keys_seen_at2 = 27;   /* put down, and the view scrolled by D D S: 2 across, 1 down */
    editor_run("M1.TGF\n8\n", "..f....{F4}.p....l......dds......^S..{ESC}", script_map8);
    keys_seen_at2 = 0;
    CHECK(shows("Left the editor.") && !shows("without saving"));
    memcpy(image, keys_seen, sizeof image);
    shot("editor_map8_drag");
    memcpy(image, keys_seen2, sizeof image);
    shot("editor_map8");
    CHECK(keys_seen[16 + 5 * 8 + 1][9 * 8 + 1] == 70 && keys_seen[16 + 5 * 8 + 1][10 * 8 + 1] != 70);   /* the line, dragged to 9, 5 (beside the pointer) */
    CHECK(keys_seen[16 + 5 * 8 + 1][6 * 8 + 1] == 70 && keys_seen[16 + 6 * 8 + 1][6 * 8 + 1] != 70);
    CHECK(keys_seen2[16 + 2 * 8 + 1][0 * 8 + 1] == 70 && keys_seen2[16 + 4 * 8 + 1][5 * 8 + 1] == 70);   /* 2, 3 and 7, 5 of the map */
    CHECK(keys_seen2[16 + 4 * 8 + 1][7 * 8 + 1] == 70 && keys_seen2[16 + 4 * 8 + 1][8 * 8 + 1] != 70);   /* the line's end, 9, 5 */
    CHECK(keys_seen2[16 + 2][2] == 250 || keys_seen2[16 + 2][2] == 251);                                /* an empty cell: the checks */
    CHECK(keys_seen2[16 + 4][200 + 4] == 70);                                                          /* tile 1 in the sheet */
    CHECK(blue_in(keys_seen2, 96, 0, 24, 8) > 20 && blue_in(keys_seen2, 0, 0, 24, 8) == 0);           /* MAP is the tab */
    run_check("gfx(8) loadgfx(\"M1.TGF\")\n" COUNT_LUA
              "local m, size = readmap(\"M1.MAP\")\nlocal L = m[1]\n"
              "print(\"map8 \" .. L.w .. \" \" .. L.h .. \" \" .. tostring(L.wrap) .. \" \" .. size .. \" \" .. L[3 * 64 + 2 + 1] .. \" \" .. L[5 * 64 + 5 + 1] .. \" \" .. L[5 * 64 + 9 + 1] .. \" \" .. L[64 + 2 + 1] .. \" \" .. count(L, 0) .. \" \" .. tostring(m[2]))\n"
              "print(\"tile1 \" .. tilepix(1, 0, 0) .. \" \" .. tilepix(1, 7, 7))\n");
    CHECK(printed("map8 64 32 false 8 1 1 1 1 2041 nil") && printed("tile1 70 70"));   /* 64 * 32 - 7 */
}

/* tile 1 filled at 6; the pen (A flipped across) at 1, 1 at 14; on the new layer 2, at 3, 3 at 22 (flipped) and 4, 3 at 27 (not, and undone);
 * on layer 1 again, a fill with the right button (tile B, 1) at 5, 10 at 46; tile A picked up at 1, 1 at 51; then layer 3 made, and taken
 * away (its size typed as 0) */
static void script_map_layers(int f)
{
    if (f == 1)
        mouse_to(160, 120, 0, 0);
    else if (f == 6)
        mouse_to(PIXEL_AT(8, 3, 3), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 14 || f == 51)
        mouse_to(VIEW8(1, 1), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 22)
        mouse_to(VIEW8(3, 3), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 27)
        mouse_to(VIEW8(4, 3), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 46)
        mouse_to(VIEW8(5, 10), PLAT_MOUSE_RIGHT, PLAT_MOUSE_RIGHT);
    else if (f == 7 || f == 15 || f == 23 || f == 28 || f == 47 || f == 52)
        mouse_to(mouse_x, mouse_y, 0, 0);
    script_keys_tab(f);
}

/* Layers (2 made with Y, shown over layer 1; 3 made and taken away), flips, undo, a size typed (10x5), wrapping, tile B, the fill and the pick */
static void test_editor_map_layers(void)
{
    fresh();
    keys_seen_at = 21;   /* on layer 2, before anything is on it */
    editor_run("M2.TGF\n8\n", "..f....{F4}.xp....2.y.....x....z.n10x5{CR}.m.1.]f....k....3.y.n0{CR}.^S..{ESC}", script_map_layers);
    CHECK(shows("Left the editor.") && !shows("without saving"));
    shot("editor_map_layers");
    CHECK(keys_seen[16 + 1 * 8 + 1][1 * 8 + 1] == 70);                                        /* layer 1's tile behind layer 2 (beside the pointer) */
    CHECK(keys_seen[16 + 5 * 8 + 2][5 * 8 + 2] == 250 || keys_seen[16 + 5 * 8 + 2][5 * 8 + 2] == 251);
    CHECK(blue_in(image, 208, 160, 8, 8) > 20 && blue_in(image, 24, 208, 8, 8) > 20);       /* K, and X below the view (the flip picked up) */
    CHECK(blue_in(image, 40, 208, 8, 8) == 0);                                                /* (not Y) */
    CHECK(blue_in(image, 192, 176, 8, 8) > 20 && blue_in(image, 208, 176, 8, 8) == 0 && image[176][208] == 249 && image[176][224] == 248);   /* layer 1; 2 there; 3 not */
    CHECK(image[208 + 4][4] == 70 && image[208 + 4][8 + 4] == 70);                            /* A and B in the line below the view */
    run_check(COUNT_LUA "local m = readmap(\"M2.MAP\")\nlocal L1, L2 = m[1], m[2]\n"
              "print(\"one \" .. L1.w .. \" \" .. L1.h .. \" \" .. tostring(L1.wrap) .. \" \" .. L1[64 + 1 + 1] .. \" \" .. L1[1] .. \" \" .. count(L1, 1))\n"
              "print(\"two \" .. L2.w .. \" \" .. L2.h .. \" \" .. tostring(L2.wrap) .. \" \" .. L2[3 * 10 + 3 + 1] .. \" \" .. L2[3 * 10 + 4 + 1] .. \" \" .. count(L2, 0))\n"
              "print(\"three \" .. tostring(m[3]))\n");
    CHECK(printed("one 64 32 false 1025 1 2047") && printed("two 10 5 true 1025 0 49") && printed("three nil"));
}

/* tiles of 16: tile 1 filled at 6; a click on the MAP tab at 8; the pen at 2, 2 at 13; after Ctrl+O and other.map, the pen at 0, 0 at 32 */
static void script_map16(int f)
{
    if (f == 1)
        mouse_to(160, 120, 0, 0);
    else if (f == 6)
        mouse_to(PIXEL_AT(16, 3, 3), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 8)
        mouse_to(12 * 16 + 8, 8, PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 13)
        mouse_to(VIEW16(2, 2), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 32)
        mouse_to(VIEW16(0, 0), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 7 || f == 9 || f == 14 || f == 33)
        mouse_to(mouse_x, mouse_y, 0, 0);
    script_keys_tab(f);
}

static int red_in(const uint8_t (*im)[TG_WIDTH], int x0, int y0, int w, int h)
{
    int n = 0;
    for (int y = y0; y < y0 + h; y++)
        for (int x = x0; x < x0 + w; x++)
            n += im[y][x] == 254;
    return n;
}

/* Tiles of 16: the tabs end with "?", the number on red while something is not saved; Ctrl+O opens another map, its name typed */
static void test_editor_map16(void)
{
    fresh();
    keys_seen_at = 16;   /* painted, not saved */
    editor_run("M16.TGF\n16\n", "..f......p.....^S..^Oother{DOT}map{CR}.....^S..{ESC}", script_map16);   /* (the tab clicked, not F4) */
    CHECK(shows("Left the editor.") && !shows("without saving"));
    shot("editor_map16_end");
    memcpy(image, keys_seen, sizeof image);
    shot("editor_map16");
    CHECK(keys_seen[16 + 2 * 16 + 1][2 * 16 + 1] == 70 && keys_seen[16 + 3 * 16 + 1][3 * 16 + 1] != 70);   /* (beside the pointer) */
    CHECK(blue_in(keys_seen, 192, 0, 48, 16) > 40 && blue_in(keys_seen, 256, 0, 16, 16) == 0 && red_in(keys_seen, 272, 0, 48, 16) > 100);
    run_check(COUNT_LUA "local m, size = readmap(\"M16.MAP\")\nlocal o = readmap(\"other.map\")\n"
              "print(\"m16 \" .. m[1].w .. \" \" .. m[1].h .. \" \" .. size .. \" \" .. m[1][2 * 32 + 2 + 1] .. \" \" .. count(m[1], 0))\n"
              "print(\"other \" .. o[1][1] .. \" \" .. o[1][2 * 32 + 2 + 1] .. \" \" .. count(o[1], 0))\n");
    CHECK(printed("m16 32 16 16 1 511") && printed("other 1 0 511"));
}

static void script_map_leave(int f)
{
    if (f == 1)
        mouse_to(160, 120, 0, 0);
    else if (f == 11)
        mouse_to(VIEW8(0, 0), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 12)
        mouse_to(mouse_x, mouse_y, 0, 0);
}

/* The graphics saved, then the map changed: Escape asks; Y saves the map, N leaves without (and no map file) */
static void test_editor_map_leave(void)
{
    fresh();
    editor_run("LV.TGF\n8\n", "..^S..{F4}.p.....{ESC}.n", script_map_leave);
    CHECK(shows("Left the editor without saving."));
    fs_stat_t st;
    CHECK(fs_stat("/sd/LV.MAP", &st) == FS_ENOENT && fs_stat("/sd/LV.TGF", &st) == 0);
    fresh();
    editor_run("LV.TGF\n8\n", "..^S..{F4}.p.....{ESC}.y", script_map_leave);
    CHECK(shows("Left the editor.") && !shows("without saving"));
    run_check("print(\"lv \" .. readmap(\"LV.MAP\")[1][1])\n");
    CHECK(printed("lv 1"));
}

static int colour_in(const uint8_t (*im)[TG_WIDTH], int c, int x0, int y0, int w, int h)
{
    int n = 0;
    for (int y = y0; y < y0 + h; y++)
        for (int x = x0; x < x0 + w; x++)
            n += im[y][x] == c;
    return n;
}

/* tile 1 filled at 6; on the map, a box of it dragged from 2, 2 to 4, 3 (12 to 14); the pen with A flipped across at 5, 2 (17), and not at 20, 3
 * (20); C dragged from 2, 2 to 5, 3 (23 to 25); the copy moved to 10, 10 (26) and pasted there (28); flipped across (X at 30), pasted with the
 * right button at 20, 2 (32) and the left at 20, 6 (34); 2, 3 to 3, 3 cut with the right button (C at 37, 38 to 40) and pasted at 0, 12 (42) and
 * 0, 14 (45), that undone (Z at 47); then on the tiles (F1), tile 2, the pen dragged from 1, 1 to 3, 3 (54 to 56) */
static void script_map_copy(int f)
{
    if (f == 1)
        mouse_to(160, 120, 0, 0);
    else if (f == 6)
        mouse_to(PIXEL_AT(8, 3, 3), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 12 || f == 23)
        mouse_to(VIEW8(2, 2), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 13)
        mouse_to(VIEW8(4, 3), PLAT_MOUSE_LEFT, 0);
    else if (f == 17)
        mouse_to(VIEW8(5, 2), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 20)
        mouse_to(VIEW8(20, 3), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 24)
        mouse_to(VIEW8(5, 3), PLAT_MOUSE_LEFT, 0);
    else if (f == 26)
        mouse_to(VIEW8(10, 10), 0, 0);
    else if (f == 28)
        mouse_to(VIEW8(10, 10), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 32)
        mouse_to(VIEW8(20, 2), PLAT_MOUSE_RIGHT, PLAT_MOUSE_RIGHT);
    else if (f == 34)
        mouse_to(VIEW8(20, 6), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 38)
        mouse_to(VIEW8(2, 3), PLAT_MOUSE_RIGHT, PLAT_MOUSE_RIGHT);
    else if (f == 39)
        mouse_to(VIEW8(3, 3), PLAT_MOUSE_RIGHT, 0);
    else if (f == 42)
        mouse_to(VIEW8(0, 12), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 45)
        mouse_to(VIEW8(0, 14), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 54)
        mouse_to(PIXEL_AT(8, 1, 1), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 55)
        mouse_to(PIXEL_AT(8, 3, 3), PLAT_MOUSE_LEFT, 0);
    else if (f == 7 || f == 14 || f == 18 || f == 21 || f == 25 || f == 29 || f == 33 || f == 35 || f == 40 || f == 43 || f == 46 || f == 56)
        mouse_to(mouse_x, mouse_y, 0, 0);
    script_keys_tab(f);
}

/* A layer of 3 x 3 (typed); V with nothing copied (12: the pen stays); tile 1 put at 2, 2 (13); X clicked below the view (15); C dragged with
 * the right button from 1, 1 to 5, 5 (18 to 20): what is in the layer, 2 x 2, cut, and that undone (Z at 21); the copy pasted at 0, 0 (22);
 * then the keys tab (? at 25) and the mouse moved over where the view was (27) */
static void script_map_copy_small(int f)
{
    if (f == 1)
        mouse_to(160, 120, 0, 0);
    else if (f == 13)
        mouse_to(VIEW8(2, 2), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 15)
        mouse_to(3 * 8 + 3, 208 + 3, PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 18)
        mouse_to(VIEW8(1, 1), PLAT_MOUSE_RIGHT, PLAT_MOUSE_RIGHT);
    else if (f == 19)
        mouse_to(VIEW8(5, 5), PLAT_MOUSE_RIGHT, 0);
    else if (f == 22)
        mouse_to(VIEW8(0, 0), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 27)
        mouse_to(VIEW8(5, 5), 0, 0);
    else if (f == 14 || f == 16 || f == 20 || f == 23)
        mouse_to(mouse_x, mouse_y, 0, 0);
    script_keys_tab(f);
}

/* Copy and paste on the map, with the mouse: the cells being copied marked, the copy following the pointer, flipped, pasted with the right button
 * (its tile 0 leaves what is there), cut, undone; on the tiles the tool is the pen again (not the map's C or V) */
static void test_editor_map_copy(void)
{
    fresh();
    keys_seen_at = 25;    /* C dragged over 2, 2 to 5, 3 */
    keys_seen_at2 = 28;   /* the copy at the pointer, 10, 10 */
    editor_run("MC.TGF\n8\n", "..f....{F4}.b....xp..x..c.......x......c.........z.^S.{F1}{DOT}....^S..{ESC}", script_map_copy);
    keys_seen_at2 = 0;
    CHECK(shows("Left the editor.") && !shows("without saving"));
    shot("editor_map_copy");
    memcpy(image, keys_seen, sizeof image);
    shot("editor_map_copy_mark");
    memcpy(image, keys_seen2, sizeof image);
    shot("editor_map_copy_paste");
    CHECK(colour_in(keys_seen, 253, 24, 32, 8, 8) == 16 && colour_in(keys_seen, 253, 48, 32, 8, 8) == 0);   /* 3, 2 marked (yellow lines); 6, 2 not */
    CHECK(colour_in(keys_seen, 253, 24, 48, 8, 8) == 0 && colour_in(keys_seen, 70, 24, 32, 8, 8) == 48);    /* nor 3, 4; tile 1 under the lines */
    CHECK(blue_in(keys_seen, 224, 160, 8, 8) > 20 && blue_in(keys_seen2, 240, 160, 8, 8) > 20 && blue_in(keys_seen2, 224, 160, 8, 8) == 0);   /* C, then V */
    CHECK(colour_in(keys_seen2, 70, 96, 96, 8, 8) == 48 && colour_in(keys_seen2, 253, 96, 96, 8, 8) == 16);   /* the copy at 12, 10, marked */
    CHECK(colour_in(keys_seen2, 70, 104, 104, 8, 8) == 0 && colour_in(keys_seen2, 253, 104, 104, 8, 8) == 16);   /* its tile 0 at 13, 11 */
    CHECK(colour_in(keys_seen2, 253, 112, 96, 8, 8) == 0 && colour_in(keys_seen2, 70, 112, 96, 8, 8) == 0);     /* 14, 10: past it */
    CHECK(colour_in(keys_seen2, 253, 24, 32, 8, 8) == 0);                                                         /* 3, 2 no longer marked */
    run_check("gfx(8) loadgfx(\"MC.TGF\")\n" COUNT_LUA
              "local L = readmap(\"MC.MAP\")[1]\n"
              "local function e(x, y) return \" \" .. L[y * L.w + x + 1] end\n"
              "print(\"cp\" .. e(2, 2) .. e(2, 3) .. e(4, 3) .. e(5, 2) .. e(13, 10) .. e(13, 11) .. e(10, 11) .. \" \" .. count(L, 0))\n"
              "print(\"right\" .. e(20, 2) .. e(21, 2) .. e(20, 3) .. e(23, 3) .. e(20, 4))\n"
              "print(\"left\" .. e(20, 6) .. e(21, 6) .. e(20, 7) .. e(21, 7))\n"
              "print(\"cut\" .. e(0, 12) .. e(1, 12) .. e(2, 12) .. e(0, 14))\n"
              "print(\"pen \" .. tilepix(2, 1, 1) .. \" \" .. tilepix(2, 2, 2) .. \" \" .. tilepix(2, 3, 1) .. \" \" .. tilepix(2, 1, 3))\n");
    CHECK(printed("cp 1 0 1 1025 1025 0 1 2019"));   /* 64 * 32 - 29 */
    CHECK(printed("right 1 1025 1 1025 0"));
    CHECK(printed("left 1 1025 0 1025"));             /* (the blank tile 0 not flipped) */
    CHECK(printed("cut 1 1 0 0"));
    CHECK(printed("pen 70 70 0 0"));                 /* a line, not a rectangle */

    /* a copy of no more than is in the layer; a cut undone; the copy does not follow the pointer over the keys tab */
    fresh();
    keys_seen_at = 29;
    editor_run("MS.TGF\n8\n", "..{F4}.n3x3{CR}.pv...c....z...?.....{ESC}.^S.{ESC}", script_map_copy_small);
    CHECK(shows("Left the editor.") && !shows("without saving"));
    CHECK(blue_in(image, 24, 208, 8, 8) > 20 && blue_in(image, 40, 208, 8, 8) == 0);                  /* X clicked: A flipped across */
    CHECK(blue_in(keys_seen, 128, 0, 24, 8) > 20 && colour_in(keys_seen, 253, 0, 16, 192, 192) == 0);   /* the keys, no yellow lines */
    run_check(COUNT_LUA "local L = readmap(\"MS.MAP\")[1]\n"
              "print(\"small \" .. L.w .. \" \" .. L.h .. \" \" .. L[1 * 3 + 1 + 1] .. \" \" .. L[2 * 3 + 2 + 1] .. \" \" .. L[1] .. \" \" .. count(L, 1))\n");
    CHECK(printed("small 3 3 1 1 0 2"));
}

/* tiles of 16, the pointer at 160, 120 (the view's 10, 6) */
static void script_map_copy_keys(int f)
{
    if (f == 1)
        mouse_to(160, 120, 0, 0);
    else if (f == 6)
        mouse_to(PIXEL_AT(16, 3, 3), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    else if (f == 7)
        mouse_to(160, 120, 0, 0);
    script_keys_tab(f);
}

/* Copy and paste from the keys, with tiles of 16: a box of tile 1 from 10, 6 to 11, 7 (space at each end); C, space at 11, 7, the pointer to
 * 10, 6 (the cells marked as it goes), space; the copy follows the pointer two cells left, and space pastes it there. Then C with one end
 * (P before the other: nothing marked), and V with the pointer taken off the view (the copy not shown) */
static void test_editor_map_copy_keys(void)
{
    fresh();
    keys_seen_at = 22;    /* the four cells marked */
    keys_seen_at2 = 27;   /* the copy at 8, 6 */
    editor_run("MK.TGF\n16\n", "..f......{F4}.b {RIGHT}{DOWN} c {LEFT}{UP}.. {LEFT}{LEFT}.. c pv{RIGHT}{RIGHT}{RIGHT}{RIGHT}.^S..{ESC}",
               script_map_copy_keys);
    keys_seen_at2 = 0;
    CHECK(shows("Left the editor.") && !shows("without saving"));
    shot("editor_map_copy_keys_end");
    CHECK(colour_in(image, 252, 48, 208, 16, 16) > 10 && blue_in(image, 48, 208, 16, 16) == 0);   /* X below the view, A not flipped */
    CHECK(colour_in(image, 253, 0, 16, 192, 192) == 0 && image[16 + 6 * 16 + 4][8 * 16 + 12] == 70);   /* at the end nothing marked; 8, 6 pasted */
    memcpy(image, keys_seen, sizeof image);
    shot("editor_map_copy_keys");
    CHECK(colour_in(keys_seen, 253, 176, 128, 16, 16) == 64 && colour_in(keys_seen, 253, 176, 144, 16, 16) == 0);   /* 11, 7 marked; 11, 8 not */
    CHECK(colour_in(keys_seen, 253, 144, 112, 16, 16) == 0 && colour_in(keys_seen, 253, 176, 112, 16, 16) == 64);   /* nor 9, 6; 11, 6 is */
    CHECK(colour_in(keys_seen2, 70, 144, 128, 16, 16) == 192 && colour_in(keys_seen2, 253, 144, 128, 16, 16) == 64);   /* the copy at 9, 7 */
    CHECK(colour_in(keys_seen2, 253, 112, 112, 16, 16) == 0);                                                          /* not at 7, 6 */
    run_check(COUNT_LUA "local L = readmap(\"MK.MAP\")[1]\n"
              "local function e(x, y) return \" \" .. L[y * L.w + x + 1] end\n"
              "print(\"keys\" .. e(8, 6) .. e(9, 6) .. e(8, 7) .. e(9, 7) .. e(10, 6) .. e(11, 7) .. e(7, 6) .. \" \" .. count(L, 1))\n");
    CHECK(printed("keys 1 1 1 1 1 1 0 8"));
}

static size_t before_fill;   /* Lua's memory just before the fill, its garbage collected */
static void script_map_fill(int f)
{
    if (f == 1)
        mouse_to(160, 120, 0, 0);
    else if (f == 6) {
        tl_env_collect(&env);
        lua_peak = before_fill = lua_bytes;
        mouse_to(VIEW8(5, 5), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);
    } else if (f == 7)
        mouse_to(mouse_x, mouse_y, 0, 0);
}

/* The fill of a whole empty layer (64 x 32) lists each cell once: Lua's memory rises about 73 KB while it fills and saves (its list, the undo
 * step); listing every neighbour of each cell and looking at it later made it rise 289 KB (a list of 4726 cells, 256 KB with 64-bit pointers) */
static void test_editor_map_fill(void)
{
    fresh();
    editor_run("MF.TGF\n8\n", "..{F4}.f.....^S..{ESC}", script_map_fill);
    CHECK(lua_peak - before_fill < 150 * 1024);
    CHECK(shows("Left the editor.") && !shows("without saving"));
    run_check(COUNT_LUA "local L = readmap(\"MF.MAP\")[1]\nprint(\"fill \" .. count(L, 1))\n");
    CHECK(printed("fill 2048"));
}

/* platgfx.lua's graphics opened in the editor, the map looked at, saved and left: the editor puts its letters into the file's empty tiles (the
 * same as the game's font() makes), and the game plays and looks the same with the file it saved */
static void test_editor_platgfx(void)
{
    fresh();
    CHECK(put_data("/sd/PLATFORM.TGF", platform_tgf, platform_tgf_len) > 0 && put_data("/sd/PLATFORM.MAP", platform_map, platform_map_len) > 0);
    editor_run("PLATFORM.TGF\n", "..{F4}...^S..{ESC}", NULL);
    CHECK(shows("Left the editor.") && !shows("without saving"));
    static uint8_t saved[sizeof platform_tgf];
    const long n = file_bytes("/sd/PLATFORM.TGF", saved, sizeof saved);
    CHECK(n > (long)platform_tgf_len && n < (long)sizeof saved);   /* with the letters */
    static uint8_t made[sizeof platform_tgf];
    const size_t made_len = platform_tgf_len;
    memcpy(made, platform_tgf, made_len);
    memcpy(platform_tgf, saved, (size_t)n);
    platform_tgf_len = (size_t)n;
    platform_program = "platgfx.lua";
    run_platform("jump", -1, 0, NULL);
    CHECK(printed("win 884: coins 19 score 1390 lives 3 x 467976 y 45056 cam 1600 sum 261aca78") && pixels('Y') > 200);
    CHECK(image[100][247] == 'm' && image[39][240] == 'P');           /* the flag pole */
    static uint8_t before[TG_HEIGHT][TG_WIDTH];
    run_platform("jump", 0, 0, NULL);
    memcpy(before, image, sizeof image);
    memcpy(platform_tgf, made, made_len);                             /* the file as it is in examples/, for the same picture */
    platform_tgf_len = made_len;
    run_platform("jump", 0, 0, NULL);
    CHECK(!memcmp(before, image, sizeof image) && pixels(252) > 100);
}

/* platgfx.lua as a cartridge: main.lua (the program, with the bot) and its two files in one zip archive, run with RUN platform.zip */
static void test_platgfx_cartridge(void)
{
    static char main_lua[65536];
    const int n = snprintf(main_lua, sizeof main_lua, platform_bot, "jump", -1, 0);
    snprintf(main_lua + n, sizeof main_lua - (size_t)n, "%s\nprint(ended)\n", read_example("platgfx.lua"));
    static const char *const names[] = {"main.lua", "platform.tgf", "platform.map"};
    const char *texts[] = {main_lua, (const char *)platform_tgf, (const char *)platform_map};
    const size_t lens[] = {strlen(main_lua), platform_tgf_len, platform_map_len};
    static uint8_t z[200000];
    fresh();
    CHECK(put_data("/sd/platform.zip", z, zip_of(z, 3, names, texts, lens)) > 0);
    type("CLS\nRUN platform.zip\n");
    CHECK(go() == -1 && !shows("Error"));
    CHECK(printed("win 884: coins 19 score 1390 lives 3 x 467976 y 45056 cam 1600 sum 261aca78"));
    type("UNMOUNT\n");
    CHECK(go() == -1);
}

/* examples/platmake.lua makes the two files platgfx.lua uses, exactly as they are in examples/ */
static void test_platmake(void)
{
    seed_count = 0;
    run_program(read_example("platmake.lua"));
    CHECK(printed("platform.tgf and platform.map made: tiles 1 to 119") && !shows("Error"));
    static uint8_t made[sizeof platform_tgf];
    long n = file_bytes("/sd/platform.tgf", made, sizeof made);
    CHECK(n == (long)platform_tgf_len && !memcmp(made, platform_tgf, platform_tgf_len));
    n = file_bytes("/sd/platform.map", made, sizeof made);
    CHECK(n == (long)platform_map_len && !memcmp(made, platform_map, platform_map_len));
}

static void script_tile0(int f)
{
    if (f == 1)
        mouse_to(160, 120, 0, 0);
    else if (f == 8)
        mouse_to(PIXEL_AT(8, 2, 3), PLAT_MOUSE_LEFT, PLAT_MOUSE_LEFT);   /* the fill, with colour A (70): all of tile 0 */
    else if (f == 9)
        mouse_to(mouse_x, mouse_y, 0, 0);
    else if (f == 12)
        mouse_to(300, 200, 0, 0);                                        /* the pointer away from the drawing */
}

/* Tile 0 drawn on shows only where the editor puts it (the sheet, the previews), not everywhere: the pointer's layer has no edge on the screen */
static void test_editor_tile0(void)
{
    fresh();
    editor_run("ZERO.TGF\n8\n", "..,.f..........^S.{ESC}", script_tile0);
    shot("editor_tile0");
    int outside = 0;
    for (int y = 0; y < TG_HEIGHT; y++)
        for (int x = 0; x < TG_WIDTH; x++)
            outside += (x >= 128 || y < 16 || y >= 144) && image[y][x] == 70;
    CHECK(outside > 600 && outside < 2000);   /* the sheet's tile 0, the 1:1 and its 3 by 3 and group, colour A: about 1000 pixels */
    CHECK(image[16 + 3 * 16 + 8][2 * 16 + 8] == 70 && image[236][4] != 70 && image[4][316] != 70);
    CHECK(image[200][300] == 248 && image[202][301] == 252 && image[204][303] == 252 && image[204][304] == 248);   /* the arrow's tip at the pointer */
    run_check("gfx(8) loadgfx(\"ZERO.TGF\")\n"
              "print(\"zero \" .. tilepix(0, 0, 0) .. \" \" .. tilepix(0, 7, 7) .. \" \" .. tilepix(1, 0, 0))\n");
    CHECK(printed("zero 70 70 0"));
}

static void test_editor(void)
{
    test_editor_map8();
    test_editor_map_layers();
    test_editor_map16();
    test_editor_map_leave();
    test_editor_map_copy();
    test_editor_map_copy_keys();
    test_editor_map_fill();
    test_editor_platgfx();
    test_platgfx_cartridge();
    test_platmake();
    test_editor_tile0();
    test_editor_group_sprites();
    test_editor_group();
    test_editor_keys_tab();
    test_editor_new8();
    test_editor_back();
    test_editor_two_buttons();
    test_editor_big16();
    test_editor_anim();
    test_editor_leave();
    test_editor_full_file();
    test_editor_keys();
    test_editor_slope();
}

/* What Lua no longer uses goes back when something else needs the memory: after an error (a failed program leaves what it built), before HEAP and
 * the editor, and when a machine whose game memory shares a pool with Lua (the board) has it collect from its alloc hook */
static void test_garbage(void)
{
    static const char big[] = "local t = {}\nfor i = 1, 20000 do t[i] = {i} end\nerror(\"too big\")\n";
    static const char junk[] = "junk = {}\nfor i = 1, 20000 do junk[i] = {i} end\njunk = nil\n";
    fresh();
    CHECK(put_file("/sd/big.lua", big) > 0 && put_file("/sd/junk.lua", junk) > 0);
    type("x = 1\n");
    CHECK(go() == -1);
    const size_t base = lua_bytes;
    type("dofile(\"big.lua\")\n");
    CHECK(go() == -1 && shows("too big") && lua_bytes < base + 64 * 1024);

    fresh();
    CHECK(put_file("/sd/junk.lua", junk) > 0);
    type("dofile(\"junk.lua\")\n");
    CHECK(go() == -1 && lua_bytes > 500 * 1024);   /* (the garbage is still there: nothing has made the collector run) */
    shared_limit = lua_bytes;                      /* full, unless the garbage goes */
    shared_collect = 0;                            /* a hook that does not collect: the environment does not do it for it (that is the machine's choice) */
    type("gfx(8)\n");
    CHECK(go() == -1 && shows("not enough memory for the graphics") && env.game == NULL);
    shared_limit = 0;
    type("dofile(\"junk.lua\")\n");               /* (the error collected the garbage: make it again) */
    CHECK(go() == -1 && lua_bytes > 500 * 1024);
    shared_limit = lua_bytes;
    shared_collect = 1;                            /* the devkit's: Lua collects, from inside gfx(), and the graphics fit */
    type("gfx(8)\nprint(\"drawn\")\n");
    CHECK(go() == -1 && printed("drawn") && env.game != NULL && lua_bytes < 200 * 1024);
    shared_limit = 0;
    shared_collect = 0;
    CHECK(freed_by_new());

    /* HEAP collects first, so what it says is free is free */
    fresh();
    CHECK(put_file("/sd/junk.lua", junk) > 0);
    type("dofile(\"junk.lua\")\n");
    CHECK(go() == -1 && lua_bytes > 500 * 1024);
    type("HEAP\n");
    CHECK(go() == -1 && lua_bytes < 200 * 1024);

    /* the editor, which on the board takes its memory from the same pool, starts with the garbage gone */
    fresh();
    CHECK(put_file("/sd/junk.lua", junk) > 0);
    type("dofile(\"junk.lua\")\n");
    CHECK(go() == -1 && lua_bytes > 500 * 1024);
    type("EDIT junk.lua\n");
    CHECK(go() == TL_EXIT_EDIT && lua_bytes < 200 * 1024);
}

int main(void)
{
    test_basics();
    test_programs();
    test_files();
    test_info_commands();
    test_editing_keys();
    test_input_and_break();
    test_edit_and_exit();
    test_gaps();
    test_game();
    test_sound();
    test_garbage();
    test_archives();
    test_tgf_files();
    test_readmap_writemap();
    test_keys_and_mouse();
    test_example_paint();
    test_editor();
    printf("all %d checks passed\n", checks);
    return 0;
}
