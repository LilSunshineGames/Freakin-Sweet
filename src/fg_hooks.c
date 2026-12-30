/* Family Guy Video Game! - title-specific hooks. See postgen.py. */
#include <stdio.h>
#include <stdint.h>
#include <math.h>
#include <string.h>
#include <stdlib.h>
#include "recomp/gen/recomp_types.h"
#include "kernel/nv2a_backend.h"

#define FG_D3D_DEVICE_PTR 0x000BFC78u   /* D3D__pDevice */

/* D3D pushbuffer init (XDK 5849). It allocates the word the GPU reports its
 * progress in and keeps the pointer at device+0x30. Tell the pushbuffer
 * executor where that is, or every fence wait lasts for ever. */
extern void sub_000B6B70_orig(void);
void sub_000B6B70(void)
{
    sub_000B6B70_orig();
    uint32_t dev = MEM32(FG_D3D_DEVICE_PTR);
    uint32_t sem = dev ? MEM32(dev + 0x30) : 0;
    nv2a_pb_set_semaphore_target(sem);
    fprintf(stderr, "[FG] D3D device 0x%08X, GPU fence word 0x%08X\n", dev, sem);
}

/* DirectSoundDoWork's "the DSP has crashed, restart it" path. It fires when a guard word the real DSP
 * microcode maintains is missing, which with an emulated DSP is every frame: the whole audio
 * pipeline was torn down and rebuilt, with a 10 ms stall, on each one. */
extern void sub_000FAE71_orig(void);
void sub_000FAE71(void)
{
    g_esp += 4;   /* plain ret */
}

/* Reads the console's settings into the game's own object: +0 is the picture shape (0 normal,
 * 1 letterbox, 2 wide). Set here, not through the kernel's video flags: no TV
 * is attached, so asking Direct3D for a wide signal (below) fails. Returns its this in eax. */
extern void sub_0006E2C0_orig(void);
void sub_0006E2C0(void)
{
    const char *w = getenv("RECOMP_VIDEO_WIDESCREEN");
    sub_0006E2C0_orig();
    if (w && (*w == '1' || *w == '2')) MEM32(g_eax) = 2;
}

/* Fills in Direct3D's presentation parameters. */
extern void sub_00085A30_orig(void);
void sub_00085A30(void)
{
    uint32_t o = MEM32(0x185D58), shape = o ? MEM32(o) : 0;
    if (shape == 2) MEM32(o) = 0;
    sub_00085A30_orig();
    if (shape == 2) MEM32(o) = 2;
}

/* Puts a line of text (address, length, and eight more) on the list of those to be drawn, which has its own copy of it.
 * Where it names a button in letters it may have to be another one: said in its place, then put back. */
extern void sub_000368A0_orig(void);
void sub_000368A0(void)
{
    extern int fg_prompts_line(const char *, int, char *, int);
    uint32_t a = MEM32(g_esp + 4), n = MEM32(g_esp + 8), i; char was[96], now[96]; int m;
    if (a < 0x10000 || a > 0x3FFFF00 || n >= sizeof was - 24) { sub_000368A0_orig(); return; }
    for (i = 0; i < sizeof was; i++) was[i] = (char)MEM8(a + i);
    i = (uint8_t)was[n]; was[n] = 0; m = fg_prompts_line(was, (int)n, now, sizeof now); was[n] = (char)i;
    if (!m) { sub_000368A0_orig(); return; }
    for (i = 0; i <= (uint32_t)m; i++) MEM8(a + i) = (uint8_t)now[i];
    MEM32(g_esp + 8) = (uint32_t)m;
    sub_000368A0_orig();
    for (i = 0; i <= (uint32_t)m; i++) MEM8(a + i) = (uint8_t)was[i];
}

/* Is a ball (centre, radius) in view? Every object and piece of scenery is drawn only if this says so.
 *
 * The game tests the width as 4/3 of the height even in its own 16:9 mode, whose picture is wider than
 * that (it narrows the vertical angle to 0.83 and widens the shape to 16/9), and allows for the ball's size
 * by the vertical angle only. So things vanished at the left and right edges while still on screen.
 * The test also runs before the camera's move for the frame, and in-between frames look a little to
 * either side: hence the margin. +0xD0 is tan(half the vertical angle), +0xD4 the ball's allowance. */
