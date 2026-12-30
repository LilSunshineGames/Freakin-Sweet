/* What each key, mouse button and pad button does, and the mouse. See fg_controls.h. */
#ifdef _WIN32
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "fg_controls.h"

static SRWLOCK lock = SRWLOCK_INIT;             /* the menu writes, the game's thread reads */
typedef struct { unsigned char key[INPUT_CONTROL_COUNT][FG_KEYS], pad[INPUT_PAD_CONTROL_COUNT]; } Binds;
static Binds now, dflt;
static char s_ini[MAX_PATH + 16];
extern volatile LONG fg_positions;

/* ---- names --------------------------------------------------------------- */

static const char *const pad_key[P_COUNT] = { "none", "a", "b", "x", "y", "left_shoulder", "right_shoulder", "left_trigger", "right_trigger",
    "dpad_up", "dpad_down", "dpad_left", "dpad_right", "start", "left_stick_press", "right_stick_press",
    "extra", "paddle1", "paddle2", "paddle3", "paddle4", "touchpad" };

const wchar_t *fg_pad_name(int p)
{
    static const wchar_t *const n[3][P_COUNT] = {
        { L"\x2013", L"A", L"B", L"X", L"Y", L"LB", L"RB", L"LT", L"RT", L"Up", L"Down", L"Left", L"Right", L"Start", L"Left stick", L"Right stick", L"Extra", L"Paddle 1", L"Paddle 2", L"Paddle 3", L"Paddle 4", L"Touchpad" },
        { L"\x2013", L"A", L"B", L"X", L"Y", L"L", L"R", L"ZL", L"ZR", L"Up", L"Down", L"Left", L"Right", L"+", L"Left stick", L"Right stick", L"Capture", L"SR", L"SL", L"SR", L"SL", L"Touchpad" },
        { L"\x2013", L"Cross", L"Circle", L"Square", L"Triangle", L"L1", L"R1", L"L2", L"R2", L"Up", L"Down", L"Left", L"Right", L"Options", L"L3", L"R3", L"Mute", L"Paddle 1", L"Paddle 2", L"Paddle 3", L"Paddle 4", L"Touchpad" } };
    static const unsigned char other[5] = { 0, P_B, P_A, P_Y, P_X };        /* a Nintendo pad has them the other way round */
    int k = fg_pad_kind;
    if (k == PAD_NINTENDO && fg_positions && p >= P_A && p <= P_Y) p = other[p];
    return n[k < 0 || k > 2 ? 0 : k][p < 0 || p >= P_COUNT ? 0 : p];
}

const wchar_t *fg_key_name(int vk, wchar_t out[24])
{
    static const struct { unsigned char vk; const wchar_t *n; } k[] = {
        { 0, L"\x2013" }, { VK_LBUTTON, L"Left click" }, { VK_RBUTTON, L"Right click" }, { VK_MBUTTON, L"Middle click" },
        { VK_XBUTTON1, L"Mouse 4" }, { VK_XBUTTON2, L"Mouse 5" }, { VK_UP, L"Up" }, { VK_DOWN, L"Down" }, { VK_LEFT, L"Left" }, { VK_RIGHT, L"Right" },
        { VK_RETURN, L"Enter" }, { VK_SPACE, L"Space" }, { VK_BACK, L"Backspace" }, { VK_TAB, L"Tab" }, { VK_SHIFT, L"Shift" }, { VK_CONTROL, L"Ctrl" },
        { VK_LSHIFT, L"Left Shift" }, { VK_RSHIFT, L"Right Shift" }, { VK_LCONTROL, L"Left Ctrl" }, { VK_RCONTROL, L"Right Ctrl" },
        { VK_PRIOR, L"Page up" }, { VK_NEXT, L"Page down" }, { VK_HOME, L"Home" }, { VK_END, L"End" }, { VK_INSERT, L"Insert" }, { VK_DELETE, L"Delete" },
        { VK_CAPITAL, L"Caps Lock" }, { VK_PAUSE, L"Pause" }, { VK_ESCAPE, L"Esc" }, { VK_MULTIPLY, L"Keypad *" }, { VK_ADD, L"Keypad +" },
        { VK_SUBTRACT, L"Keypad \x2212" }, { VK_DECIMAL, L"Keypad ." }, { VK_DIVIDE, L"Keypad /" } };
    size_t i; UINT c;
    for (i = 0; i < sizeof k / sizeof *k; i++) if (k[i].vk == vk) return k[i].n;
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) { swprintf(out, 24, L"Keypad %d", vk - VK_NUMPAD0); return out; }
    if (vk >= VK_F1 && vk <= VK_F24) { swprintf(out, 24, L"F%d", vk - VK_F1 + 1); return out; }
    c = MapVirtualKeyW(vk, 2 /* to a character, on this keyboard */) & 0x7FFFFFFF;
    if (c > 32 && c < 0xFFFF) { out[0] = (wchar_t)c; out[1] = 0; CharUpperW(out); }
    else swprintf(out, 24, L"Key %d", vk);
    return out;
}

