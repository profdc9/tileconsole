/* SPDX-License-Identifier: MIT */
#include "plat_sdl.h"

#include <SDL2/SDL.h>
#include <stdio.h>
#include <string.h>

#include "mouse_acc.h"
#include "platform.h"
#include "tilegfx.h"

static SDL_Window *window;
static SDL_Renderer *renderer;
static SDL_Texture *texture;
static tg_t pending, shown;
static tg_text_t pending_text, shown_text;   /* a text screen is copied along with the frame, as on the board */
static bool have_state;

static uint32_t frame_no;
static uint64_t next_frame, frame_ticks, start_ticks;
static bool quit;

static plat_buttons_t held[PLAT_MAX_PLAYERS], pressed[PLAT_MAX_PLAYERS], released[PLAT_MAX_PLAYERS];
static plat_buttons_t key_state[PLAT_MAX_PLAYERS];   /* kept up to date by the key events */

#define CHAR_QUEUE 64
static int16_t char_queue[CHAR_QUEUE];                 /* typed characters, for plat_getchar */
static unsigned char_head, char_count;
static plat_key_event_t key_events[CHAR_QUEUE];        /* key presses with their modifiers, for plat_getkey */
static unsigned event_head, event_count;
static SDL_GameController *pad[PLAT_MAX_PLAYERS];     /* the first two controllers are players 0 and 1 */
static uint32_t pad_opened[PLAT_MAX_PLAYERS];          /* SDL_GetTicks() when each was opened */
/* A controller is not read for this long after it is opened. Until its first report SDL has every axis at -32768 (a pad just plugged in on
 * Linux), which would be up and left pressed. */
#define PAD_SETTLE_MS 250
static mouse_acc_t mouse;

static uint16_t framebuffer[TG_WIDTH * TG_HEIGHT];          /* the last tile mode frame, one pixel per source pixel */
static uint16_t display[TG_DISPLAY_WIDTH * TG_DISPLAY_HEIGHT];   /* the last frame in either mode, as shown */

static SDL_AudioDeviceID audio_dev;
static plat_audio_fn audio_fn;
static void *audio_user;

plat_buttons_t plat_sdl_button_for_key(SDL_Keycode key)
{
    switch (key) {
    case SDLK_UP:     return PLAT_BTN_UP;
    case SDLK_DOWN:   return PLAT_BTN_DOWN;
    case SDLK_LEFT:   return PLAT_BTN_LEFT;
    case SDLK_RIGHT:  return PLAT_BTN_RIGHT;
    case SDLK_z:      return PLAT_BTN_B;   /* Z and X sit like the pad's right and lower face buttons */
    case SDLK_x:      return PLAT_BTN_A;
    case SDLK_a:      return PLAT_BTN_X;
    case SDLK_s:      return PLAT_BTN_Y;
    case SDLK_RETURN: return PLAT_BTN_START;
    case SDLK_RSHIFT: return PLAT_BTN_SELECT;
    default:          return 0;
    }
}

static void open_controller(int device_index)
{
    if (!SDL_IsGameController(device_index))
        return;
    SDL_GameController *c = SDL_GameControllerOpen(device_index);
    if (!c)
        return;
    for (int p = 0; p < PLAT_MAX_PLAYERS; p++) {
        if (pad[p] == c)
            return;   /* already have it */
    }
    for (int p = 0; p < PLAT_MAX_PLAYERS; p++)
        if (!pad[p]) {
            pad[p] = c;
            pad_opened[p] = SDL_GetTicks();
            return;
        }
    SDL_GameControllerClose(c);   /* more than two: not used */
}

static void close_controller(SDL_JoystickID instance)
{
    for (int p = 0; p < PLAT_MAX_PLAYERS; p++)
        if (pad[p] && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pad[p])) == instance) {
            SDL_GameControllerClose(pad[p]);
            pad[p] = NULL;
        }
}