extern void sub_000734F0_orig(void);
void sub_000734F0(void)
{
    uint32_t cam = MEM32(0x185D78);
    float h = MEMF(cam + 0xD0), a = MEMF(cam + 0xD4), half = MEMF(cam + 0xCC) * 0.5f, wide;
    int is_wide = MEM32(MEM32(0x185D58)) == 2;
    static int original = -1, audit;
    if (original < 0) { audit = getenv("FG_CULL_AUDIT") != NULL; original = getenv("FG_CULL_ORIGINAL") != NULL; }
    if (original || !(h > 0.01f && h < 100.0f)) { sub_000734F0_orig(); return; }
    wide = is_wide ? tanf(half * 0.83f) * (16.0f / 9.0f) : h * (4.0f / 3.0f);      /* the real half width */
    MEMF(cam + 0xD0) = wide * 0.75f * 1.08f;                                      /* the test puts back the 4/3 */
    MEMF(cam + 0xD4) = sqrtf(1.0f + wide * wide) * 1.08f;
    sub_000734F0_orig();
    MEMF(cam + 0xD0) = h; MEMF(cam + 0xD4) = a;
    if (audit) {
        static long n, back; uint32_t eax_ = g_eax, ecx_ = g_ecx, edx_ = g_edx; int now = g_eax & 1, was;
        g_esp -= 12; g_ecx = MEM32(0x185DA4); sub_000734F0_orig(); was = g_eax & 1;
        g_eax = eax_; g_ecx = ecx_; g_edx = edx_;
        n++; back += now && !was;
        if (n % 20000 == 0) fprintf(stderr, "[CULL] %ld tests, %ld kept that used to vanish (half width %.3f, tested %.3f)\n", n, back, wide, h * 4 / 3);
    }
}

/* The ink outline. The game asks for one `width` pixels wide at any distance (of its 640) and fades it by
 * distance, 4/z: at 480 lines a fine line could not be drawn thinner than a pixel, only fainter. Drawn
 * sharp, that is a wide see-through halo round anything far off. Draw it solid instead, and thinner with
 * distance, so it carries about the same ink. FG_OUTLINES=original leaves it alone. */
static float s_ink;
void fg_outline_alpha(uint32_t alpha, uint32_t style, uint32_t zbits)
{
    extern volatile long fg_ink_original; int original = (int)fg_ink_original;
    float a = MEMF(alpha), base = MEMF(style + 0x20);
    (void)zbits;
    s_ink = 1.0f;
    if (original || !(a > 0.0f) || a >= 1.0f || base < 1.0f) return;
    s_ink = powf(a, 0.7f);
    MEMF(alpha) = 1.0f;
}
void fg_outline_width(uint32_t w) { MEMF(w) *= s_ink; }

/* Settings this title needs. Anything already set in the environment wins. */
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#include <mmsystem.h>
#define fg_set(k, v) do { if (!getenv(k)) _putenv_s(k, v); } while (0)
#else
#define fg_set(k, v) setenv(k, v, 0)
#endif

#ifdef _WIN32
/* familyguy.ini, written with the defaults on the first run. */
static const char ini_text[] =
"; Family Guy settings. Easier: press F1 in the game, or Back (-) on a controller.\r\n"
"; If you edit this file instead, save it, then start the game again.\r\n"
"; Delete it to get the defaults back.\r\n"
"\r\n[video]\r\n"
"; Lines drawn: auto (your monitor's), or a number: 480 is the original, 720, 1080, 1440, 2160...\r\n"
"resolution=auto\r\n"
"; Frames shown per second: 30 is the original. 60, 90, 120, 150 or 180 draw extra pictures in between, which adds\r\n"
"; input lag: buttons react a little later. F9 switches those on and off.\r\n"
"frame_rate=30\r\n"
"; EXPERIMENTAL. on: the game itself runs at 60 instead of 30, and frame_rate and F9 do nothing. Some things may act\r\n"
"; up, and not every level was tested.\r\n"
"real_60=off\r\n"
"; on: the game's own 16:9 mode. off: 4:3 with black bars.\r\n"
"widescreen=on\r\n"
"; Smooth edges: 1 (off), 2, 4 or 8\r\n"
"antialiasing=4\r\n"
"; Ink outlines: clean (solid, thinner far away) or original (faded, wide far away)\r\n"
"outlines=clean\r\n"
"; Sharper textures at an angle: 1 (off), 2, 4, 8 or 16\r\n"
"anisotropic=16\r\n"
"; Start full screen. Alt+Enter switches at any time.\r\n"
"fullscreen=off\r\n"
"; graphics card, or cpu (slow, original look, for troubleshooting)\r\n"
"renderer=gpu\r\n"
"\r\n[game]\r\n"
"; on: start without the legal notice and the logos\r\n"
"skip_intro=off\r\n"
"\r\n[controller]\r\n"
"; For Nintendo pads. labels: the button marked A is A. positions: the bottom button is A, as on an Xbox pad.\r\n"
"buttons=labels\r\n"
"rumble=on\r\n"
"; Buttons shown in the game: auto (like what you used last), xbox, nintendo, playstation or keys\r\n"
"pictures=auto\r\n"
"\r\n[mouse]\r\n"
"; on: click the game to use the mouse in it. F1 or Alt+Tab lets it go.\r\n"
"camera=on\r\n"
"; 1 to 9\r\n"
"speed=5\r\n"
"; normal, reversed or off\r\n"
"up_down=normal\r\n";