static void key_text(int vk, char *out, size_t n)
{
    const char *s = xbox_InputMap_KeyName(vk);
    if (s) snprintf(out, n, "%s", s); else snprintf(out, n, "vk%d", vk);        /* one the toolkit has no name for */
}

static int key_vk(const char *s)
{
    int v = xbox_InputMap_KeyFromName(s);
    if (v < 0 && !_strnicmp(s, "vk", 2)) v = atoi(s + 2);
    return v > 0 && v < 256 ? v : -1;
}

/* ---- the file ------------------------------------------------------------ */

static void defaults(Binds *b)
{
    static const unsigned char pads[INPUT_PAD_CONTROL_COUNT] = { [INPUT_DPAD_UP] = P_UP, [INPUT_DPAD_DOWN] = P_DOWN, [INPUT_DPAD_LEFT] = P_LEFT, [INPUT_DPAD_RIGHT] = P_RIGHT,
        [INPUT_START] = P_START, [INPUT_LEFT_THUMB] = P_LS, [INPUT_RIGHT_THUMB] = P_RS, [INPUT_A] = P_A, [INPUT_B] = P_B, [INPUT_X] = P_X, [INPUT_Y] = P_Y,
        [INPUT_BLACK] = P_LB, [INPUT_WHITE] = P_RB, [INPUT_LEFT_TRIGGER] = P_LT, [INPUT_RIGHT_TRIGGER] = P_RT };
    static const unsigned char keys[INPUT_CONTROL_COUNT][FG_KEYS] = { [INPUT_DPAD_UP] = { VK_UP }, [INPUT_DPAD_DOWN] = { VK_DOWN }, [INPUT_DPAD_LEFT] = { VK_LEFT }, [INPUT_DPAD_RIGHT] = { VK_RIGHT },
        [INPUT_START] = { VK_RETURN }, [INPUT_LEFT_THUMB] = { 'V' }, [INPUT_RIGHT_THUMB] = { VK_CONTROL },
        [INPUT_A] = { VK_SPACE }, [INPUT_B] = { 'X', VK_LBUTTON }, [INPUT_X] = { 'C', VK_RBUTTON }, [INPUT_Y] = { VK_SHIFT }, [INPUT_WHITE] = { '1' }, [INPUT_BLACK] = { '2' },
        [INPUT_LEFT_TRIGGER] = { 'Q' }, [INPUT_RIGHT_TRIGGER] = { 'E' },
        [INPUT_LSTICK_UP] = { 'W', VK_NUMPAD8 }, [INPUT_LSTICK_DOWN] = { 'S', VK_NUMPAD2 }, [INPUT_LSTICK_LEFT] = { 'A', VK_NUMPAD4 }, [INPUT_LSTICK_RIGHT] = { 'D', VK_NUMPAD6 },
        [INPUT_RSTICK_UP] = { 'I' }, [INPUT_RSTICK_DOWN] = { 'K' }, [INPUT_RSTICK_LEFT] = { 'J' }, [INPUT_RSTICK_RIGHT] = { 'L' } };
    memcpy(b->key, keys, sizeof keys); memcpy(b->pad, pads, sizeof pads);
}

