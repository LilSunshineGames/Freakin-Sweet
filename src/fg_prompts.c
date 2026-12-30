/* Button pictures that match what is being played with: Xbox, Nintendo or PlayStation buttons, or keys and the mouse,
 * and what each does on the Buttons and keys page. The game has its own pictures of an Xbox pad's buttons, in its
 * font and in a few textures. They are known here by a hash, and drawn over as they go to the graphics card.
 * Everything is drawn from scratch: nothing of the game's is in here. */
#ifdef _WIN32
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "fg_controls.h"
#include "kernel/nv2a_gpu_window.h"

volatile LONG fg_prompts_choice = -1;           /* PAD_* or PAD_KEYS from the menu, or -1: whatever was used last */
extern volatile LONG fg_positions;              /* fg_menu.c */
static volatile LONG s_used = PAD_KEYS;

void fg_prompts_used(int kind) { s_used = kind; }

/* ---- the game's pictures ------------------------------------------------- */

enum { T_FONT = 1, T_ONE, T_FOUR, T_ICON, T_STICK4, T_STICK2, T_STICKR, T_ROUND };
/* T_ONE: a button in a ring, alone or on a star. T_FOUR: all four, one of them lit (or -1), perhaps on a star. */
static const struct { uint64_t hash; signed char what, control, star; } pic[] = {
    { 0xfb76633b73555624, T_FONT, 0, 0 },
    { 0xd5aa7ff898f5be17, T_ONE, INPUT_A, 0 }, { 0xa4e9e13580c99e9c, T_ONE, INPUT_A, 1 }, { 0x9690ad71184ff47d, T_ONE, INPUT_B, 0 }, { 0x9091283cf79dfe41, T_ONE, INPUT_B, 1 },
    { 0x91ca78feeee94acb, T_ONE, INPUT_X, 0 }, { 0xa8311f3d78cb8faf, T_ONE, INPUT_X, 1 }, { 0x21948a7c56e47809, T_ONE, INPUT_Y, 0 }, { 0xcef1a6272ee2110c, T_ONE, INPUT_Y, 1 },
    { 0x9adfc33a61df344a, T_FOUR, -1, 0 },
    { 0x58cab54925d13f50, T_FOUR, INPUT_A, 0 }, { 0xca75a4546dd14d78, T_FOUR, INPUT_A, 1 }, { 0xbfa311388e5eb01c, T_FOUR, INPUT_B, 0 }, { 0x0cea903ef54599be, T_FOUR, INPUT_B, 1 },
    { 0xfcbb967ea44e211c, T_FOUR, INPUT_X, 0 }, { 0x2284bc0cf27cd727, T_FOUR, INPUT_X, 1 }, { 0xa36767d9a2b24ff0, T_FOUR, INPUT_Y, 0 }, { 0x43b67e287f231537, T_FOUR, INPUT_Y, 1 },
    { 0x6ff2035e463a25b0, T_ICON, INPUT_Y, 0 },
    { 0xddbf60796ee62b0b, T_STICK4, 0, 0 }, { 0xbaa4851370273d6b, T_STICK2, 0, 0 }, { 0x6ababafecfe7e6e4, T_STICKR, 0, 0 }, { 0xb5d910aaa63ef72d, T_ROUND, 0, 0 } };

/* ---- what to show for a control ------------------------------------------ */

typedef struct { int style, pad, vk; } Src;     /* style: PAD_*; pad: a P_*; vk: a key, when style is PAD_KEYS */

static int style(void)
{
    LONG c = fg_prompts_choice;
    if (c < 0) c = s_used;
    return c < 0 || c > PAD_KEYS ? PAD_XBOX : (int)c;
}

static int is_mouse(int vk) { return vk == VK_LBUTTON || vk == VK_RBUTTON || vk == VK_MBUTTON || vk == VK_XBUTTON1 || vk == VK_XBUTTON2; }

static Src source(int control)
{
    Src s = { style(), P_NONE, 0 };
    if (s.style == PAD_KEYS) {
        int a = fg_controls_key(control, 0), b = fg_controls_key(control, 1);
        if (is_mouse(a) != is_mouse(b) && a && b) s.vk = is_mouse(a) == (fg_mouse_on != 0) ? a : b;     /* the mouse, if it is in use */
        else s.vk = a ? a : b;
    } else s.pad = fg_controls_pad(control);
    return s;
}