/* What came from the file, not from whoever started the game: a restart must read the file afresh. */
static const char *s_mine[24]; static int s_nmine;
static void fg_mine(const char *k, const char *v) { if (!getenv(k)) { _putenv_s(k, v); s_mine[s_nmine++] = k; } }

int fg_restarted;       /* this run took over from one that the menu ended */

/* From the menu: start again. The new one waits for this one to be gone (fg_defaults). */
void fg_restart(void)
{
    extern void recomp_exit_hook_run(const char *); WCHAR exe[MAX_PATH]; char me[16]; STARTUPINFOW si; PROCESS_INFORMATION pi; int i;
    memset(&si, 0, sizeof si); si.cb = sizeof si;
    GetModuleFileNameW(NULL, exe, MAX_PATH); snprintf(me, sizeof me, "%lu", GetCurrentProcessId());
    for (i = 0; i < s_nmine; i++) SetEnvironmentVariableA(s_mine[i], NULL);
    SetEnvironmentVariableA("FG_AFTER", me);
    if (!CreateProcessW(exe, NULL, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) { fprintf(stderr, "[MENU] could not restart (%lu)\n", GetLastError()); return; }
    AllowSetForegroundWindow(pi.dwProcessId);
    fprintf(stderr, "[MENU] restarting\n");
    recomp_exit_hook_run("restart"); fflush(stderr);
    TerminateProcess(GetCurrentProcess(), 0);
}

static void fg_ini(const char *dir)
{
    static const struct { const char *sec, *key, *env, *dflt; int onoff; } k[] = {
        { "video", "resolution", "RECOMP_GPU_LINES", "auto", 0 }, { "video", "frame_rate", "RECOMP_GPU_FPS", "30", 0 },
        { "video", "widescreen", "RECOMP_VIDEO_WIDESCREEN", "on", 1 }, { "video", "antialiasing", "RECOMP_GPU_MSAA", "4", 0 },
        { "video", "outlines", "FG_OUTLINES", "clean", 0 },
        { "video", "anisotropic", "RECOMP_GPU_ANISO", "16", 0 }, { "video", "fullscreen", "RECOMP_FULLSCREEN", "off", 1 },
        { "video", "renderer", "RECOMP_GPU", "gpu", 2 },
        { "controller", "buttons", "FG_BUTTONS", "labels", 0 }, { "controller", "rumble", "FG_RUMBLE", "on", 1 }, { "controller", "pictures", "FG_PICTURES", "auto", 0 },
        { "video", "real_60", "FG_TRUE60", "off", 1 },
        { "mouse", "camera", "FG_MOUSE", "on", 1 }, { "mouse", "speed", "FG_MOUSE_SPEED", "5", 0 }, { "mouse", "up_down", "FG_MOUSE_UPDOWN", "normal", 0 },
        { "game", "skip_intro", "FG_SKIP_INTRO", "off", 1 } };
    char path[MAX_PATH + 16], v[64]; FILE *f; size_t i;
    snprintf(path, sizeof path, "%s\\familyguy.ini", dir);
    if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES && (f = fopen(path, "wb"))) { fwrite(ini_text, 1, sizeof ini_text - 1, f); fclose(f); }
    GetPrivateProfileStringA("video", "real_60", "off", v, sizeof v, path);
    if (!_stricmp(v, "on") || !_stricmp(v, "yes") || !_stricmp(v, "true") || !strcmp(v, "1")) fg_mine("RECOMP_GPU_FPS", "30");   /* every picture is a real one: none to add between */
    for (i = 0; i < sizeof k / sizeof *k; i++) {
        GetPrivateProfileStringA(k[i].sec, k[i].key, "", v, sizeof v, path);
        if (!v[0]) { strcpy(v, k[i].dflt); WritePrivateProfileStringA(k[i].sec, k[i].key, v, path); }   /* a setting newer than the file */
        if (k[i].onoff == 1) strcpy(v, !_stricmp(v, "on") || !_stricmp(v, "yes") || !_stricmp(v, "true") || !strcmp(v, "1") ? (i == 2 ? "2" : "1") : "0");
        if (k[i].onoff == 2) strcpy(v, _stricmp(v, "cpu") ? "1" : "0");
        fg_mine(k[i].env, v);
    }
}
#endif

