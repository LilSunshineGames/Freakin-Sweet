/* The settings menu: F1, or Back (- on a Switch pad). Drawn over the finished picture by the window's thread,
 * which also runs it; the game's thread only ever reads the flags at the top. Changes apply at once and are
 * written to familyguy.ini, but for the two the game reads only as it starts. */
#ifdef _WIN32
#include <windows.h>
#include <windowsx.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "input/xinput_xbox.h"
#include "input/keyboard.h"
#include "kernel/nv2a_gpu_window.h"

volatile LONG fg_ink_original, fg_rumble_off, fg_positions;     /* read by fg_hooks.c and fg_pad.c */
static volatile LONG s_ready, s_open, s_wait;                   /* s_wait: shut, but a button is still down */
extern void fg_pad_raw(XBOX_GAMEPAD *g);
extern void fg_restart(void);
extern int fg_restarted;

int fg_menu_ready(void) { return s_ready; }
int fg_menu_open(void) { return s_open; }
int fg_menu_blocks(void) { return s_open || s_wait; }

typedef struct { const wchar_t *label; const char *val; } Opt;
typedef struct { const wchar_t *name; const char *sec, *key; Opt o[9]; int n, cur; } Row;
enum { R_RES, R_FPS, R_FULL, R_WIDE, R_AA, R_ANISO, R_INK, R_BTN, R_RUM, R_COUNT, R_RESTART = R_COUNT, R_CLOSE };
static wchar_t s_auto[32], s_custom[R_COUNT][16]; static char s_customv[R_COUNT][16];
static Row row[R_COUNT] = {
    { L"Resolution", "video", "resolution", { { s_auto, "auto" }, { L"480p (original)", "480" }, { L"720p", "720" }, { L"1080p", "1080" }, { L"1440p", "1440" }, { L"2160p (4K)", "2160" } }, 6, 0 },
    { L"Frame rate", "video", "frame_rate", { { L"30 (original)", "30" }, { L"60 (smoothed)", "60" }, { L"60 (real)", "real" }, { L"90 (smoothed)", "90" }, { L"120 (smoothed)", "120" }, { L"150 (smoothed)", "150" }, { L"180 (smoothed)", "180" } }, 7, 1 },
    { L"Full screen", "video", "fullscreen", { { L"Off", "off" }, { L"On", "on" } }, 2, 0 },
    { L"Widescreen", "video", "widescreen", { { L"Off", "off" }, { L"On", "on" } }, 2, 1 },
    { L"Smooth edges", "video", "antialiasing", { { L"Off", "1" }, { L"2x", "2" }, { L"4x", "4" }, { L"8x", "8" } }, 4, 2 },
    { L"Texture detail", "video", "anisotropic", { { L"Original", "1" }, { L"2x", "2" }, { L"4x", "4" }, { L"8x", "8" }, { L"16x", "16" } }, 5, 4 },
    { L"Ink outlines", "video", "outlines", { { L"Clean", "clean" }, { L"Original", "original" } }, 2, 0 },
    { L"Nintendo buttons", "controller", "buttons", { { L"By their letters", "labels" }, { L"Like an Xbox pad", "positions" } }, 2, 0 },
    { L"Rumble", "controller", "rumble", { { L"Off", "off" }, { L"On", "on" } }, 2, 1 } };
static int s_real, s_wide;              /* what this run started with */
static int s_sel, s_sure, s_dirty = 1, s_full, s_refused; static char s_ini[MAX_PATH + 16];
static unsigned char s_eat[256];        /* keys pressed in the menu: the game hears of them only once let go */
static RECT s_hit[R_CLOSE + 1]; static int s_split; static POINT s_mouse;

static int is(int r, const char *v) { return !strcmp(row[r].o[row[r].cur].val, v); }
static int pending(void) { return is(R_FPS, "real") != s_real || is(R_WIDE, "on") != s_wide; }
static int shown(int i) { return i != R_RESTART || pending(); }

static void pick(int r, const char *v)
{
    Row *w = &row[r]; int i;
    for (i = 0; i < w->n; i++) if (!_stricmp(w->o[i].val, v)) { w->cur = i; return; }
    if (w->n < 9 && atoi(v) > 0 && strlen(v) < 16) {            /* a number of one's own, from the file */
        strcpy(s_customv[r], v); swprintf(s_custom[r], 16, L"%hs", v);
        w->o[w->n].label = s_custom[r]; w->o[w->n].val = s_customv[r]; w->cur = w->n++;
    }
}