/* The game's own picture will do. */
static int same(int control)
{
    static const unsigned char own[][2] = { { INPUT_A, P_A }, { INPUT_B, P_B }, { INPUT_X, P_X }, { INPUT_Y, P_Y }, { INPUT_LEFT_TRIGGER, P_LT }, { INPUT_RIGHT_TRIGGER, P_RT } };
    size_t i; Src s = source(control);
    for (i = 0; i < sizeof own / sizeof *own; i++) if (own[i][0] == control) return s.style == PAD_XBOX && s.pad == own[i][1];
    return s.style != PAD_KEYS;
}

/* ---- drawing, FINE times as large, then averaged down -------------------- */

enum { FINE = 8, BIG = 128 * FINE };
static struct { HDC dc; uint32_t *px; unsigned char *on; int w, h; } cv;

static int canvas(int w, int h)
{
    int y;
    if (!cv.dc) {
        BITMAPINFO bi; HBITMAP b;
        memset(&bi, 0, sizeof bi); bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = BIG; bi.bmiHeader.biHeight = -BIG;
        bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
        if (!(cv.on = (unsigned char *)malloc((size_t)BIG * BIG)) || !(cv.dc = CreateCompatibleDC(NULL))) return 0;
        if (!(b = CreateDIBSection(cv.dc, &bi, DIB_RGB_COLORS, (void **)&cv.px, NULL, 0))) { DeleteDC(cv.dc); cv.dc = NULL; free(cv.on); return 0; }
        SelectObject(cv.dc, b); SetBkMode(cv.dc, TRANSPARENT);
    }
    cv.w = w * FINE; cv.h = h * FINE;
    for (y = 0; y < cv.h; y++) memset(cv.on + (size_t)y * BIG, 0, cv.w);
    return 1;
}

static uint32_t mix(uint32_t a, uint32_t b, float t)
{
    uint32_t v = 0; int c;
    t = fmaxf(0, fminf(1, t));
    for (c = 0; c < 24; c += 8) v |= (uint32_t)((float)(a >> c & 255) + ((float)(b >> c & 255) - (float)(a >> c & 255)) * t + 0.5f) << c;
    return v;
}

static void dot(int x, int y, uint32_t c) { if (x >= 0 && y >= 0 && x < cv.w && y < cv.h) { cv.px[(size_t)y * BIG + x] = c; cv.on[(size_t)y * BIG + x] = 1; } }

/* A box with round corners (a circle, when r is half of it), one colour at the top and another at the bottom. */
static void box(float cx, float cy, float hw, float hh, float r, uint32_t top, uint32_t bottom)
{
    int x, y;
    cx *= FINE; cy *= FINE; hw *= FINE; hh *= FINE; r *= FINE;
    r = fminf(r, fminf(hw, hh));
    for (y = (int)(cy - hh); y <= (int)(cy + hh); y++) {
        uint32_t c = mix(top, bottom, (y - cy + hh) / (2 * hh));
        for (x = (int)(cx - hw); x <= (int)(cx + hw); x++) {
            float qx = fabsf(x + 0.5f - cx) - hw + r, qy = fabsf(y + 0.5f - cy) - hh + r;
            if (qx <= r && qy <= r && (qx <= 0 || qy <= 0 || qx * qx + qy * qy <= r * r)) dot(x, y, c);
        }
    }
}

static void poly(const float *p, int n, uint32_t top, uint32_t bottom)          /* at most 32 corners */
{
    float y0 = 1e9f, y1 = -1e9f, at[32], t; int i, j, k, x, y;
    for (i = 0; i < n; i++) { y0 = fminf(y0, p[2 * i + 1]); y1 = fmaxf(y1, p[2 * i + 1]); }
    for (y = (int)(y0 * FINE); y <= (int)(y1 * FINE); y++) {
        float fy = (y + 0.5f) / FINE; uint32_t c = mix(top, bottom, (fy - y0) / (y1 - y0)); int m = 0;
        for (i = 0, j = n - 1; i < n; j = i++)
            if ((p[2 * i + 1] > fy) != (p[2 * j + 1] > fy)) {
                t = ((p[2 * j] - p[2 * i]) * (fy - p[2 * i + 1]) / (p[2 * j + 1] - p[2 * i + 1]) + p[2 * i]) * FINE;
                for (k = m++; k > 0 && at[k - 1] > t; k--) at[k] = at[k - 1];
                at[k] = t;
            }
        for (k = 0; k + 1 < m; k += 2) for (x = (int)ceilf(at[k] - 0.5f); x < at[k + 1] - 0.5f; x++) dot(x, y, c);
    }
}