void fg_defaults(void)
{
#ifdef _WIN32
    char dir[MAX_PATH], *s; int home;           /* run from the exe's own folder */
    if ((s = getenv("FG_AFTER"))) {              /* a restart: the one before has to be gone first */
        HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, strtoul(s, NULL, 10));
        if (h) { WaitForSingleObject(h, 10000); CloseHandle(h); }
        _putenv_s("FG_AFTER", ""); fg_restarted = 1;
    }
    if (!getenv("FG_MULTI")) {                  /* two copies fight over the console's hard disk */
        CreateMutexA(NULL, FALSE, getenv("FG_MUTEX") ? getenv("FG_MUTEX") : "FamilyGuyRecompRunning");
        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            HWND w = FindWindowA("XboxRecompFramebuffer", NULL);
            if (w) { ShowWindow(w, SW_RESTORE); SetForegroundWindow(w); }
            else MessageBoxA(NULL, "Family Guy is already running, or still closing. Try again in a moment.", "Family Guy", MB_ICONINFORMATION);
            ExitProcess(0);
        }
    }
    SetProcessDPIAware();                       /* real pixels, not Windows' scaled-up ones */
    home = getenv("FG_HOME") != NULL;           /* started by FamilyGuyRecomp.exe, already in the folder that holds everything. */
    if (home) strcpy(dir, ".");                 /* "." and not its name: that may have letters these calls can't spell */
    if (home || (GetModuleFileNameA(NULL, dir, sizeof dir) && (s = strrchr(dir, '\\')))) {
        if (!home) { *s = 0; SetCurrentDirectoryA(dir); }
        fg_ini(dir);
        strncat(dir, "\\saves", sizeof dir - strlen(dir) - 1);
        fg_set("RECOMP_SAVE_DIR", dir);
        { extern void fg_menu_init(void); fg_menu_init(); }
    }
    timeBeginPeriod(1);                         /* else Sleep(1) can take 15 ms */
    if (!getenv("FG_CONSOLE")) {
        /* keep the last three logs: the one that matters is often not the newest */
        if (home) CreateDirectoryA("logs", NULL);
        MoveFileExA(home ? "logs\\familyguy.2.log" : "familyguy.2.log", home ? "logs\\familyguy.3.log" : "familyguy.3.log", MOVEFILE_REPLACE_EXISTING);
        MoveFileExA(home ? "logs\\familyguy.log" : "familyguy.log", home ? "logs\\familyguy.2.log" : "familyguy.2.log", MOVEFILE_REPLACE_EXISTING);
        freopen(home ? "logs\\familyguy.log" : "familyguy.log", "w", stderr); freopen("NUL", "w", stdout);
    }
    { extern void xbox_InputInit(void); xbox_InputInit(); }
    { extern void fg_ach_init(void); fg_ach_init(); }
#endif
    fg_set("RECOMP_PB_EXEC", "1");              /* run the GPU command stream */
    fg_set("RECOMP_PB_WALK", "dma");            /* follow it as the console does, however far ahead the game gets (postgen.py takes out the wait this would break) */
    fg_set("RECOMP_VBLANK", "paced");           /* 60 Hz */
    fg_set("RECOMP_DISPATCH_GATE", "1");        /* as on one CPU: no interrupt work beside game code that masks it */
    fg_set("RECOMP_AC97_READY", "1");           /* sound */
    fg_set("RECOMP_ASYNC_IO", "1");             /* video read-ahead only advances on pending reads */
    fg_set("RECOMP_CONTIG_AVOID_IMAGE", "1");   /* else the USB model reads game code as descriptors */
    fg_set("RECOMP_CONTIG_RECLAIM", "1");       /* reuse freed sound memory, else a long session runs out */
    fg_set("RECOMP_GPU", "1");                  /* draw on the graphics card */
    fg_set("RECOMP_CULL", "1");                 /* ink outlines are inverted hulls */
    fg_set("RECOMP_STRIP_ALT_WINDING", "1");
    fg_set("RECOMP_USB", "1");
    fg_set("RECOMP_KEYBOARD", "1");
    fg_set("RECOMP_FB_WINDOW", "1");
    fg_set("RECOMP_D3D_PRESENT", "1");          /* the CPU renderer's window */
    fg_set("RECOMP_PB_REPORT_MS", "10000");
}

/* The game's own steps at 60 a second instead of 30 (see true60.py). */
int fg_true60(void)
{
    static int on = -1;
    if (on < 0) { const char *e = getenv("FG_TRUE60"); on = e && atoi(e) > 0; }
    return on;
}

/* The title moves a thing by its old speed, then lets gravity change the speed, so each step carries it a
 * little too high: half a step's worth of gravity, which its levels were made for. Half as long steps lose
 * half of that (Stewie jumped 1.33 instead of 1.42). Give it back to whatever is seen to fly that way. */