static int on_env(const char *k, int d) { const char *e = getenv(k); return e && *e ? *e != '0' : d; }

/* After familyguy.ini has been read into the environment. */
void fg_menu_init(void)
{
    const char *e; char dir[MAX_PATH];
    if (getenv("FG_HOME")) strcpy(dir, "."); else GetCurrentDirectoryA(sizeof dir, dir);
    snprintf(s_ini, sizeof s_ini, "%s\\familyguy.ini", dir);
    swprintf(s_auto, 32, L"Auto (%dp)", GetSystemMetrics(SM_CYSCREEN));
    if ((e = getenv("RECOMP_GPU_LINES"))) pick(R_RES, e);
    s_real = on_env("FG_TRUE60", 0);
    if (s_real) pick(R_FPS, "real"); else if ((e = getenv("RECOMP_GPU_FPS"))) pick(R_FPS, e);
    s_wide = on_env("RECOMP_VIDEO_WIDESCREEN", 1); pick(R_WIDE, s_wide ? "on" : "off");
    if ((e = getenv("RECOMP_GPU_MSAA"))) pick(R_AA, e);
    if ((e = getenv("RECOMP_GPU_ANISO"))) pick(R_ANISO, e);
    if ((e = getenv("FG_OUTLINES"))) pick(R_INK, e);
    if ((e = getenv("FG_BUTTONS"))) pick(R_BTN, e);
    pick(R_RUM, on_env("FG_RUMBLE", 1) ? "on" : "off");
    fg_ink_original = is(R_INK, "original"); fg_positions = is(R_BTN, "positions"); fg_rumble_off = is(R_RUM, "off");
    { extern int (*nv2a_gpu_overlay)(int, int, nv2a_gpu_picture *); extern int tick(int, int, nv2a_gpu_picture *) __asm__("fg_menu_tick"); nv2a_gpu_overlay = tick; }
    { extern int (*xbox_FramebufferMessage)(void *, unsigned, uintptr_t, intptr_t, intptr_t *); extern int msg(void *, unsigned, uintptr_t, intptr_t, intptr_t *) __asm__("fg_menu_message"); xbox_FramebufferMessage = msg; }
}

static void save(int r)
{
    const char *v = row[r].o[row[r].cur].val;
    if (r == R_FPS) {
        WritePrivateProfileStringA("video", "real_60", is(R_FPS, "real") ? "on" : "off", s_ini);
        if (is(R_FPS, "real")) return;
    }
    if (!WritePrivateProfileStringA(row[r].sec, row[r].key, v, s_ini)) fprintf(stderr, "[MENU] could not write %s (%lu)\n", s_ini, GetLastError());
}

static void apply_gpu(void)
{
    nv2a_gpu_choice c;
    c.lines = is(R_RES, "auto") ? 0 : atoi(row[R_RES].o[row[R_RES].cur].val);
    c.samples = atoi(row[R_AA].o[row[R_AA].cur].val); c.aniso = atoi(row[R_ANISO].o[row[R_ANISO].cur].val);
    c.fps = s_real || is(R_FPS, "real") ? 0 : atoi(row[R_FPS].o[row[R_FPS].cur].val);      /* 0: as it is */
    nv2a_gpu_choose(&c);
}

static int allowed(int r, int i)
{
    if (r == R_FPS) { int f = atoi(row[r].o[i].val); return f <= 60 || f <= nv2a_gpu_refresh_rate() + 3 || i == row[r].cur; }
    if (r == R_AA) return nv2a_gpu_samples_ok(atoi(row[r].o[i].val));
    return 1;
}

static void change(int by)
{
    Row *w; int i, k;
    if (s_sel >= R_COUNT) return;
    w = &row[s_sel]; s_sure = 0; s_refused = 0;
    for (i = w->cur, k = 0; k < w->n; k++) { i = (i + by + w->n) % w->n; if (allowed(s_sel, i)) break; }
    if (i == w->cur) return;
    w->cur = i; save(s_sel); s_dirty = 1;
    fprintf(stderr, "[MENU] %s = %s\n", w->key, w->o[i].val);
    switch (s_sel) {
    case R_RES: case R_FPS: case R_AA: case R_ANISO: apply_gpu(); break;
    case R_FULL: xbox_FramebufferSetFullscreen(is(R_FULL, "on")); s_full = xbox_FramebufferIsFullscreen(); break;
    case R_INK: fg_ink_original = is(R_INK, "original"); break;
    case R_BTN: fg_positions = is(R_BTN, "positions"); break;
    case R_RUM: fg_rumble_off = is(R_RUM, "off");
        if (!fg_rumble_off) { XBOX_VIBRATION v = { 30000, 30000 }; extern void fg_pad_buzz(const XBOX_VIBRATION *); fg_pad_buzz(&v); }
        break;
    }
}