static void stroke(float x0, float y0, float x1, float y1, float w, uint32_t c)
{
    float dx = x1 - x0, dy = y1 - y0, l = sqrtf(dx * dx + dy * dy); float p[8];
    if (l <= 0) return;
    dx *= w / 2 / l; dy *= w / 2 / l;
    p[0] = x0 - dy; p[1] = y0 + dx; p[2] = x1 - dy; p[3] = y1 + dx; p[4] = x1 + dy; p[5] = y1 - dx; p[6] = x0 + dy; p[7] = y0 - dx;
    poly(p, 4, c, c); box(x0, y0, w / 2, w / 2, w / 2, c, c); box(x1, y1, w / 2, w / 2, w / 2, c, c);
}

/* Words, as large as fit in hw by hh around a point, on something already drawn. line: an outline this wide, or 0. */
static void words(const wchar_t *s, float cx, float cy, float hw, float hh, uint32_t ink, float line, uint32_t edge)
{
    int size = (int)(hh * 2 * FINE / 0.72f), wide = 0, i, n = (int)wcslen(s), x, y; float most = hw * 2 * FINE; HFONT f = NULL, old = NULL; TEXTMETRICW tm; SIZE z = { 0, 0 };
    for (i = 0; i < 6; i++) {           /* first narrower, then smaller */
        f = CreateFontW(-size, wide, 0, 0, 900, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, NONANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Arial");
        if (!f) return;
        old = (HFONT)SelectObject(cv.dc, f); GetTextMetricsW(cv.dc, &tm); GetTextExtentPoint32W(cv.dc, s, n, &z);
        if (z.cx <= most || i == 5) break;
        SelectObject(cv.dc, old); DeleteObject(f);
        if (!i) wide = (int)(tm.tmAveCharWidth * fmaxf(most / z.cx, 0.80f)); else { float k = most / z.cx * 0.98f; size = (int)(size * k); wide = (int)(wide * k); }
    }
    x = (int)(cx * FINE - z.cx * 0.5f); y = (int)(cy * FINE + size * 0.36f) - tm.tmAscent;       /* capitals are 0.72 of the size: middle them */
    if (line > 0) {
        SetTextColor(cv.dc, RGB(edge >> 16 & 255, edge >> 8 & 255, edge & 255));
        for (i = 0; i < 24; i++) TextOutW(cv.dc, x + (int)lrintf(cosf(i * 0.2618f) * line * FINE), y + (int)lrintf(sinf(i * 0.2618f) * line * FINE), s, n);
    }
    SetTextColor(cv.dc, RGB(ink >> 16 & 255, ink >> 8 & 255, ink & 255)); TextOutW(cv.dc, x, y, s, n);
    GdiFlush(); SelectObject(cv.dc, old); DeleteObject(f);
}

/* Into the texture, its corner at x0, y0. all: empty the space first. up: the font is kept upside down. */
static void put(uint32_t *px, uint32_t w, int x0, int y0, int all, int up)
{
    int x, y, i, j, tw = cv.w / FINE, th = cv.h / FINE;
    for (y = 0; y < th; y++) for (x = 0; x < tw; x++) {
        uint32_t *o = &px[(size_t)(y0 + (up ? th - 1 - y : y)) * w + x0 + x], r = 0, g = 0, b = 0, n = 0, a;
        for (j = 0; j < FINE; j++) for (i = 0; i < FINE; i++) {
            size_t k = (size_t)(y * FINE + j) * BIG + x * FINE + i;
            if (cv.on[k]) { n++; r += cv.px[k] >> 16 & 255; g += cv.px[k] >> 8 & 255; b += cv.px[k] & 255; }
        }
        if (!n) { if (all) *o = 0; continue; }
        r /= n; g /= n; b /= n; a = n * 255 / (FINE * FINE);
        if (!all && a < 255) {          /* over what is there */
            uint32_t v = *o, oa = (v >> 24) * (255 - a) / 255, t = a + oa;
            r = (r * a + (v >> 16 & 255) * oa) / t; g = (g * a + (v >> 8 & 255) * oa) / t; b = (b * a + (v & 255) * oa) / t; a = t;
        }
        *o = a << 24 | r << 16 | g << 8 | b;
    }
}

/* ---- one button ---------------------------------------------------------- */

enum { PLAIN, RING, GREY };             /* as in text, or in the minigames' gold ring, or one of the four that isn't lit */

static void arrow(float cx, float cy, float r, int way, uint32_t c)     /* 0 up, 1 down, 2 left, 3 right */
{
    static const float a[14] = { 0, -1, 0.9f, 0, 0.35f, 0, 0.35f, 0.9f, -0.35f, 0.9f, -0.35f, 0, -0.9f, 0 }; float p[14]; int i;
    for (i = 0; i < 7; i++) {
        float x = a[2 * i] * r, y = a[2 * i + 1] * r;
        p[2 * i] = cx + (way == 0 ? x : way == 1 ? -x : way == 2 ? y : -y); p[2 * i + 1] = cy + (way == 0 ? y : way == 1 ? -y : way == 2 ? -x : x);
    }
    poly(p, 7, c, c);
}

/* The shape under a label: black line, and in the ring gold and then dark red. Answers how far in the face is. */
static float base(float cx, float cy, float hw, float hh, float r, int how, int key)
{
    float in = hh * 0.075f;
    if (in < 1) in = 1;
    box(cx, cy, hw, hh, r, 0, 0);
    if (how == RING) {
        float gold = hh * (key ? 0.14f : 0.17f), red = hh * (key ? 0.05f : 0.11f);
        box(cx, cy, hw - in, hh - in, r - in, 0xFFD21C, 0xF6A800); in += gold;
        box(cx, cy, hw - in, hh - in, r - in, 0x7A0A08, 0xC22A20); in += red;
    } else if (how == GREY && !key) {
        box(cx, cy, hw - in, hh - in, r - in, 0x9A9A9A, 0x767676); in += hh * 0.22f;
    }
    return in;
}

static const wchar_t *pad_word(int style_, int p)
{
    static const wchar_t *const n[3][P_COUNT] = {
        { L"\x2013", L"A", L"B", L"X", L"Y", L"LB", L"RB", L"LT", L"RT", 0, 0, 0, 0, 0, L"LS", L"RS", L"Ex", L"P1", L"P2", L"P3", L"P4", L"TP" },
        { L"\x2013", L"A", L"B", L"X", L"Y", L"L", L"R", L"ZL", L"ZR", 0, 0, 0, 0, L"+", L"LS", L"RS", L"Cap", L"SR", L"SL", L"SR", L"SL", L"TP" },
        { L"\x2013", 0, 0, 0, 0, L"L1", L"R1", L"L2", L"R2", 0, 0, 0, 0, 0, L"L3", L"R3", L"Mic", L"P1", L"P2", L"P3", L"P4", L"TP" } };
    return n[style_][p];
}

static void pad_button(Src s, float cx, float cy, float hw, float hh, int how)
{
    static const unsigned char other[5] = { 0, P_B, P_A, P_Y, P_X };
    static const uint32_t xb[5][2] = { { 0x4A4A4A, 0x202020 }, { 0x6FCB1E, 0x3C8A0A }, { 0xE0523A, 0x96200F }, { 0x3F9BEE, 0x1257B4 }, { 0xF0DC28, 0xB49A08 } },
        ps[5] = { 0, 0x8FB8F0, 0xF07068, 0xE89AD0, 0x4CD8A8 };
    int p = s.pad, round = !(p >= P_LB && p <= P_RT); const wchar_t *t; float r = hw < hh ? hw : hh, in, f; uint32_t top = 0x565656, low = 0x1E1E1E, ink = 0xFFFFFF;
    if (s.style == PAD_NINTENDO && fg_positions && p >= P_A && p <= P_Y) p = other[p];
    if (s.style == PAD_XBOX && p >= P_A && p <= P_Y) { top = xb[p][0]; low = xb[p][1]; }
    if (how == GREY) { top = 0x8A8A8A; low = 0x5A5A5A; ink = 0xE8E8E8; }
    if (round) hw = hh = r; else if (how != PLAIN) { hw = r * 1.08f; hh = r * 0.92f; }
    in = base(cx, cy, hw, hh, round ? r : r * 0.45f, how, !round);
    box(cx, cy, hw - in, hh - in, round ? r : r * 0.45f - in, top, low);
    f = (round ? r : hh) - in;
    if (s.style == PAD_PLAYSTATION && p >= P_A && p <= P_Y) {
        float q = f * 0.52f, w = f * 0.17f; uint32_t c = how == GREY ? ink : ps[p]; if (w < 1.3f) w = 1.3f;
        switch (p) {
        case P_A: stroke(cx - q, cy - q, cx + q, cy + q, w, c); stroke(cx - q, cy + q, cx + q, cy - q, w, c); break;
        case P_B: q *= 1.15f; box(cx, cy, q + w / 2, q + w / 2, q + w, c, c);
            box(cx, cy, q - w / 2, q - w / 2, q, mix(top, low, 0.25f), mix(top, low, 0.75f)); break;
        case P_X: q *= 0.95f; stroke(cx - q, cy - q, cx + q, cy - q, w, c); stroke(cx + q, cy - q, cx + q, cy + q, w, c); stroke(cx + q, cy + q, cx - q, cy + q, w, c); stroke(cx - q, cy + q, cx - q, cy - q, w, c); break;
        case P_Y: q *= 1.15f; stroke(cx, cy - q * 1.05f, cx + q, cy + q * 0.7f, w, c); stroke(cx + q, cy + q * 0.7f, cx - q, cy + q * 0.7f, w, c); stroke(cx - q, cy + q * 0.7f, cx, cy - q * 1.05f, w, c); break;
        }
        return;
    }
    if (p >= P_UP && p <= P_RIGHT) { arrow(cx, cy, f * 0.68f, p - P_UP, ink); return; }
    if (!(t = pad_word(s.style, p))) {           /* Start and Options: three lines */
        int i; for (i = -1; i < 2; i++) stroke(cx - f * 0.45f, cy + i * f * 0.36f, cx + f * 0.45f, cy + i * f * 0.36f, f * 0.16f, ink);
        return;
    }
    words(t, cx, cy, (round ? f * (wcslen(t) > 1 ? 0.82f : 0.75f) : hw - in - 1), f * (wcslen(t) > 1 ? 0.50f : 0.62f), ink, how == GREY ? 0 : hh * 0.06f, 0);
}

static void mouse(int vk, float cx, float cy, float hh, int how)
{
    float in = hh * 0.09f, hw = hh * 0.74f, mid = cy - hh * 0.12f, x, y; int i, j; uint32_t hot = how == GREY ? 0xF6F6F6 : 0xE8321E, top = how == GREY ? 0x7C7C7C : 0xFFFFFF, low = how == GREY ? 0x5C5C5C : 0xC4C8D0;
    if (in < 1.1f) in = 1.1f;
    box(cx, cy, hw, hh, hw * 0.92f, 0, 0);
    if (how == RING) { box(cx, cy, hw - in, hh - in, hw * 0.92f - in, 0xFFD21C, 0xF6A800); in += hh * 0.12f; box(cx, cy, hw - in, hh - in, hw * 0.92f - in, 0, 0); in += 1; }
    box(cx, cy, hw - in, hh - in, hw * 0.92f - in, top, low);
    /* the pressed button in red, and the lines between the parts */
    for (j = (int)((cy - hh) * FINE); j < (int)(mid * FINE); j++) for (i = (int)((cx - hw) * FINE); i < (int)((cx + hw) * FINE); i++) {
        float ex, ey, r = hw * 0.92f - in;
        x = (i + 0.5f) / FINE - cx; y = (j + 0.5f) / FINE - cy; ex = fabsf(x) - (hw - in) + r; ey = fabsf(y) - (hh - in) + r;
        if (ex > r || ey > r || (ex > 0 && ey > 0 && ex * ex + ey * ey > r * r)) continue;
        if ((vk == VK_LBUTTON && x < 0) || (vk == VK_RBUTTON && x > 0)) dot(i, j, hot);
    }
    x = hh * 0.045f; if (x < 0.5f) x = 0.5f;
    box(cx, mid, hw - in, x, 0, 0, 0); box(cx, (cy - hh + in + mid) / 2, x, (mid - cy + hh - in) / 2, 0, 0, 0);
    box(cx, cy - hh * 0.50f, hh * 0.15f + x, hh * 0.24f, hh * 0.15f, 0, 0);
    box(cx, cy - hh * 0.50f, hh * 0.15f - x * 0.6f, hh * 0.24f - x * 1.6f, hh * 0.12f, vk == VK_MBUTTON ? hot : 0x9098A4, vk == VK_MBUTTON ? hot : 0x707884);
    if (vk == VK_XBUTTON1 || vk == VK_XBUTTON2) words(vk == VK_XBUTTON1 ? L"4" : L"5", cx, cy + hh * 0.36f, hw * 0.5f, hh * 0.26f, hot, 0, 0);
}

static const wchar_t *key_word(int vk, wchar_t t[24])
{
    static const struct { unsigned char vk; const wchar_t *n; } k[] = { { VK_BACK, L"Bksp" }, { VK_LSHIFT, L"Shift" }, { VK_RSHIFT, L"Shift" }, { VK_LCONTROL, L"Ctrl" }, { VK_RCONTROL, L"Ctrl" },
        { VK_PRIOR, L"PgUp" }, { VK_NEXT, L"PgDn" }, { VK_INSERT, L"Ins" }, { VK_DELETE, L"Del" }, { VK_CAPITAL, L"Caps" }, { VK_MULTIPLY, L"*" }, { VK_ADD, L"+" }, { VK_SUBTRACT, L"\x2212" }, { VK_DECIMAL, L"." }, { VK_DIVIDE, L"/" } };
    size_t i;
    for (i = 0; i < sizeof k / sizeof *k; i++) if (k[i].vk == vk) return k[i].n;
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) { swprintf(t, 24, L"Num%d", vk - VK_NUMPAD0); return t; }
    return fg_key_name(vk, t);
}