#define FG_FLIERS 512
static struct { uint32_t e; float y, v; } s_fly[FG_FLIERS]; static int s_flies;
static float fg_rise(uint32_t e) { uint32_t b = MEM32(e + 0x1C8); return b > 0x10000 && b < 0x3F00000 && !(b & 3) ? MEMF(b + 0x1CC) : 0; }
static void fg_fly_before(void)
{
    uint32_t e;
    for (s_flies = 0, e = MEM32(0x172F40 + 0x2090); e && s_flies < FG_FLIERS; e = MEM32(e + 0x1A8), s_flies++) {
        s_fly[s_flies].e = e; s_fly[s_flies].y = MEMF(e + 0x174); s_fly[s_flies].v = fg_rise(e);
    }
}
static void fg_fly_after(void)
{
    float h = MEMF(0x13742C), v, dy; uint32_t e; int i = 0;
    if (!(h > 0.004f && h < 0.05f)) return;
    for (e = MEM32(0x172F40 + 0x2090); e; e = MEM32(e + 0x1A8)) {
        while (i < s_flies && s_fly[i].e != e) i++;          /* same order, unless one came or went */
        if (i == s_flies) { for (i = 0; i < s_flies && s_fly[i].e != e; i++) ; if (i == s_flies) { i = 0; continue; } }
        v = fg_rise(e); dy = MEMF(e + 0x174) - s_fly[i].y;
        if (v < s_fly[i].v - 8 * h && v > s_fly[i].v - 60 * h && fabsf(dy) > 1e-5f && fabsf(dy - s_fly[i].v * h) < 0.003f)
            MEMF(e + 0x174) += (s_fly[i].v - v) * h * 0.5f;
    }
}

/* Pooled sparks, stars and smoke move, slow, spin and age by a set amount in each update, not by the clock. With
 * twice the steps they get every other one, so they last and travel as before. (A level's own emitters, in
 * sub_0005B690, already keep to 30 updates a second by themselves.) */
static int fg_odd_step(void) { return fg_true60() && (MEM32(0x137420) & 1); }
void sub_0008E870_orig(void);
void sub_0008E870(void) { if (fg_odd_step()) { g_esp += 4; return; } sub_0008E870_orig(); }
/* And what makes one in each step would make twice as many: after a step in which it did, it sits one out. The
 * title refuses sparks here itself, to thin them out when it draws less detail. A single burst always passes. */
void sub_0005ECB0_orig(void);
void sub_0005ECB0(void)
{
    static struct { uint32_t what, from, step; } seen[64]; static int next; int i;
    if (fg_true60()) {
        uint32_t what = g_ecx, from = MEM32(g_esp), step = MEM32(0x137420);
        for (i = 0; i < 64 && !(seen[i].what == what && seen[i].from == from); i++) ;
        if (i == 64) { i = next++ & 63; seen[i].what = what; seen[i].from = from; seen[i].step = step; }
        else if (seen[i].step + 1 == step) { g_esp += 20; return; }
        else seen[i].step = step;
    }
    sub_0005ECB0_orig();
}

/* An enemy's entrance: a move is played, such as a roll out of a window, and then the fight starts. The move itself
 * carries them, and in each step they are pushed out of whatever they touch, a wall being looked for all the way from
 * where the step began. With steps half as long the fishermen at the docks never got over the window sill: each was
 * pushed back into the room. So for just that move the pushes come in every other step only, as often as in the
 * original, and the look for a wall then goes back over both steps. They still move in every step.
 * (Getting up after a knockdown is written the same way in the scripts.) */
static struct { uint32_t who, code, loop, end, start, seen, held; uint8_t from[0x30];
               int fresh, drawn; float last[3], real[3], put[3]; } s_enter[32];