/* A controller's state as platform buttons: the D-pad and the left stick (well off centre) are the directions. */
static plat_buttons_t read_controller(SDL_GameController *c)
{
    plat_buttons_t b = 0;
    const int stick = 10000;   /* about 30% of the way over */
    const int ax = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTX), ay = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTY);
    if (SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_DPAD_UP) || ay < -stick) b |= PLAT_BTN_UP;
    if (SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_DPAD_DOWN) || ay > stick) b |= PLAT_BTN_DOWN;
    if (SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_DPAD_LEFT) || ax < -stick) b |= PLAT_BTN_LEFT;
    if (SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_DPAD_RIGHT) || ax > stick) b |= PLAT_BTN_RIGHT;
    if (SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_A)) b |= PLAT_BTN_A;
    if (SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_B)) b |= PLAT_BTN_B;
    if (SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_X)) b |= PLAT_BTN_X;
    if (SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_Y)) b |= PLAT_BTN_Y;
    if (SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_START)) b |= PLAT_BTN_START;
    if (SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_BACK)) b |= PLAT_BTN_SELECT;
    if (SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_LEFTSHOULDER)) b |= PLAT_BTN_L;
    if (SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER)) b |= PLAT_BTN_R;
    return b;
}

static uint8_t sdl_button_bit(Uint8 button)
{
    switch (button) {
    case SDL_BUTTON_LEFT: return PLAT_MOUSE_LEFT;
    case SDL_BUTTON_RIGHT: return PLAT_MOUSE_RIGHT;
    case SDL_BUTTON_MIDDLE: return PLAT_MOUSE_MIDDLE;
    default: return 0;
    }
}

void plat_activity(unsigned what)
{
    (void)what;
}

static int window_scale = 1;

/* The window is this many times the picture (640 x 480), 1 to 4, before plat_init; SDL scales the picture (the logical size is the picture's). */
void plat_sdl_window_scale(int scale)
{
    window_scale = scale < 1 ? 1 : scale > 4 ? 4 : scale;
}

bool plat_init(void)
{
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0)
        return false;
    SDL_InitSubSystem(SDL_INIT_AUDIO);   /* a machine without audio can still run the game */
    /* The controllers count when the window is not the one with the keyboard (SDL ignores them then unless told; the console has no other
     * window to give them to). The environment variable of the same name still has the last word. */
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER);   /* and one without controllers */
    mouse_acc_init(&mouse);
    for (int i = 0; i < SDL_NumJoysticks(); i++)
        open_controller(i);

    window = SDL_CreateWindow("tilegame", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, TG_DISPLAY_WIDTH * window_scale,
                              TG_DISPLAY_HEIGHT * window_scale, 0);
    if (!window)
        return false;
    renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_PRESENTVSYNC);
    if (!renderer)
        renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
    if (!renderer)
        return false;
    SDL_RenderSetLogicalSize(renderer, TG_DISPLAY_WIDTH, TG_DISPLAY_HEIGHT);
    texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB565, SDL_TEXTUREACCESS_STREAMING, TG_DISPLAY_WIDTH, TG_DISPLAY_HEIGHT);
    if (!texture)
        return false;

    frame_ticks = SDL_GetPerformanceFrequency() / PLAT_FPS;
    start_ticks = SDL_GetPerformanceCounter();
    next_frame = start_ticks + frame_ticks;
    tg_init(&pending);
    shown = pending;
    return true;
}

void plat_shutdown(void)
{
    for (int p = 0; p < PLAT_MAX_PLAYERS; p++)
        if (pad[p])
            SDL_GameControllerClose(pad[p]);
    memset(pad, 0, sizeof pad);
    if (audio_dev)
        SDL_CloseAudioDevice(audio_dev);
    audio_dev = 0;
    if (texture)
        SDL_DestroyTexture(texture);
    if (renderer)
        SDL_DestroyRenderer(renderer);
    if (window)
        SDL_DestroyWindow(window);
    texture = NULL;
    renderer = NULL;
    window = NULL;
    SDL_Quit();
}