/* A key. It gets as wide as wide for a long name. */
static void key(int vk, float cx, float cy, float wide, float hh, int how)
{
    wchar_t t[24]; const wchar_t *n = key_word(vk, t); int l = (int)wcslen(n), way = vk == VK_UP ? 0 : vk == VK_DOWN ? 1 : vk == VK_LEFT ? 2 : vk == VK_RIGHT ? 3 : -1;
    float hw = way >= 0 || l < 2 ? hh : hh * (0.75f + 0.27f * l), r = hh * 0.36f, in, lip = hh * 0.13f; uint32_t ink = how == GREY ? 0x2A2A2A : 0x181818;
    if (hw > wide) hw = wide;
    if (hw < hh && l > 1) hh = hw > hh * 0.8f ? hw : hh * 0.8f;
    in = base(cx, cy, hw, hh, r, how, 1);
    /* the side of the key, and its top a little higher */
    box(cx, cy, hw - in, hh - in, r - in, how == GREY ? 0x686868 : 0xB0B4BC, how == GREY ? 0x505050 : 0x8A8E98);
    box(cx, cy - lip / 2, hw - in, hh - in - lip / 2, r - in, how == GREY ? 0xA8A8A8 : 0xFFFFFF, how == GREY ? 0x8C8C8C : 0xDCDFE6);
    if (way >= 0) arrow(cx, cy - lip / 2, (hh - in) * 0.6f, way, ink);
    else words(n, cx, cy - lip / 2, hw - in - hh * 0.05f - 0.6f, (hh - in - lip / 2) * (l > 1 ? 0.52f : 0.66f), ink, 0, 0);
}

