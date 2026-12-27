/* Family Guy Video Game! - portable (Linux/macOS) launcher used for bring-up.
 * main.c is the Windows one. Same boot order as main.c. */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <ucontext.h>
#include <execinfo.h>
#include <xbox/xboxrecomp.h>
#include "recomp/gen/recomp_types.h"
#include "kernel/xbox_memory_layout.h"
#include "video/video_player.h"

#define ENTRY 0x00094D97u
extern void xbe_entry_point(void);
extern void xbox_path_init(const char *, const char *);
typedef struct MCPXAPUState MCPXAPUState;
extern MCPXAPUState *mcpx_apu_init_standalone(uint8_t *);
extern MCPXAPUState *g_apu_state;


static void fault(int sig, siginfo_t *si, void *uc)
{
    static volatile int in;
    if (xbox_PosixMmioFault(uc, (uintptr_t)si->si_addr)) return;
    if (in++) _exit(3);
    fprintf(stderr, "[CRASH] signal %d host=%p guest=0x%08X\n", sig, si->si_addr,
            (uint32_t)((uintptr_t)si->si_addr - (uintptr_t)g_xbox_mem_offset));
    fprintf(stderr, "  eax=%08X ecx=%08X edx=%08X ebx=%08X esi=%08X edi=%08X esp=%08X\n",
            g_eax, g_ecx, g_edx, g_ebx, g_esi, g_edi, g_esp);
    void *bt[40]; int n = backtrace(bt, 40);
    backtrace_symbols_fd(bt, n, 2);
    if (g_esp > 0x1000 && g_esp < 0x08000000) {
        const uint32_t *sp = (const uint32_t *)((uintptr_t)g_xbox_mem_offset + g_esp);
        fprintf(stderr, "  guest stack:");
        for (int i = 0; i < 200; i++)
            if (sp[i] >= 0x11000 && sp[i] < 0x11ACE0) fprintf(stderr, " %08X", sp[i]);
        fprintf(stderr, "\n");
    }
    _exit(2);
}

static int g_argc; static char **g_argv;
static int boot(void)
{
    const char *dir = g_argc > 1 ? g_argv[1] : "game_files";
    char path[1024];
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    snprintf(path, sizeof path, "%s/default.xbe", dir);
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return 1; }
    fseek(f, 0, SEEK_END); long n = ftell(f); rewind(f);
    void *xbe = malloc(n);
    if (fread(xbe, 1, n, f) != (size_t)n) return 1;
    fclose(f);

    struct sigaction sa; memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = fault; sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigaction(SIGSEGV, &sa, NULL); sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGFPE, &sa, NULL);  sigaction(SIGILL, &sa, NULL);

    if (!xbox_MemoryLayoutInit(xbe, n)) { fprintf(stderr, "memory layout failed\n"); return 1; }
    g_xbox_mem_offset = xbox_GetMemoryOffset();
    if (getenv("RECOMP_AC97_READY"))
        g_apu_state = mcpx_apu_init_standalone((uint8_t *)xbox_GetMemoryBase());
    xbox_kernel_init();
    { extern void xbox_OhciInit(void); xbox_OhciInit(); }   /* controller ports; needs RECOMP_USB=1 */
    xbox_path_init(dir, NULL);
    xbox_kernel_bridge_init();
    { extern void xbox_SetDeferredIoApc(int); xbox_SetDeferredIoApc(1); }   /* streamed audio marks a read pending AFTER starting it */
    g_esp = XBOX_STACK_TOP;
    recomp_dispatch_init();
    xbox_WatchdogStart();
    printf("Starting game at 0x%08X\n", ENTRY);
    xbe_entry_point();
    printf("Game returned.\n");
    xbox_kernel_shutdown();
    return 0;
}

int main(int argc, char **argv)
{
    extern void fg_defaults(void);
    fg_defaults();
    g_argc = argc; g_argv = argv;
    return xbox_HostWindowMain(boot);
}
