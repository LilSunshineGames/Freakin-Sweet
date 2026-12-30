/* Controllers through SDL2: Switch Pro (USB or Bluetooth), Joy-Cons, PlayStation and Xbox pads.
 * This replaces the toolkit's XInput-only xbox_Input* functions on Windows. One thread owns SDL
 * and polls; the game's USB model only ever reads the last snapshot, so opening a pad (which can
 * take a second over Bluetooth) never stalls a frame. */
#ifdef _WIN32
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define SDL_MAIN_HANDLED
#include <SDL.h>
#include "input/xinput_xbox.h"
#include "input/keyboard.h"
#include "fg_controls.h"

static SRWLOCK lock = SRWLOCK_INIT;
static struct { int on; XBOX_INPUT_STATE st; BYTE raw[P_COUNT]; WORD left, right; int rumble_new; } port[XBOX_MAX_CONTROLLERS];
static SDL_GameController *pad[XBOX_MAX_CONTROLLERS];

extern volatile LONG fg_positions, fg_rumble_off;
volatile LONG fg_pad_kind;      /* PAD_*, of the pad used last: what the menu calls its buttons */
extern int fg_menu_blocks(void);

static void scan(void)
{
    int i, p, n = SDL_NumJoysticks();
    for (p = 0; p < XBOX_MAX_CONTROLLERS; p++)
        if (pad[p] && !SDL_GameControllerGetAttached(pad[p])) {
            fprintf(stderr, "[PAD] controller %d disconnected\n", p + 1);
            SDL_GameControllerClose(pad[p]); pad[p] = NULL;
        }
    for (i = 0; i < n; i++) {
        SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(i);
        if (!SDL_IsGameController(i) || id < 0 || SDL_GameControllerFromInstanceID(id)) continue;
        for (p = 0; p < XBOX_MAX_CONTROLLERS && pad[p]; p++) ;
        if (p == XBOX_MAX_CONTROLLERS) return;
        if ((pad[p] = SDL_GameControllerOpen(i)))
            fprintf(stderr, "[PAD] controller %d: %s (type %d, rumble %s)\n", p + 1, SDL_GameControllerName(pad[p]),
                    (int)SDL_GameControllerGetType(pad[p]), SDL_GameControllerHasRumble(pad[p]) ? "yes" : "no");
        else
            fprintf(stderr, "[PAD] could not open %s: %s\n", SDL_GameControllerNameForIndex(i), SDL_GetError());
        fflush(stderr);
    }
}

static void read_pad(SDL_GameController *c, XBOX_GAMEPAD *g)
{
    static const struct { int sdl; WORD bit; } dig[] = {
        { SDL_CONTROLLER_BUTTON_DPAD_UP, XBOX_GAMEPAD_DPAD_UP }, { SDL_CONTROLLER_BUTTON_DPAD_DOWN, XBOX_GAMEPAD_DPAD_DOWN },
        { SDL_CONTROLLER_BUTTON_DPAD_LEFT, XBOX_GAMEPAD_DPAD_LEFT }, { SDL_CONTROLLER_BUTTON_DPAD_RIGHT, XBOX_GAMEPAD_DPAD_RIGHT },
        { SDL_CONTROLLER_BUTTON_START, XBOX_GAMEPAD_START }, { SDL_CONTROLLER_BUTTON_BACK, XBOX_GAMEPAD_BACK },
        { SDL_CONTROLLER_BUTTON_LEFTSTICK, XBOX_GAMEPAD_LEFT_THUMB }, { SDL_CONTROLLER_BUTTON_RIGHTSTICK, XBOX_GAMEPAD_RIGHT_THUMB } };
    static const struct { int sdl, xb; } ana[] = {
        { SDL_CONTROLLER_BUTTON_A, XBOX_BUTTON_A }, { SDL_CONTROLLER_BUTTON_B, XBOX_BUTTON_B },
        { SDL_CONTROLLER_BUTTON_X, XBOX_BUTTON_X }, { SDL_CONTROLLER_BUTTON_Y, XBOX_BUTTON_Y },
        { SDL_CONTROLLER_BUTTON_LEFTSHOULDER, XBOX_BUTTON_BLACK }, { SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, XBOX_BUTTON_WHITE } };
    size_t i;
    for (i = 0; i < sizeof dig / sizeof *dig; i++) if (SDL_GameControllerGetButton(c, dig[i].sdl)) g->wButtons |= dig[i].bit;
    for (i = 0; i < sizeof ana / sizeof *ana; i++) if (SDL_GameControllerGetButton(c, ana[i].sdl)) g->bAnalogButtons[ana[i].xb] = 255;
    g->bAnalogButtons[XBOX_BUTTON_LTRIGGER] = (BYTE)(SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_TRIGGERLEFT) >> 7);
    g->bAnalogButtons[XBOX_BUTTON_RTRIGGER] = (BYTE)(SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) >> 7);
    g->sThumbLX = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTX);
    g->sThumbLY = (SHORT)(-1 - SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_LEFTY));   /* SDL's points down */
    g->sThumbRX = SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_RIGHTX);
    g->sThumbRY = (SHORT)(-1 - SDL_GameControllerGetAxis(c, SDL_CONTROLLER_AXIS_RIGHTY));
}