static void button(int control, float cx, float cy, float wide, float hh, int how)
{
    Src s = source(control);
    if (s.style != PAD_KEYS) pad_button(s, cx, cy, wide, hh, how);
    else if (is_mouse(s.vk)) mouse(s.vk, cx, cy, hh, how);
    else key(s.vk, cx, cy, wide, hh, how);
}

/* ---- the pictures -------------------------------------------------------- */

static void star(float cx, float cy, float r)
{
    float p[56]; int i, k;
    for (k = 0; k < 2; k++) {
        for (i = 0; i < 28; i++) {
            float a = i * 6.2831853f / 28 + 0.11f, d = i & 1 ? r * 0.70f : r * (i % 4 ? 0.95f : 1.12f);
            if (k) d -= i & 1 ? 1.2f : 3.2f;
            p[2 * i] = cx + cosf(a) * d; p[2 * i + 1] = cy + sinf(a) * d;
        }
        poly(p, 28, k ? 0xFFE81E : 0xA85A00, k ? 0xFFC408 : 0xA85A00);
    }
}

static void font(uint32_t *px, uint32_t w)
{
    static const struct { short control, x, y, w, h; } g[] = { { INPUT_A, 0, 477, 33, 32 }, { INPUT_Y, 36, 477, 33, 32 }, { INPUT_B, 72, 477, 33, 32 }, { INPUT_X, 108, 477, 33, 32 },
        { INPUT_LEFT_TRIGGER, 69, 440, 30, 24 }, { INPUT_RIGHT_TRIGGER, 162, 440, 30, 24 } };
    size_t i;
    for (i = 0; i < sizeof g / sizeof *g; i++) if (!same(g[i].control) && canvas(g[i].w, g[i].h)) {
        button(g[i].control, g[i].w * 0.5f, g[i].h * 0.5f, g[i].w * 0.5f, g[i].h * 0.5f, PLAIN);
        put(px, w, g[i].x, g[i].y, 1, 1);
    }
}