void plat_present(const tg_t *g)
{
    pending = *g;
    if (g->mode == TG_MODE_TEXT && g->text) {   /* the text screen is a snapshot too: the caller may change it at once */
        pending_text = *g->text;
        pending.text = &pending_text;
    }
    have_state = true;
}

const uint16_t *plat_sdl_framebuffer(void) { return framebuffer; }
const uint16_t *plat_sdl_display(void) { return display; }

static void compose_and_show(void)
{
    if (have_state) {
        shown = pending;
        if (shown.mode == TG_MODE_TEXT && pending.text) {
            shown_text = pending_text;
            shown.text = &shown_text;
        }
        have_state = false;
    }
    shown.frame = frame_no;   /* what the text mode cursor blinks by */
    uint32_t line[TG_WIDTH];
    const int lines = tg_display_lines(&shown), repeat = 1 << tg_display_line_shift(&shown);
    for (int y = 0; y < lines; y++) {
        tg_render_display_line(&shown, y, line);
        for (int x = 0; x < TG_WIDTH; x++) {   /* a word is two pixels, the left one in the low half */
            for (int r = 0; r < repeat; r++) {
                display[(y * repeat + r) * TG_DISPLAY_WIDTH + 2 * x] = (uint16_t)line[x];
                display[(y * repeat + r) * TG_DISPLAY_WIDTH + 2 * x + 1] = (uint16_t)(line[x] >> 16);
            }
            if (shown.mode != TG_MODE_TEXT)
                framebuffer[y * TG_WIDTH + x] = (uint16_t)line[x];
        }
    }
    SDL_UpdateTexture(texture, NULL, display, TG_DISPLAY_WIDTH * 2);
    SDL_RenderClear(renderer);
    SDL_RenderCopy(renderer, texture, NULL, NULL);
    SDL_RenderPresent(renderer);
}

static void char_push(int ch)
{
    if (char_count < CHAR_QUEUE)
        char_queue[(char_head + char_count++) % CHAR_QUEUE] = (int16_t)ch;
}

int plat_getchar(void)
{
    if (!char_count)
        return -1;
    const int ch = char_queue[char_head];
    char_head = (char_head + 1) % CHAR_QUEUE;
    char_count--;
    return ch;
}

int plat_getkey(plat_key_event_t *event)
{
    if (!event_count)
        return 0;
    *event = key_events[event_head];
    event_head = (event_head + 1) % CHAR_QUEUE;
    event_count--;
    return 1;
}

/* SDL's scancodes are the USB HID usage codes up to 0xE7 (the modifier keys are 0xE0 and up and make no events). */
static void key_event_push(SDL_Scancode scancode, Uint16 mod)
{
    if ((int)scancode < 4 || (int)scancode >= 0xE0 || event_count >= CHAR_QUEUE)
        return;
    plat_key_event_t *e = &key_events[(event_head + event_count++) % CHAR_QUEUE];
    e->usage = (uint8_t)scancode;
    e->modifiers = (uint8_t)(((mod & KMOD_LCTRL) ? PLAT_MOD_LCTRL : 0) | ((mod & KMOD_LSHIFT) ? PLAT_MOD_LSHIFT : 0) |
                             ((mod & KMOD_LALT) ? PLAT_MOD_LALT : 0) | ((mod & KMOD_LGUI) ? PLAT_MOD_LGUI : 0) |
                             ((mod & KMOD_RCTRL) ? PLAT_MOD_RCTRL : 0) | ((mod & KMOD_RSHIFT) ? PLAT_MOD_RSHIFT : 0) |
                             ((mod & KMOD_RALT) ? PLAT_MOD_RALT : 0) | ((mod & KMOD_RGUI) ? PLAT_MOD_RGUI : 0));
    e->caps_lock = (mod & KMOD_CAPS) != 0;
    e->num_lock = (mod & KMOD_NUM) != 0;
}