static void open_menu(int on)
{
    XBOX_VIBRATION none = { 0, 0 };
    if (on == s_open) return;
    if (on) { s_sel = 0; s_sure = 0; s_refused = 0; nv2a_gpu_smooth_on(); xbox_InputKeysClear(); xbox_InputSetState(0, &none); }
    s_wait = 1; s_open = on; s_dirty = 1;
    if (on) { GetCursorPos(&s_mouse); SetCursor(LoadCursor(NULL, IDC_ARROW)); }
    else if (xbox_FramebufferIsFullscreen()) SetCursor(NULL);       /* the window hides it only when it next moves */
    fprintf(stderr, "[MENU] %s\n", on ? "open" : "shut"); fflush(stderr);
}

static void move(int by)
{
    do s_sel = (s_sel + by + R_CLOSE + 1) % (R_CLOSE + 1); while (!shown(s_sel));
    s_sure = 0; s_dirty = 1;
}

static void accept(void)
{
    if (s_sel < R_COUNT) change(1);
    else if (s_sel == R_CLOSE) open_menu(0);
    else if (!s_sure) { s_sure = 1; s_dirty = 1; }
    else fg_restart();                                          /* comes back only if it failed */
}

/* Every message to the window, before anything else sees it. 1: dealt with, *out is the answer. */
int fg_menu_message(void *hw, unsigned m, uintptr_t w, intptr_t l, intptr_t *out)
{
    int k = (int)(w & 0xFF), again = (l >> 30) & 1, i;
    *out = 0;
    if (!s_ready) return 0;
    if (m == WM_KEYDOWN && k == VK_F1) { if (!again) open_menu(!s_open); return 1; }
    if (m == WM_KEYUP || m == WM_SYSKEYUP) { s_eat[k] = 0; return 0; }
    if (m == WM_KILLFOCUS) { memset(s_eat, 0, sizeof s_eat); return 0; }
    if (!s_open) return m == WM_KEYDOWN && again && s_eat[k];
    switch (m) {
    case WM_KEYDOWN:
        if (k == VK_F9 || k == VK_F11 || k == VK_F12) return k == VK_F9;
        s_eat[k] = 1;
        switch (k) {
        case VK_UP: case 'W': move(-1); break;
        case VK_DOWN: case 'S': move(1); break;
        case VK_LEFT: case 'A': if (!again) change(-1); break;
        case VK_RIGHT: case 'D': if (!again) change(1); break;
        case VK_RETURN: case VK_SPACE: case 'Z': if (!again) accept(); break;
        case VK_ESCAPE: case VK_BACK: case 'X': if (!again) open_menu(0); break;
        }
        return 1;
    case WM_MOUSEMOVE: case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: {
        POINT p = { GET_X_LPARAM(l), GET_Y_LPARAM(l) }, q = p;
        ClientToScreen((HWND)hw, &q);
        if (m == WM_MOUSEMOVE && q.x == s_mouse.x && q.y == s_mouse.y) return 1;        /* the window moved, not the mouse */
        s_mouse = q;
        for (i = 0; i <= R_CLOSE; i++) if (shown(i) && PtInRect(&s_hit[i], p)) break;
        if (i > R_CLOSE) return 1;
        if (i != s_sel) { s_sel = i; s_sure = 0; s_dirty = 1; }
        if (m != WM_MOUSEMOVE) { if (i < R_COUNT) change(p.x < s_split ? -1 : 1); else accept(); }
        return 1; }
    case WM_LBUTTONUP: case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_MBUTTONDOWN: case WM_MBUTTONUP: return 1;
    case WM_SETCURSOR:
        if (LOWORD(l) != HTCLIENT) return 0;
        SetCursor(LoadCursor(NULL, IDC_ARROW)); *out = TRUE; return 1;
    }
    return 0;
}