static void four(int lit, int on_star)
{
    static const struct { int control; float x, y; } at[] = { { INPUT_Y, 63.5f, 38.5f }, { INPUT_X, 32.5f, 64.5f }, { INPUT_B, 94.5f, 64.5f }, { INPUT_A, 63.5f, 89.5f } };
    int keys = style() == PAD_KEYS, i; float hh = keys ? 15 : 17.5f, wide = keys ? 25 : 17.5f;
    for (i = 0; i < 4; i++) if (at[i].control != lit) button(at[i].control, at[i].x, at[i].y, wide, hh, GREY);
    for (i = 0; i < 4; i++) if (at[i].control == lit) {
        if (on_star) star(at[i].x, at[i].y, 31);
        button(lit, at[i].x, at[i].y, wide + (keys ? 2 : 0), hh + (keys ? 2 : 0), RING);
    }
}

static int known(uint64_t hash, uint32_t w, uint32_t h)
{
    size_t i;
    if (w < 64 || w > 256 || h < 64 || h > 512) return 0;
    for (i = 0; i < sizeof pic / sizeof *pic; i++) if (pic[i].hash == hash) return (int)i + 1;
    return 0;
}

static void draw(int number, uint32_t *px, uint32_t w, uint32_t h)
{
    int c = pic[number - 1].control, st = pic[number - 1].star, what = pic[number - 1].what;
    if (what == T_FONT) { if (w == 256 && h == 512) font(px, w); return; }
    if (what == T_FOUR) {
        if ((same(INPUT_A) && same(INPUT_B) && same(INPUT_X) && same(INPUT_Y)) || !canvas(w, h)) return;
        four(c, st); put(px, w, 0, 0, 1, 0); return;
    }
    if (what == T_ONE || what == T_ICON) {
        if (same(c) || !canvas(w, h)) return;
        if (st) box(63.5f, 63.5f, 23.5f, 23.5f, 23.5f, 0xFFDC1E, 0xFFC810);           /* hides the button under it */
        if (what == T_ONE) button(c, 63.5f, 63.5f, 34, 23, RING); else button(c, 32, 32, 31.5f, 31.5f, PLAIN);
        put(px, w, 0, 0, !st, 0); return;
    }
    if (style() != PAD_KEYS || !canvas(w, h)) return;           /* a stick is a stick on every pad */
    if (what == T_ROUND) {                                      /* the arrow that goes round them stays */
        uint32_t x, y;
        for (y = 38; y < 90; y++) for (x = 38; x < 90; x++) if ((x - 63.5f) * (x - 63.5f) + (y - 63.5f) * (y - 63.5f) < 25.5f * 25.5f) px[(size_t)y * w + x] = 0;
        button(INPUT_LSTICK_UP, 63.5f, 48.5f, 8.5f, 8.5f, PLAIN); button(INPUT_LSTICK_LEFT, 48.5f, 63.5f, 8.5f, 8.5f, PLAIN);
        button(INPUT_LSTICK_DOWN, 63.5f, 78.5f, 8.5f, 8.5f, PLAIN); button(INPUT_LSTICK_RIGHT, 78.5f, 63.5f, 8.5f, 8.5f, PLAIN);
        put(px, w, 0, 0, 0, 0); return;
    }
    if (what == T_STICK4) {
        button(INPUT_LSTICK_UP, 63.5f, 48, 15, 15, RING); button(INPUT_LSTICK_LEFT, 32.5f, 79, 15, 15, RING);
        button(INPUT_LSTICK_DOWN, 63.5f, 79, 15, 15, RING); button(INPUT_LSTICK_RIGHT, 94.5f, 79, 15, 15, RING);
    } else if (what == T_STICK2) {
        button(INPUT_LSTICK_LEFT, 40, 63.5f, 21, 21, RING); button(INPUT_LSTICK_RIGHT, 87, 63.5f, 21, 21, RING);
    } else {
        uint32_t x, y;                                          /* only its arrow stays */
        for (y = 0; y < h; y++) for (x = 0; x < 75; x++) px[(size_t)y * w + x] = 0;
        button(INPUT_LSTICK_RIGHT, 52, 32, 22, 22, RING); put(px, w, 0, 0, 0, 0); return;
    }
    put(px, w, 0, 0, 1, 0);
}