int plat_sdl_char_for_key(SDL_Keycode key, Uint16 mod)
{
    if (mod & KMOD_CTRL) {   /* Ctrl with a letter or @ [ \ ] ^ _ gives a control code; the window sends no text for these */
        if (key >= SDLK_a && key <= SDLK_z)
            return key - SDLK_a + 1;
        switch (key) {
        case SDLK_LEFTBRACKET: return 27;
        case SDLK_BACKSLASH: return 28;
        case SDLK_RIGHTBRACKET: return 29;
        case SDLK_SPACE: return 0;
        default: break;
        }
    }
    switch (key) {
    case SDLK_RETURN: case SDLK_KP_ENTER: return 10;
    case SDLK_BACKSPACE: return 8;
    case SDLK_TAB: return 9;
    case SDLK_ESCAPE: return 27;
    case SDLK_DELETE: return 127;
    case SDLK_UP: return PLAT_KEY_UP;
    case SDLK_DOWN: return PLAT_KEY_DOWN;
    case SDLK_LEFT: return PLAT_KEY_LEFT;
    case SDLK_RIGHT: return PLAT_KEY_RIGHT;
    case SDLK_HOME: return PLAT_KEY_HOME;
    case SDLK_END: return PLAT_KEY_END;
    case SDLK_PAGEUP: return PLAT_KEY_PAGEUP;
    case SDLK_PAGEDOWN: return PLAT_KEY_PAGEDOWN;
    case SDLK_INSERT: return PLAT_KEY_INSERT;
    default: break;
    }
    if (key >= SDLK_F1 && key <= SDLK_F12)
        return PLAT_KEY_F(key - SDLK_F1 + 1);
    return -1;
}

static void handle_events(void)
{
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_KEYDOWN) {   /* typed characters: an auto-repeat counts, unlike for the buttons below */
            const int ch = plat_sdl_char_for_key(e.key.keysym.sym, e.key.keysym.mod);
            if (ch >= 0)
                char_push(ch);
            if (getenv("PLAT_TRACE"))   /* what SDL itself says about each key press, to compare with what a program makes of it */
                fprintf(stderr, "sdl: scancode %d (%s) sym %d (%s) mod 0x%04x repeat %d\n", (int)e.key.keysym.scancode, SDL_GetScancodeName(e.key.keysym.scancode),
                        (int)e.key.keysym.sym, SDL_GetKeyName(e.key.keysym.sym), (unsigned)e.key.keysym.mod, (int)e.key.repeat);
            key_event_push(e.key.keysym.scancode, e.key.keysym.mod);
        }
        if (e.type == SDL_QUIT)
            quit = true;
        else if (e.type == SDL_TEXTINPUT) {   /* what was typed, in the system's layout; only ASCII is kept */
            for (const unsigned char *p = (const unsigned char *)e.text.text; *p; p++)
                if (*p >= 0x20 && *p < 0x7F)
                    char_push(*p);
        } else if (e.type == SDL_MOUSEMOTION)
            mouse_acc_move(&mouse, e.motion.xrel, e.motion.yrel, 0);
        else if (e.type == SDL_MOUSEWHEEL)
            mouse_acc_move(&mouse, 0, 0, e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -e.wheel.y : e.wheel.y);
        else if (e.type == SDL_MOUSEBUTTONDOWN || e.type == SDL_MOUSEBUTTONUP) {
            const uint8_t bit = sdl_button_bit(e.button.button);
            mouse_acc_buttons(&mouse, e.type == SDL_MOUSEBUTTONDOWN ? (uint8_t)(mouse.buttons | bit) : (uint8_t)(mouse.buttons & ~bit));
        } else if (e.type == SDL_CONTROLLERDEVICEADDED)
            open_controller(e.cdevice.which);
        else if (e.type == SDL_CONTROLLERDEVICEREMOVED)
            close_controller(e.cdevice.which);
        else if ((e.type == SDL_KEYDOWN || e.type == SDL_KEYUP) && !e.key.repeat) {
            const plat_buttons_t b = plat_sdl_button_for_key(e.key.keysym.sym);
            if (e.type == SDL_KEYDOWN)
                key_state[0] |= b;
            else
                key_state[0] &= (plat_buttons_t)~b;
        }
    }
}