/* ---- the pad ------------------------------------------------------------- */

static void pads(void)
{
    static int was, held; static DWORD next; XBOX_GAMEPAD g; int b = 0, press; DWORD now = GetTickCount();
    memset(&g, 0, sizeof g); fg_pad_raw(&g);
    if ((g.wButtons & XBOX_GAMEPAD_DPAD_UP) || g.sThumbLY > 18000) b |= 1;
    if ((g.wButtons & XBOX_GAMEPAD_DPAD_DOWN) || g.sThumbLY < -18000) b |= 2;
    if ((g.wButtons & XBOX_GAMEPAD_DPAD_LEFT) || g.sThumbLX < -18000) b |= 4;
    if ((g.wButtons & XBOX_GAMEPAD_DPAD_RIGHT) || g.sThumbLX > 18000) b |= 8;
    if (g.bAnalogButtons[XBOX_BUTTON_A] > 60) b |= 16;
    if (g.bAnalogButtons[XBOX_BUTTON_B] > 60) b |= 32;
    if (g.wButtons & XBOX_GAMEPAD_BACK) b |= 64;
    press = b & ~was; was = b;
    if (press & 64) open_menu(!s_open);
    else if (s_open && !s_wait) {
        if (press & 3) { held = press & 3; next = now + 400; move(held & 1 ? -1 : 1); }
        else if (held && (b & held) == held) { if ((int)(now - next) >= 0) { next = now + 110; move(held & 1 ? -1 : 1); } }
        else held = 0;
        if (press & 12) change(press & 4 ? -1 : 1);
        if (press & 32) open_menu(0); else if (press & 16) accept();
    }
    if (s_wait) {                       /* until everything has been let go */
        int i, any = g.wButtons != 0 || b;
        for (i = 0; i < 8; i++) any |= g.bAnalogButtons[i] > 30;
        if (!any) s_wait = 0;
    }
}

/* ---- the picture --------------------------------------------------------- */

static struct { HDC dc; HBITMAP bmp; uint32_t *px, *base, *out; int w, h; } cv;
static HFONT f_big, f_row, f_small; static float s_u;

static int canvas(int w, int h, float u)
{
    BITMAPINFO bi; int x, y;
    float r = (h < 100 * u ? 0.5f * h : 34 * u);
    if (cv.w == w && cv.h == h && s_u == u) return 1;
    if (!cv.dc) cv.dc = CreateCompatibleDC(NULL);
    if (cv.bmp) { SelectObject(cv.dc, GetStockObject(SYSTEM_FONT)); SelectObject(cv.dc, CreateCompatibleBitmap(cv.dc, 1, 1)); DeleteObject(cv.bmp); cv.bmp = NULL; }
    free(cv.base); free(cv.out); cv.w = 0;
    memset(&bi, 0, sizeof bi); bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    cv.bmp = CreateDIBSection(cv.dc, &bi, DIB_RGB_COLORS, (void **)&cv.px, NULL, 0);
    cv.base = (uint32_t *)malloc((size_t)w * h * 4); cv.out = (uint32_t *)malloc((size_t)w * h * 4);
    if (!cv.bmp || !cv.base || !cv.out) return 0;
    DeleteObject(SelectObject(cv.dc, cv.bmp)); SetBkMode(cv.dc, TRANSPARENT);
    if (f_big) { DeleteObject(f_big); DeleteObject(f_row); DeleteObject(f_small); }
#define FONT(s, wt) CreateFontW(-(int)((s) * u + 0.5f), 0, 0, 0, wt, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI")
    f_big = FONT(25, 900); f_row = FONT(17, 700); f_small = FONT(12.5f, 600);
    /* the game's own pause panel: a dark line, an orange band, brown inside; coverage in the top byte */
    for (y = 0; y < h; y++) for (x = 0; x < w; x++) {
        float qx = fabsf(x + 0.5f - w * 0.5f) - w * 0.5f + r, qy = fabsf(y + 0.5f - h * 0.5f) - h * 0.5f + r, ax = qx > 0 ? qx : 0, ay = qy > 0 ? qy : 0;
        float d = r - sqrtf(ax * ax + ay * ay) - (qx > qy ? (qx < 0 ? qx : 0) : (qy < 0 ? qy : 0)), a, b, c; int i; uint32_t v = 0;
        static const float line[3] = { 40, 24, 12 }, band[3] = { 226, 142, 58 }, in[3] = { 128, 70, 28 };
#define STEP(e) (d - (e) < -0.5f ? 0.0f : d - (e) > 0.5f ? 1.0f : d - (e) + 0.5f)
        a = STEP(0.5f); b = STEP(3 * u); c = STEP((h < 100 * u ? 5 : 9) * u);
        for (i = 0; i < 3; i++) { float z = line[i] + (band[i] - line[i]) * b; z += (in[i] - z) * c; v |= (uint32_t)(z + 0.5f) << (16 - 8 * i); }
        cv.base[(size_t)y * w + x] = v | (uint32_t)(a * (255 - 12 * c) + 0.5f) << 24;
    }
    cv.w = w; cv.h = h; s_u = u;
    return 1;
}