/* ---- what the game says in words ------------------------------------------ */

static int spelled(int control, char *out, int most)
{
    static const char *const ps[5] = { "", "CROSS", "CIRCLE", "SQUARE", "TRIANGLE" }, *const way[4] = { "UP", "DOWN", "LEFT", "RIGHT" };
    Src s = source(control); wchar_t t[24]; const wchar_t *w = NULL; const char *a = NULL; int i;
    if (s.style == PAD_KEYS) { if (s.vk) w = is_mouse(s.vk) ? fg_key_name(s.vk, t) : key_word(s.vk, t); }
    else if (s.style == PAD_PLAYSTATION && s.pad >= P_A && s.pad <= P_Y) a = ps[s.pad];
    else if (s.pad >= P_UP && s.pad <= P_RIGHT) a = way[s.pad - P_UP];
    else if (s.pad == P_START && s.style != PAD_NINTENDO) a = s.style == PAD_PLAYSTATION ? "OPTIONS" : "START";
    else if (s.pad) w = pad_word(s.style, s.pad);
    if (!a && !w) return 0;
    for (i = 0; a ? a[i] : w[i]; i++) {
        int c = a ? a[i] : w[i];
        if (c <= 32 ? c != 32 : c > 126) return 0;          /* the game's font has no such letter */
        if (i + 1 >= most) return 0;
        out[i] = (char)(c >= 'a' && c <= 'z' ? c - 32 : c);
    }
    out[i] = 0;
    return i;
}