uint32_t plat_wait_frame(void)
{
    compose_and_show();

    /* Pace to 60 Hz; if we are running behind, do not try to catch up on lost frames. */
    uint64_t now = SDL_GetPerformanceCounter();
    if (now < next_frame)
        SDL_Delay((Uint32)((next_frame - now) * 1000 / SDL_GetPerformanceFrequency()));
    now = SDL_GetPerformanceCounter();
    uint32_t went = 1;   /* display frames since the last call: more than 1 when the program missed some */
    if (now > next_frame + frame_ticks)
        went += (uint32_t)((now - next_frame) / frame_ticks);
    next_frame = (now > next_frame + frame_ticks ? now : next_frame) + frame_ticks;

    handle_events();
    for (int p = 0; p < PLAT_MAX_PLAYERS; p++) {
        const bool settled = pad[p] && SDL_GetTicks() - pad_opened[p] >= PAD_SETTLE_MS;
        const plat_buttons_t was = held[p], is = key_state[p] | (settled ? read_controller(pad[p]) : 0);
        pressed[p] = is & (plat_buttons_t)~was;
        released[p] = was & (plat_buttons_t)~is;
        held[p] = is;
    }
    mouse_acc_frame(&mouse);
    frame_no += went;
    return frame_no;
}

bool plat_quit_requested(void) { return quit; }

void plat_poll(void) { handle_events(); }

uint32_t plat_millis(void)
{
    return (uint32_t)((SDL_GetPerformanceCounter() - start_ticks) * 1000 / SDL_GetPerformanceFrequency());
}

uint32_t plat_frame(void) { return frame_no; }

void plat_debug_line(char line[41]) { line[0] = 0; }

int plat_input_diag(char (*lines)[41], int max_lines)
{
    int n = 0, pads = 0;
    for (int p = 0; p < PLAT_MAX_PLAYERS; p++)
        pads += pad[p] != NULL;
    if (n < max_lines)
        snprintf(lines[n++], 41, "SDL: %d CONTROLLER(S), MOUSE %s", pads, mouse.present ? "YES" : "NO");
    return n;
}

plat_mouse_t plat_mouse(void) { return mouse.frame; }
void plat_mouse_set_position(int x, int y) { mouse_acc_set_position(&mouse, x, y); }

plat_buttons_t plat_buttons(int p) { return p >= 0 && p < PLAT_MAX_PLAYERS ? held[p] : 0; }
plat_buttons_t plat_buttons_pressed(int p) { return p >= 0 && p < PLAT_MAX_PLAYERS ? pressed[p] : 0; }
plat_buttons_t plat_buttons_released(int p) { return p >= 0 && p < PLAT_MAX_PLAYERS ? released[p] : 0; }

static void audio_callback(void *user, Uint8 *stream, int len)
{
    (void)user;
    plat_audio_fn fn = audio_fn;
    if (fn)
        fn((int16_t *)stream, len / 4, audio_user);
    else
        memset(stream, 0, (size_t)len);
}

bool plat_audio_start(plat_audio_fn fn, void *user)
{
    if (!SDL_WasInit(SDL_INIT_AUDIO))
        return false;
    if (!audio_dev) {
        SDL_AudioSpec want = {.freq = PLAT_AUDIO_RATE, .format = AUDIO_S16SYS, .channels = 2, .samples = 512,
                              .callback = audio_callback};
        SDL_AudioSpec have;
        audio_dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
        if (!audio_dev)
            return false;
    }
    SDL_LockAudioDevice(audio_dev);
    audio_user = user;
    audio_fn = fn;
    SDL_UnlockAudioDevice(audio_dev);
    SDL_PauseAudioDevice(audio_dev, fn ? 0 : 1);
    return true;
}