static uint32_t s_now; static int s_at = -1;        /* the character whose step it is, and its place in the list */
static int entrance_at(uint32_t pc)
{
    uint32_t w = MEM32(pc), r = w >> 8 & 0xFF00u, end = pc + 4 + (w & 0xFFFFu) * 4, i;
    if ((w & 0xFF00FFC0u) != 0x7A000000u || (w & 0x3Fu) < 6) return 0;
    if (MEM32(pc + 4) != (0x80FF0000u | r) || MEM32(pc + 8) != 0x4A810u) return 0;                              /* play it */
    if ((MEM32(pc + 12) & 0xFF00FFFFu) != (0x81000000u | r) || MEM32(pc + 16) != 0x494B0u) return 0;            /* still playing? */
    if (MEM32(end - 8) != 0x47FFFF00u || end + (int16_t)MEM32(end - 4) * 4 != pc + 12 || MEM32(end - 4) >> 16 != 0x7800u) return 0;
    for (i = 0; i < 3; i++)                                                                                      /* then: fight (9) */
        if ((MEM32(end + i * 4) & 0xFF00FFFFu) == 0x3200FF09u && MEM32(end + i * 4 + 4) == 0x7E000000u) return 1;
    return 0;
}
void sub_000410B0_orig(void);
void sub_000410B0(void)       /* one character's step (ecx): its script, its movement, and what pushes it */
{
    uint32_t was = s_now, step = MEM32(0x137420), who = g_ecx; int i, was_at = s_at;
    s_now = who; s_at = -1;
    if (fg_true60()) for (i = 0; i < 32; i++) if (s_enter[i].who == who) {
        if (s_enter[i].code != MEM32(who + 0x1B8) || step - s_enter[i].seen > (s_enter[i].loop ? 2u : 1u)) { s_enter[i].who = 0; break; }
        s_at = i;
        if (step != s_enter[i].start && !((step - s_enter[i].start) & 1)) MEM32(who + 0x2CC) = 0;   /* how many pushes */
        break;
    }
    sub_000410B0_orig();
    if (s_at >= 0 && s_enter[s_at].who == who) s_enter[s_at].fresh = step == s_enter[s_at].start ? 1 : (step - s_enter[s_at].start) & 1 ? 2 : 3;
    s_now = was; s_at = was_at;
}
void sub_00040020_orig(void);
void sub_00040020(void)       /* look for walls from where the step began (+0x210) to here (+0x170), and push out */
{
    uint32_t who = g_ecx, step = MEM32(0x137420); uint8_t was[0x30]; int i = s_at;
    if (i < 0 || who != s_now || s_enter[i].who != who || !memcmp((void *)XBOX_PTR(who + 0x210), (void *)XBOX_PTR(who + 0x170), 12)) { sub_00040020_orig(); return; }
    if (s_enter[i].loop && ((step - s_enter[i].start) & 1)) {        /* the first of the two: leave it to the next */
        if (s_enter[i].held != step) { memcpy(s_enter[i].from, (void *)XBOX_PTR(who + 0x210), 0x30); s_enter[i].held = step; }
        MEM32(who + 0x2F0) = MEM32(who + 0x2F4) = 0; MEM8(who + 0x2F8) = 0; MEM32(who + 0x2FC) = 0xBF800000u; MEM16(who + 0x2D6) = 0;   /* none hit */
        g_esp += 8; return;
    }
    if (s_enter[i].held + 1 != step) { sub_00040020_orig(); return; }
    memcpy(was, (void *)XBOX_PTR(who + 0x210), 0x30); memcpy((void *)XBOX_PTR(who + 0x210), s_enter[i].from, 0x30);
    sub_00040020_orig();
    memcpy((void *)XBOX_PTR(who + 0x210), was, 0x30);
}
static void entrance(uint32_t pc)       /* a line of the script: does one start, go on or end here? */
{
    uint32_t step = MEM32(0x137420); int i, at = -1;
    for (i = 0; i < 32; i++) if (s_enter[i].who == s_now && s_enter[i].loop) {
        if (pc == s_enter[i].loop) s_enter[i].seen = step;
        else if (pc == s_enter[i].end) { s_enter[i].loop = 0; s_enter[i].seen = step; }     /* one more step, for the wall */
        return;
    }
    if (MEM32(pc) >> 24 != 0x7A || MEM32(pc + 8) != 0x4A810u || !entrance_at(pc)) return;
    for (i = 0; i < 32; i++) {
        if (s_enter[i].who == s_now) { at = i; break; }
        if (!s_enter[i].who || step - s_enter[i].seen > 2) at = i;
    }
    if (at < 0) return;
    s_enter[at].who = s_now; s_enter[at].code = MEM32(s_now + 0x1B8); s_enter[at].loop = pc + 12;
    s_enter[at].end = pc + 4 + (MEM32(pc) & 0xFFFFu) * 4; s_enter[at].start = s_enter[at].seen = step; s_enter[at].held = step - 2;
    s_enter[at].fresh = 1; s_enter[at].drawn = 0;
}
/* Only every other step ends clear of the walls, so drawn as they are they would shake against one. Between two steps
 * they are therefore shown on the straight way from one such place to the next, a 60th of a second late; before the
 * next step they are put back. The game itself never sees it. */