/* The same buttons under the pad's own names, for fg_controls.c to hand out. */
static void read_raw(SDL_GameController *c, const XBOX_GAMEPAD *g, BYTE r[P_COUNT])
{
    static const struct { int sdl, src; } b[] = {
        { SDL_CONTROLLER_BUTTON_A, P_A }, { SDL_CONTROLLER_BUTTON_B, P_B }, { SDL_CONTROLLER_BUTTON_X, P_X }, { SDL_CONTROLLER_BUTTON_Y, P_Y },
        { SDL_CONTROLLER_BUTTON_LEFTSHOULDER, P_LB }, { SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, P_RB },
        { SDL_CONTROLLER_BUTTON_DPAD_UP, P_UP }, { SDL_CONTROLLER_BUTTON_DPAD_DOWN, P_DOWN }, { SDL_CONTROLLER_BUTTON_DPAD_LEFT, P_LEFT }, { SDL_CONTROLLER_BUTTON_DPAD_RIGHT, P_RIGHT },
        { SDL_CONTROLLER_BUTTON_START, P_START }, { SDL_CONTROLLER_BUTTON_LEFTSTICK, P_LS }, { SDL_CONTROLLER_BUTTON_RIGHTSTICK, P_RS }, { SDL_CONTROLLER_BUTTON_MISC1, P_MISC },
        { SDL_CONTROLLER_BUTTON_PADDLE1, P_PAD1 }, { SDL_CONTROLLER_BUTTON_PADDLE2, P_PAD2 }, { SDL_CONTROLLER_BUTTON_PADDLE3, P_PAD3 }, { SDL_CONTROLLER_BUTTON_PADDLE4, P_PAD4 },
        { SDL_CONTROLLER_BUTTON_TOUCHPAD, P_TOUCH } };
    size_t i;
    for (i = 0; i < sizeof b / sizeof *b; i++) if (SDL_GameControllerGetButton(c, b[i].sdl)) r[b[i].src] = 255;
    r[P_LT] = g->bAnalogButtons[XBOX_BUTTON_LTRIGGER]; r[P_RT] = g->bAnalogButtons[XBOX_BUTTON_RTRIGGER];
}

static int kind_of(SDL_GameController *c)
{
    switch (SDL_GameControllerGetType(c)) {
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO: case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT: case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: return PAD_NINTENDO;
    case SDL_CONTROLLER_TYPE_PS3: case SDL_CONTROLLER_TYPE_PS4: case SDL_CONTROLLER_TYPE_PS5: return PAD_PLAYSTATION;
    default: return PAD_XBOX;
    }
}

/* What is held or pushed, a bit each. Only a new one says that a pad is in use: triggers and sticks are never quite still. */
static unsigned held(const BYTE raw[P_COUNT], const XBOX_GAMEPAD *g)
{
    unsigned m = 0; int i;
    for (i = 1; i < P_COUNT; i++) if (raw[i] >= 128) m |= 1u << i;
    if (abs(g->sThumbLX) > 16000 || abs(g->sThumbLY) > 16000) m |= 1u << 30;
    if (abs(g->sThumbRX) > 16000 || abs(g->sThumbRY) > 16000) m |= 1u << 31;
    return m;
}