void fg_controls_init(const char *ini)
{
    char v[96], *t; int c, i, k;
    snprintf(s_ini, sizeof s_ini, "%s", ini);
    defaults(&dflt); now = dflt;
    for (c = 0; c < INPUT_CONTROL_COUNT; c++) {
        if (c == INPUT_BACK) continue;
        GetPrivateProfileStringA("keyboard", xbox_InputMap_ControlName(c), "", v, sizeof v, s_ini);
        if (v[0]) {
            unsigned char got[FG_KEYS] = { 0 }; int bad = 0;
            for (i = 0, t = strtok(v, ", \t"); t; t = strtok(NULL, ", \t")) {
                if (!_stricmp(t, "none")) { if (i < FG_KEYS) i++; continue; }
                if ((k = key_vk(t)) < 0) bad = 1; else if (i < FG_KEYS) got[i++] = (unsigned char)k;
            }
            if (bad) fprintf(stderr, "[KEYS] %s: a key in the file has no such name\n", xbox_InputMap_ControlName(c));
            if (!bad || got[0]) memcpy(now.key[c], got, sizeof got);
        }
        if (c >= INPUT_PAD_CONTROL_COUNT) continue;
        GetPrivateProfileStringA("controller_buttons", xbox_InputMap_ControlName(c), "", v, sizeof v, s_ini);
        for (i = 0; v[0] && i < P_COUNT; i++) if (!_stricmp(v, pad_key[i])) now.pad[c] = (unsigned char)i;
    }
}

/* Only what differs from the defaults is in the file. */
static void save(int c)
{
    char v[96], a[32], b[32]; const char *n = xbox_InputMap_ControlName(c); int ok;
    key_text(now.key[c][0], a, sizeof a); key_text(now.key[c][1], b, sizeof b);
    snprintf(v, sizeof v, "%s%s%s", now.key[c][0] ? a : "none", now.key[c][1] ? ", " : "", now.key[c][1] ? b : "");
    ok = WritePrivateProfileStringA("keyboard", n, memcmp(now.key[c], dflt.key[c], FG_KEYS) ? v : NULL, s_ini);
    if (c < INPUT_PAD_CONTROL_COUNT) ok &= WritePrivateProfileStringA("controller_buttons", n, now.pad[c] != dflt.pad[c] ? pad_key[now.pad[c]] : NULL, s_ini);
    if (!ok) fprintf(stderr, "[KEYS] could not write %s (%lu)\n", s_ini, GetLastError());
}

void fg_controls_reset(void)
{
    AcquireSRWLockExclusive(&lock); now = dflt; ReleaseSRWLockExclusive(&lock);
    WritePrivateProfileStringA("keyboard", NULL, NULL, s_ini); WritePrivateProfileStringA("controller_buttons", NULL, NULL, s_ini);
}

int fg_controls_key(int c, int slot) { return now.key[c][slot]; }
int fg_controls_pad(int c) { return c < INPUT_PAD_CONTROL_COUNT ? now.pad[c] : P_NONE; }

int fg_controls_set_key(int c, int slot, int vk)
{
    int i, j, from = -1, was = now.key[c][slot];
    if (vk == was) return -1;
    AcquireSRWLockExclusive(&lock);
    if (vk) for (i = 0; i < INPUT_CONTROL_COUNT; i++) for (j = 0; j < FG_KEYS; j++) if (now.key[i][j] == vk) { now.key[i][j] = (unsigned char)was; from = i; }
    now.key[c][slot] = (unsigned char)vk;
    ReleaseSRWLockExclusive(&lock);
    save(c); if (from >= 0 && from != c) save(from);
    return from == c ? -1 : from;
}