static void entrance_show(void)
{
    int i, k;
    for (i = 0; i < 32; i++) {
        float now[3], gap = 0; uint32_t who = s_enter[i].who; int f = s_enter[i].fresh;
        s_enter[i].fresh = 0;
        if (!who || !f || s_enter[i].code != MEM32(who + 0x1B8)) continue;
        for (k = 0; k < 3; k++) { now[k] = MEMF(who + 0x170 + k * 4); gap += fabsf(now[k] - s_enter[i].last[k]); }
        if (f == 1 || !(gap < 3)) { memcpy(s_enter[i].last, now, 12); continue; }          /* it starts here, or was set elsewhere */
        for (k = 0; k < 3; k++) {
            s_enter[i].real[k] = now[k]; s_enter[i].put[k] = f == 2 ? s_enter[i].last[k] : (s_enter[i].last[k] + now[k]) * 0.5f;
            MEMF(who + 0x170 + k * 4) = s_enter[i].put[k];
        }
        s_enter[i].drawn = 1; if (f == 3) memcpy(s_enter[i].last, now, 12);
    }
}
static void entrance_back(void)
{
    int i;
    for (i = 0; i < 32; i++) if (s_enter[i].drawn) {
        void *at = (void *)XBOX_PTR(s_enter[i].who + 0x170); s_enter[i].drawn = 0;
        if (s_enter[i].who && !memcmp(at, s_enter[i].put, 12)) memcpy(at, s_enter[i].real, 12);
    }
}

/* The level scripts count some short waits in steps. The same few lines are copied into every level, so they are
 * known by sight: pc is the line about to run; returns the line to run instead. Registers are at [sp + 0x2C]. */
uint32_t fg_script60(uint32_t pc, uint32_t sp)
{
    static int on = -1; uint32_t w, r;
    if (on < 0) on = fg_true60();
    if (!on) return pc;
    if (s_now) entrance(pc);
    w = MEM32(pc); r = w & 0x00FF0000u;
    if ((w & 0xFF00FFFFu) == 0x8B00FFFFu) {             /* a kept count goes up by one (Stewie's 8 steps) */
        if (MEM32(pc + 4) == 0x78000001u && MEM32(pc + 8) == (0x3200FF00u | r) && fg_odd_step()) return pc + 4;
    } else if ((w & 0xFF00FFFFu) == 0x8C00FFFFu) {      /* the flash of something hit: so many steps to go */
        if (MEM32(pc + 4) == 0x7800000Du && MEM32(pc + 8) == (0xD2FF0000u | r >> 8) && fg_odd_step()) return pc + 4;
    } else if (w == 0x28080801u) {                      /* a look around every 10 steps */
        if (MEM32(pc + 4) == 0xD5FF080Au && fg_odd_step()) return pc + 4;
    } else if (w == 0x33202008u && MEM32(pc + 4) == 0x29181801u) {      /* the phase of a wobble: plus 1.0 */
        MEMF(MEM32(sp + 0x2C) + 0x20 * 4) += 0.5f; return pc + 4;
    } else if ((w & 0xFF00FFFFu) == 0x42007005u) {
        /* The scripts' 'normal speed' (1, or 1.2 for PAL). A held direction in the menus takes it off its count in each
         * step, so there it is halved. It must stay whole everywhere else: the camera that shows a boss being finished
         * off gives it back to the game as its speed, and in 14 levels a halved one left all in slow motion. */
        if ((MEM32(pc + 4) & 0xFF0000FFu) == (0x0C000000u | r >> 16)) {
            MEMF(MEM32(sp + 0x2C) + (r >> 14)) = MEMF(0x173F58) * 0.5f; return pc + 4;
        }
    }
    return pc;
}

/* The level scripts ask for the right stick's two ways here, to slide the camera; the mouse's share is added to player
 * one's. If they don't ask in a step (a film, a fixed view) what the mouse did in it is dropped. */