static DWORD WINAPI pad_thread(LPVOID unused)
{
    DWORD scanned = 0; unsigned was[XBOX_MAX_CONTROLLERS] = { 0 }, m;
    int p, tp = 0, test = -1; LONG placed = fg_positions;
    const char *script = getenv("FG_TEST_PAD");
    (void)unused;
    SDL_SetMainReady();
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_THREAD, "1");                     /* plugging in works with no SDL window */
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");    /* the window is not SDL's */
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_SWITCH, "1");
    SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI_JOY_CONS, "1");
    /* labels: A is the button marked A. positions: A is the bottom button, as on an Xbox pad. */
    SDL_SetHint(SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS, placed ? "0" : "1");
    if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER)) {
        fprintf(stderr, "[PAD] SDL: %s; keyboard only\n", SDL_GetError());
        return 0;
    }
    SDL_GameControllerEventState(SDL_IGNORE); SDL_JoystickEventState(SDL_IGNORE);
    if (getenv("FG_TEST_PAD")) test = SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_GAMECONTROLLER, 6, 15, 0);
    fprintf(stderr, "[PAD] SDL %d.%d.%d ready, %d controller(s)\n", SDL_MAJOR_VERSION, SDL_MINOR_VERSION, SDL_PATCHLEVEL, SDL_NumJoysticks());
    for (;;) {
        DWORD now = GetTickCount();
        if (placed != fg_positions) { placed = fg_positions; SDL_SetHint(SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS, placed ? "0" : "1"); }
        if (test >= 0) for (tp = 0, p = 0; p < XBOX_MAX_CONTROLLERS; p++) if (pad[p] && SDL_GameControllerGetType(pad[p]) == SDL_CONTROLLER_TYPE_VIRTUAL) tp = p;
        if (test >= 0 && pad[tp] && strcmp(script, "1")) {      /* FG_TEST_PAD=file: the buttons (SDL's numbers) it lists are held down */
            SDL_Joystick *j = SDL_GameControllerGetJoystick(pad[tp]); FILE *f = fopen(script, "r"); int b, m = 0;
            if (f) { while (fscanf(f, "%d", &b) == 1) m |= 1 << b; fclose(f); for (b = 0; b < 15; b++) SDL_JoystickSetVirtualButton(j, b, m >> b & 1); }
        } else if (test >= 0 && pad[tp]) {       /* a virtual pad that taps A and pushes the stick, for the self-test */
            SDL_Joystick *j = SDL_GameControllerGetJoystick(pad[tp]);
            SDL_JoystickSetVirtualButton(j, 0, now / 500 % 2); SDL_JoystickSetVirtualAxis(j, 0, (Sint16)(now / 500 % 2 ? 32767 : 0));
        }
        SDL_GameControllerUpdate();
        if (now - scanned > 500) { scanned = now; scan(); }
        for (p = 0; p < XBOX_MAX_CONTROLLERS; p++) {
            XBOX_GAMEPAD g; WORD l = 0, r = 0; int rumble = 0; BYTE raw[P_COUNT] = { 0 };
            memset(&g, 0, sizeof g);
            if (pad[p]) {
                read_pad(pad[p], &g); read_raw(pad[p], &g, raw);
                m = held(raw, &g);
                if (!port[p].on || (m & ~was[p])) { fg_pad_kind = kind_of(pad[p]); fg_prompts_used(fg_pad_kind); }      /* new, or just used */
                was[p] = m;
            } else if (port[p].on) {            /* unplugged */
                int q, left = 0;
                for (q = 0; q < XBOX_MAX_CONTROLLERS; q++) left |= pad[q] != NULL;
                was[p] = 0; if (!left) fg_prompts_used(PAD_KEYS);
            }
            AcquireSRWLockExclusive(&lock);
            port[p].on = pad[p] != NULL;
            if (memcmp(raw, port[p].raw, sizeof raw)) { memcpy(port[p].raw, raw, sizeof raw); port[p].st.dwPacketNumber++; }
            if (memcmp(&g, &port[p].st.Gamepad, sizeof g)) { port[p].st.Gamepad = g; port[p].st.dwPacketNumber++; }
            if (port[p].rumble_new) { rumble = port[p].rumble_new; l = port[p].left; r = port[p].right; port[p].rumble_new = 0; }
            ReleaseSRWLockExclusive(&lock);
            if (rumble && pad[p]) SDL_GameControllerRumble(pad[p], l, r, l || r ? (rumble == 2 ? 250 : 2000) : 0);
        }
        SDL_Delay(4);
    }
}

void xbox_InputInit(void)
{
    static LONG once;
    HANDLE t;
    if (InterlockedExchange(&once, 1)) return;
    if ((t = CreateThread(NULL, 0, pad_thread, NULL, 0, NULL))) CloseHandle(t);
}

/* Every pad at once, for the settings menu, whatever the game is being told. */
void fg_pad_raw(XBOX_GAMEPAD *g)
{
    int p, i;
    AcquireSRWLockShared(&lock);
    for (p = 0; p < XBOX_MAX_CONTROLLERS; p++) if (port[p].on) {
        const XBOX_GAMEPAD *q = &port[p].st.Gamepad;
        g->wButtons |= q->wButtons;
        for (i = 0; i < 8; i++) if (q->bAnalogButtons[i] > g->bAnalogButtons[i]) g->bAnalogButtons[i] = q->bAnalogButtons[i];
        if (abs(q->sThumbLX) > abs(g->sThumbLX)) g->sThumbLX = q->sThumbLX;
        if (abs(q->sThumbLY) > abs(g->sThumbLY)) g->sThumbLY = q->sThumbLY;
    }
    ReleaseSRWLockShared(&lock);
}