int fg_controls_set_pad(int c, int src)
{
    int i, from = -1, was = now.pad[c];
    if (c >= INPUT_PAD_CONTROL_COUNT || src == was) return -1;
    AcquireSRWLockExclusive(&lock);
    if (src) for (i = 0; i < INPUT_PAD_CONTROL_COUNT; i++) if (now.pad[i] == src) { now.pad[i] = (unsigned char)was; from = i; }
    now.pad[c] = (unsigned char)src;
    ReleaseSRWLockExclusive(&lock);
    save(c); if (from >= 0) save(from);
    return from;
}

/* ---- into the console's pad ---------------------------------------------- */

void fg_controls_from_keys(XBOX_GAMEPAD *g)
{
    InputBindings b; uint8_t down[INPUT_KEY_COUNT]; static uint8_t was[INPUT_KEY_COUNT]; int c, i, hit = 0;
    memset(&b, 0, sizeof b); b.diagonal = INPUT_DIAGONAL_FULL;
    AcquireSRWLockShared(&lock);
    for (c = 0; c < INPUT_CONTROL_COUNT; c++) for (i = 0; i < FG_KEYS; i++) if (now.key[c][i]) b.key[c][b.count[c]++] = now.key[c][i];
    ReleaseSRWLockShared(&lock);
    for (i = 0; i < INPUT_KEY_COUNT; i++) down[i] = xbox_FramebufferKeyDown(i) != 0;
    for (c = 0; c < INPUT_CONTROL_COUNT; c++) for (i = 0; i < b.count[c]; i++) if (down[b.key[c][i]] && !was[b.key[c][i]]) hit = 1;
    memcpy(was, down, sizeof was);
    if (hit) fg_prompts_used(PAD_KEYS);
    xbox_InputMap_KeysResolve(&b, down, g);
}

void fg_controls_from_pad(const unsigned char src[P_COUNT], XBOX_GAMEPAD *g)
{
    int c;
    AcquireSRWLockShared(&lock);
    for (c = 0; c < INPUT_PAD_CONTROL_COUNT; c++) {
        int v = now.pad[c] ? src[now.pad[c]] : 0;
        if (c >= INPUT_A) g->bAnalogButtons[c - INPUT_A] = (BYTE)v;
        else if (v >= 128) g->wButtons |= (WORD)(1 << c);
    }
    ReleaseSRWLockShared(&lock);
}

/* ---- the mouse ----------------------------------------------------------- */

/* In the level this was measured in, the right stick doesn't turn the camera: it slides it up to 1.18 to each side of its
 * place, at 3 a second for a full push, whatever the length of a step. It takes a push larger than a stick's in proportion, so what the
 * mouse moved is handed over as the push that slides it that far in one step. */
volatile LONG fg_mouse_on, fg_mouse_speed = 5, fg_mouse_updown;
static volatile LONG s_dx, s_dy; static int s_grab;

int fg_mouse_grabbed(void) { return s_grab; }

static void clip(HWND h)
{
    RECT r, q; POINT a = { 0, 0 };
    if (!GetClientRect(h, &r) || !ClientToScreen(h, &a)) return;
    OffsetRect(&r, a.x, a.y);
    if (!GetClipCursor(&q) || !EqualRect(&r, &q)) ClipCursor(&r);
}