static float s_mouse_x, s_mouse_y;
#define FG_STICK(name, at, more) extern void name##_orig(void); void name(void) { \
    float was = MEMF(at); if (more != 0 && MEM32(MEM32(g_esp + 4)) == 0) { MEMF(at) = was + more; name##_orig(); MEMF(at) = was; } else name##_orig(); }
FG_STICK(sub_0004B940, 0x174F78, s_mouse_x)
FG_STICK(sub_0004B960, 0x174F7C, s_mouse_y)

/* Reads one sound bank (ecx). A sound says how many times it plays, 0 being for ever, and carries a mark (0x20) when it
 * repeats. Of all the recorded speech, only two lines of the Sexy Party say 0, by mistake: on the Xbox, Stewie laughs
 * until that game ends. No speech should repeat, so in every bank of it 0 becomes once. The bank is kept as in the file,
 * in one piece: names ('ampz') at [+88], then each sound's count ('ampt'), then the marks ('amps') at [+74]. */
void sub_0001E650_orig(void);
void sub_0001E650(void)
{
    uint32_t bank = g_ecx, names, marks, i, n; int speech = 0;
    sub_0001E650_orig();
    names = MEM32(bank + 0x88); marks = MEM32(bank + 0x74);
    if (names < 0x10000 || marks > 0x3F00000 || marks <= names || marks - names > 0x40000) return;
    if (MEM32(names) != 0x7A706D61u || MEM32(marks) != 0x73706D61u) return;
    for (i = 8; i < 72 && MEM8(names + i); i++) if (MEM32(names + i) == 0x5F6F765Fu) speech = 1;   /* "_vo_" */
    if (!speech) return;
    for (i = names + 8 + ((MEM32(names + 4) + 1) & ~1u); i + 36 <= marks; i += 2)
        if (MEM32(i) == 0x74706D61u && MEM32(i + 4) == 28 && MEM16(i + 28) == 0) MEM16(i + 28) = 1;
    n = MEM32(marks + 8);
    if (n <= 4096 && 4 + n * 28 <= MEM32(marks + 4)) for (i = 0; i < n; i++) MEM32(marks + 12 + i * 28 + 20) &= ~0x20u;
}

/* Plays a film (edx: its name). The title passes over all of them if its own mark for that is 0 (at [0x16225C] + 5);
 * so do the ones before the title screen, and no other, if the player chose to skip them. */
void sub_0004E480_orig(void);
void sub_0004E480(void)
{
    static const char *const intro[] = { "Legal", "Logo_Fox", "Logo_2K", "Logo_HVS" };
    static int skip = -1; uint32_t name = g_edx, mark = MEM32(0x16225C) + 5; uint8_t was; int i, k;
    { extern void fg_ach_film(uint32_t); fg_ach_film(name); }
    if (skip < 0) { const char *e = getenv("FG_SKIP_INTRO"); skip = e && atoi(e) > 0; }
    if (skip) for (i = 0; i < 4; i++) {
        for (k = 0; intro[i][k] && MEM8(name + k) == (uint8_t)intro[i][k]; k++) ;
        if (intro[i][k] || MEM8(name + k)) continue;
        was = MEM8(mark); MEM8(mark) = 0; sub_0004E480_orig(); MEM8(mark) = was;
        return;
    }
    sub_0004E480_orig();
}

/* One step of the game. FG_TRACE=file: where everything is, ten times a second, to compare two runs. */
void sub_0006E730_orig(void);
void sub_0006E730(void)
{
    static FILE *f; static int first = 1; static double t0, last; static uint32_t s0; double t; uint32_t e; int n = 0;
    LARGE_INTEGER q, h;
    {   /* the settings menu is up: the world and its sound stand still, and go on being drawn */
        extern int fg_menu_open(void); extern volatile uint32_t mcpx_apu_hold_until; static int held;
        if (fg_menu_open()) { uint32_t u = (uint32_t)GetTickCount() + 250; mcpx_apu_hold_until = u ? u : 1; held = 1; g_esp += 4; return; }
        if (held) { held = 0; mcpx_apu_hold_until = 0; }
    }
#ifdef _WIN32
    { extern void fg_mouse_step(float, float *, float *); fg_mouse_step(MEMF(0x13742C), &s_mouse_x, &s_mouse_y); }
#endif
    if (fg_true60()) { entrance_back(); fg_fly_before(); }
    sub_0006E730_orig();
    if (fg_true60()) { fg_fly_after(); entrance_show(); }
    { extern void fg_ach_step(void); fg_ach_step(); }
    if (first) { const char *p = getenv("FG_TRACE"); first = 0; if (p) f = fopen(p, "w"); }
    if (!f) return;
    QueryPerformanceCounter(&q); QueryPerformanceFrequency(&h); t = (double)q.QuadPart / h.QuadPart;
    if (t0 == 0) { t0 = t; s0 = MEM32(0x137420); }
    { static uint32_t one; static int got; if (!got) { const char *p = getenv("FG_TRACE_ONE"); got = 1; if (p) one = strtoul(p, 0, 16); }
      if (one) for (e = MEM32(0x172F40 + 0x2090); e && n < 400; e = MEM32(e + 0x1A8), n++) if (e == one)
          fprintf(f, "P %.4f %.4f %.4f %.4f %.4f %d\n", t - t0, MEMF(0x137430), MEMF(e + 0x170), MEMF(e + 0x174), MEMF(e + 0x178), (int)MEM32(0x172F40 + 0x2004));
      n = 0; }
    if (t - last < 0.1) return;
    last = t;
    fprintf(f, "T %.3f game %.3f steps %u dt %.4f\n", t - t0, MEMF(0x137430), MEM32(0x137420) - s0, MEMF(0x13742C));
    for (e = MEM32(0x172F40 + 0x2090); e && n < 400; e = MEM32(e + 0x1A8), n++)
        fprintf(f, "E %X %.3f %.3f %.3f %.4f %.4f %.4f\n", e, MEMF(e + 0x170), MEMF(e + 0x174), MEMF(e + 0x178), MEMF(e + 0x140), MEMF(e + 0x144), MEMF(e + 0x148));
    fflush(f);
}