int fg_pad_pressed(void)
{
    int p, i, r = P_NONE;
    AcquireSRWLockShared(&lock);
    for (p = 0; p < XBOX_MAX_CONTROLLERS; p++) for (i = 1; port[p].on && i < P_COUNT; i++) if (port[p].raw[i] >= 128) r = i;
    ReleaseSRWLockShared(&lock);
    return r;
}

/* The keyboard and mouse buttons as a pad. RECOMP_KEYBOARD=0 leaves them out. */
static int keys(XBOX_GAMEPAD *g)
{
    const char *v = getenv("RECOMP_KEYBOARD");
    if (!v || !*v || *v == '0') return 0;
    fg_controls_from_keys(g);
    return 1;
}

DWORD xbox_InputGetState(DWORD p, XBOX_INPUT_STATE *s)
{
    XBOX_INPUT_STATE kb; int i, on; BYTE raw[P_COUNT]; static LONG polls;
    if (p >= XBOX_MAX_CONTROLLERS || !s) return ERROR_DEVICE_NOT_CONNECTED;
    AcquireSRWLockShared(&lock);
    on = port[p].on; *s = port[p].st; memcpy(raw, port[p].raw, sizeof raw);
    ReleaseSRWLockShared(&lock);
    s->Gamepad.wButtons = 0; memset(s->Gamepad.bAnalogButtons, 0, sizeof s->Gamepad.bAnalogButtons);
    fg_controls_from_pad(raw, &s->Gamepad);
    memset(&kb, 0, sizeof kb);
    if (p == 0 && keys(&kb.Gamepad)) {     /* the keyboard works alongside the first pad */
        s->Gamepad.wButtons |= kb.Gamepad.wButtons;
        for (i = 0; i < 8; i++) if (kb.Gamepad.bAnalogButtons[i] > s->Gamepad.bAnalogButtons[i]) s->Gamepad.bAnalogButtons[i] = kb.Gamepad.bAnalogButtons[i];
        if (kb.Gamepad.sThumbLX) s->Gamepad.sThumbLX = kb.Gamepad.sThumbLX;
        if (kb.Gamepad.sThumbLY) s->Gamepad.sThumbLY = kb.Gamepad.sThumbLY;
        if (kb.Gamepad.sThumbRX) s->Gamepad.sThumbRX = kb.Gamepad.sThumbRX;
        if (kb.Gamepad.sThumbRY) s->Gamepad.sThumbRY = kb.Gamepad.sThumbRY;
        s->dwPacketNumber += (DWORD)InterlockedIncrement(&polls);         /* the game looks for a press only when this moves */
        on = 1;
    }
    s->Gamepad.wButtons &= ~XBOX_GAMEPAD_BACK;      /* the menu's button; the game has no use for it */
    if (fg_menu_blocks()) memset(&s->Gamepad, 0, sizeof s->Gamepad);
    return on ? ERROR_SUCCESS : ERROR_DEVICE_NOT_CONNECTED;
}

void fg_pad_buzz(const XBOX_VIBRATION *v)       /* a short one, to feel that it is on */
{
    AcquireSRWLockExclusive(&lock);
    port[0].left = v->wLeftMotorSpeed; port[0].right = v->wRightMotorSpeed; port[0].rumble_new = 2;
    ReleaseSRWLockExclusive(&lock);
}

DWORD xbox_InputSetState(DWORD p, const XBOX_VIBRATION *v)
{
    int on; static const XBOX_VIBRATION none;
    if (v && (fg_rumble_off || fg_menu_blocks())) v = &none;
    if (p >= XBOX_MAX_CONTROLLERS || !v) return ERROR_DEVICE_NOT_CONNECTED;
    AcquireSRWLockExclusive(&lock);
    on = port[p].on; port[p].left = v->wLeftMotorSpeed; port[p].right = v->wRightMotorSpeed; port[p].rumble_new = 1;
    ReleaseSRWLockExclusive(&lock);
    return on ? ERROR_SUCCESS : ERROR_DEVICE_NOT_CONNECTED;
}

BOOL xbox_InputIsConnected(DWORD p) { return p < XBOX_MAX_CONTROLLERS && port[p].on; }

DWORD xbox_InputGetCapabilities(DWORD p, DWORD flags, XBOX_INPUT_CAPABILITIES *c)
{
    (void)flags;
    if (!c || !xbox_InputIsConnected(p)) return ERROR_DEVICE_NOT_CONNECTED;
    memset(c, 0, sizeof *c); c->Type = 1; c->SubType = 1;
    return ERROR_SUCCESS;
}
#endif