static void text(HFONT f, const wchar_t *s, float x0, float y0, float x1, float y1, UINT how, COLORREF c)
{
    float u = s_u; int o = (int)(1.3f * u + 0.5f); RECT r = { (LONG)(x0 * u), (LONG)(y0 * u), (LONG)(x1 * u), (LONG)(y1 * u) }, q = r;
    SelectObject(cv.dc, f); OffsetRect(&q, o, o);
    SetTextColor(cv.dc, RGB(30, 16, 6)); DrawTextW(cv.dc, s, -1, &q, how | DT_NOPREFIX);
    SetTextColor(cv.dc, c); DrawTextW(cv.dc, s, -1, &r, how | DT_NOPREFIX);
}

static const wchar_t *help(void)
{
    if (s_refused) return L"Your graphics card could not do that, so the last setting that worked is back.";
    switch (s_sel) {
    case R_RES: return L"How sharp the picture is. Higher needs a faster graphics card.";
    case R_FPS:
        if (is(R_FPS, "real")) return s_real ? L"The game itself runs at 60. Not tested in every level." : L"The game itself runs at 60. Not tested in every level. Starts after a restart.";
        if (is(R_FPS, "30")) return L"As on the Xbox.";
        return L"The game runs at 30, and extra pictures are drawn in between.";
    case R_FULL: return L"Alt+Enter and F11 do this too.";
    case R_WIDE: return L"The game's own 16:9 picture. Off is 4:3 with black bars. Changes after a restart.";
    case R_AA: return L"Smooths jagged edges. Higher needs a faster graphics card.";
    case R_ANISO: return L"Keeps floors and walls sharp when seen at an angle.";
    case R_INK: return L"Clean: solid lines, thinner far away. Original: as on the Xbox, faded and wide.";
    case R_BTN: return L"Switch controllers: by the letter on a button, or as on an Xbox pad.";
    case R_RUM: return L"Controller vibration.";
    case R_RESTART: return s_sure ? L"Anything since your last save is lost. Press again to restart." : L"Closes the game and opens it again with the new settings.";
    }
    return L"Everything here is saved as you change it.";
}