void fg_mouse_grab(HWND h, int on)
{
    RAWINPUTDEVICE d = { 1, 2, 0, h }; static int failed;
    if (on == s_grab || (on && failed) || (on && (!fg_mouse_on || !h || GetForegroundWindow() != h))) return;
    if (!on) { d.dwFlags = RIDEV_REMOVE; d.hwndTarget = NULL; }
    if (!RegisterRawInputDevices(&d, 1, sizeof d) && on) { fprintf(stderr, "[MOUSE] raw input: %lu\n", GetLastError()); failed = 1; return; }
    s_grab = on; InterlockedExchange(&s_dx, 0); InterlockedExchange(&s_dy, 0);
    if (on) { clip(h); SetCursor(NULL); }
    else { ClipCursor(NULL); SetCursor(LoadCursor(NULL, IDC_ARROW)); }
    fprintf(stderr, "[MOUSE] %s\n", on ? "in the game" : "let go"); fflush(stderr);
}

/* Once a refresh. */
void fg_mouse_tick(HWND h, int menu, int full)
{
    static unsigned n;
    if (s_grab && (menu || !fg_mouse_on || GetForegroundWindow() != h)) fg_mouse_grab(h, 0);
    else if (!s_grab && !menu && full && fg_mouse_on) fg_mouse_grab(h, 1);      /* there is no pointer to be seen there anyway */
    else if (s_grab && n++ % 16 == 0) clip(h);          /* moved, resized, or Windows let it go */
}

static void moved(HRAWINPUT in)
{
    RAWINPUT r; UINT n = sizeof r; static LONG lx, ly; static int have; LONG x, y;
    if (GetRawInputData(in, RID_INPUT, &r, &n, sizeof r.header) == (UINT)-1 || r.header.dwType != RIM_TYPEMOUSE) return;
    x = r.data.mouse.lLastX; y = r.data.mouse.lLastY;
    if (r.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) {           /* a tablet, or a remote desktop: places, not steps */
        int all = r.data.mouse.usFlags & MOUSE_VIRTUAL_DESKTOP; LONG px = MulDiv(x, GetSystemMetrics(all ? SM_CXVIRTUALSCREEN : SM_CXSCREEN), 65535), py = MulDiv(y, GetSystemMetrics(all ? SM_CYVIRTUALSCREEN : SM_CYSCREEN), 65535);
        x = have ? px - lx : 0; y = have ? py - ly : 0; lx = px; ly = py; have = 1;
    } else have = 0;
    InterlockedExchangeAdd(&s_dx, x); InterlockedExchangeAdd(&s_dy, y);
}

/* While the menu is shut. 1: dealt with. */
int fg_mouse_message(HWND h, unsigned m, WPARAM w, LPARAM l, intptr_t *out)
{
    (void)w;
    switch (m) {
    case WM_INPUT: if (s_grab) moved((HRAWINPUT)l); return 0;           /* Windows still has to tidy up after it */
    case WM_KILLFOCUS: fg_mouse_grab(h, 0); return 0;
    case WM_SETCURSOR: if (!s_grab || LOWORD(l) != HTCLIENT) return 0; SetCursor(NULL); *out = TRUE; return 1;
    case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN: case WM_XBUTTONDOWN:
        if (s_grab) return 0;
        fg_mouse_grab(h, 1); return 1;                                  /* this click only brings the mouse in */
    }
    return 0;
}

/* Game thread, before each step. */
void fg_mouse_step(float dt, float *x, float *y)
{
    static const char *test; static int first = 1; float k; LONG dx = InterlockedExchange(&s_dx, 0), dy = InterlockedExchange(&s_dy, 0);
    if (first) { first = 0; test = getenv("FG_TEST_MOUSE"); }
    if (test) { FILE *f = fopen(test, "r"); int a, b; if (f) { if (fscanf(f, "%d %d", &a, &b) == 2) { dx += a; dy += b; } fclose(f); } }
    *x = *y = 0;
    if (!fg_mouse_on || !(dt > 0.004f && dt < 0.2f)) return;
    k = 0.0034f * powf(1.35f, (float)(fg_mouse_speed - 5)) / (3.0f * dt);
    *x = dx * k;
    if (fg_mouse_updown != 2) *y = (fg_mouse_updown ? dy : -dy) * k;
}
#endif