/* A line about to be shown: other words for it, or 0. Two of the game's name a control in letters. */
int fg_prompts_line(const char *line, int n, char *out, int most)
{
    static const char start[] = "START", stick[] = "right thumbstick"; char with[24]; const char *old, *p; int k, l, m;
    if (n < 5 || n >= most) return 0;
    if ((p = strstr(line, start)) && strstr(line, "Press ")) { old = start; if (!spelled(INPUT_START, with, sizeof with)) return 0; }
    else if ((p = strstr(line, stick)) && style() == PAD_KEYS && fg_mouse_on) { old = stick; strcpy(with, "mouse"); }
    else return 0;
    k = (int)(p - line); l = (int)strlen(old); m = (int)strlen(with);
    if (!strcmp(old, with) || n - l + m >= most) return 0;
    memcpy(out, line, k); memcpy(out + k, with, m); memcpy(out + k + m, p + l, n - k - l); out[n - l + m] = 0;
    return n - l + m;
}

/* Once a refresh, from the window's thread: has anything the pictures show changed? */
void fg_prompts_tick(void)
{
    static const unsigned char used[] = { INPUT_A, INPUT_B, INPUT_X, INPUT_Y, INPUT_LEFT_TRIGGER, INPUT_RIGHT_TRIGGER, INPUT_LSTICK_UP, INPUT_LSTICK_DOWN, INPUT_LSTICK_LEFT, INPUT_LSTICK_RIGHT };
    static uint32_t was; static int first = 1; uint32_t now = (uint32_t)style() * 31 + (fg_positions != 0); size_t i;
    for (i = 0; i < sizeof used; i++) { Src s = source(used[i]); now = now * 16777619u ^ (uint32_t)(s.vk << 8 | s.pad); }
    if (now == was && !first) return;
    if (!first) InterlockedIncrement(&nv2a_texture_turn);
    fprintf(stderr, "[PROMPTS] %s\n", style() == PAD_KEYS ? "keyboard and mouse" : style() == PAD_NINTENDO ? "Nintendo" : style() == PAD_PLAYSTATION ? "PlayStation" : "Xbox"); fflush(stderr);
    was = now; first = 0;
}

void fg_prompts_init(void) { nv2a_texture_known = known; nv2a_texture_draw = draw; }
#endif