static void paint(int menu)
{
    float u = s_u, y = 58; int i; size_t n = (size_t)cv.w * cv.h, k;
    GdiFlush(); memcpy(cv.px, cv.base, n * 4);
    if (!menu) text(f_row, L"Settings: F1, or Back ( \x2212 ) on a controller", 0, 0, cv.w / u, cv.h / u - 1, DT_CENTER | DT_VCENTER | DT_SINGLELINE, RGB(255, 255, 255));
    else {
        text(f_big, L"Settings", 0, 14, 560, 52, DT_CENTER | DT_VCENTER | DT_SINGLELINE, RGB(255, 255, 255));
        for (i = 0; i <= R_CLOSE; i++) {
            int sel = i == s_sel; COLORREF c = sel ? RGB(255, 255, 255) : RGB(236, 214, 190); wchar_t v[48];
            SetRectEmpty(&s_hit[i]);
            if (!shown(i)) continue;
            if (i == R_COUNT || (i == R_CLOSE && !shown(R_RESTART))) y += 6;
            s_hit[i].left = (LONG)(24 * u); s_hit[i].right = (LONG)(536 * u); s_hit[i].top = (LONG)(y * u); s_hit[i].bottom = (LONG)((y + 27) * u);
            if (sel) { HBRUSH b = CreateSolidBrush(RGB(84, 42, 14)); FillRect(cv.dc, &s_hit[i], b); DeleteObject(b); }
            if (i < R_COUNT) {
                text(f_row, row[i].name, 40, y, 290, y + 26, DT_VCENTER | DT_SINGLELINE, c);
                text(f_row, row[i].o[row[i].cur].label, 316, y, 510, y + 26, DT_CENTER | DT_VCENTER | DT_SINGLELINE, c);
                text(f_big, L"\x2039", 300, y, 320, y + 24, DT_CENTER | DT_VCENTER | DT_SINGLELINE, c);
                text(f_big, L"\x203A", 506, y, 526, y + 24, DT_CENTER | DT_VCENTER | DT_SINGLELINE, c);
            } else {
                wcscpy(v, i == R_CLOSE ? L"Back to the game" : s_sure ? L"Press again to restart" : L"Restart now to finish the change");
                text(f_row, v, 24, y, 536, y + 26, DT_CENTER | DT_VCENTER | DT_SINGLELINE, i == R_RESTART ? RGB(255, 222, 90) : c);
            }
            y += 27;
        }
        text(f_small, help(), 40, 376, 520, 412, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS, RGB(255, 255, 255));
        text(f_small, L"Arrows or stick: choose and change     A / Enter: next     B / Esc: close", 30, 408, 530, 430, DT_CENTER | DT_VCENTER | DT_SINGLELINE, RGB(236, 214, 190));
    }
    GdiFlush();
    for (k = 0; k < n; k++) {
        uint32_t p = cv.px[k], a = cv.base[k] >> 24;
        cv.out[k] = a << 24 | (p >> 16 & 255) * a / 255 << 16 | (p >> 8 & 255) * a / 255 << 8 | (p & 255) * a / 255;
    }
}

/* Once a refresh, from the window's thread, for a window w by h. 1: draw *p over the picture. */
int fg_menu_tick(int w, int h, nv2a_gpu_picture *p)
{
    static uint32_t serial; static int kind, lw, lh; static DWORD born; int now_kind, pw, ph; float u; nv2a_gpu_choice c;
    if (!s_ready && fg_restarted) {         /* the old window was in front; its place went to some other program's */
        HWND own = FindWindowA("XboxRecompFramebuffer", NULL);
        if (own) SetForegroundWindow(own);
    }
    if (!s_ready) { born = GetTickCount(); s_full = xbox_FramebufferIsFullscreen(); pick(R_FULL, s_full ? "on" : "off"); s_ready = 1; }
    pads();
    if (xbox_FramebufferIsFullscreen() != s_full) { s_full = !s_full; pick(R_FULL, s_full ? "on" : "off"); save(R_FULL); s_dirty = 1; }  /* Alt+Enter */
    if (nv2a_gpu_refused(&c)) {
        char t[16];
        snprintf(t, sizeof t, "%d", c.lines); pick(R_RES, c.lines ? t : "auto"); save(R_RES);
        snprintf(t, sizeof t, "%d", c.samples); pick(R_AA, t); save(R_AA); s_refused = 1; s_dirty = 1;
    }
    now_kind = s_open ? 2 : GetTickCount() - born < 9000 && !getenv("FG_NO_HINT") ? 1 : 0;
    if (!now_kind) { kind = 0; return 0; }
    u = (float)h / 480 < (float)w / 600 ? (float)h / 480 : (float)w / 600; if (u < 0.5f) u = 0.5f;
    pw = (int)((now_kind == 2 ? 560 : 390) * u); ph = (int)((now_kind == 2 ? 440 : 40) * u);
    if (s_dirty || kind != now_kind || lw != w || lh != h) {
        s_dirty = 0; kind = now_kind; lw = w; lh = h;
        if (!canvas(pw, ph, u)) { s_open = 0; return 0; }
        paint(kind == 2); serial++;
        if (kind == 2) { int i, dx = (w - pw) / 2, dy = (h - ph) / 2; for (i = 0; i <= R_CLOSE; i++) if (!IsRectEmpty(&s_hit[i])) OffsetRect(&s_hit[i], dx, dy); s_split = dx + (int)(330 * u); }
    }
    p->px = cv.out; p->w = pw; p->h = ph; p->x = (w - pw) / 2; p->y = kind == 2 ? (h - ph) / 2 : h - ph - (int)(14 * u); p->serial = serial;
    return 1;
}
#endif
