/* What a title can ask of the Direct3D 11 back end and its window while it runs (nv2a_gpu_d3d11.inc, fb_present.c). */
#ifndef NV2A_GPU_WINDOW_H
#define NV2A_GPU_WINDOW_H
#include <stdint.h>

/* A picture to lay over the title's: B8G8R8A8, colour already multiplied by alpha. A new serial means new pixels. */
typedef struct { const uint32_t *px; int x, y, w, h; uint32_t serial; } nv2a_gpu_picture;
/* Called once a refresh by the window's thread with the window's size; nonzero: draw it. */
extern int (*nv2a_gpu_overlay)(int w, int h, nv2a_gpu_picture *p);

/* Textures a title wants to change on their way to the graphics card. `known` gets each new texture's hash (over its bytes
 * in the console's memory, every mip level) and answers its number, or 0. `draw` then gets the biggest level, one
 * 0xAARRGGBB a texel, to draw over; it is asked again whenever nv2a_texture_turn has moved. Both on the game's thread. */
extern int (*nv2a_texture_known)(uint64_t hash, uint32_t w, uint32_t h);
extern void (*nv2a_texture_draw)(int number, uint32_t *px, uint32_t w, uint32_t h);
extern volatile long nv2a_texture_turn;

/* New settings, taken up after the frame being drawn. lines 0: the monitor's; fps 0: leave it. */
typedef struct { int lines, samples, aniso, fps; } nv2a_gpu_choice;
void nv2a_gpu_choose(const nv2a_gpu_choice *c);
/* Once after a choice the card had no room for: 1, and what is in use instead. */
int  nv2a_gpu_refused(nv2a_gpu_choice *c);
int  nv2a_gpu_samples_ok(int n);
int  nv2a_gpu_refresh_rate(void);
void nv2a_gpu_smooth_on(void);

/* The window (its own thread only). The message hook goes first; nonzero: *out is the answer. */
extern int (*xbox_FramebufferMessage)(void *hwnd, unsigned msg, uintptr_t w, intptr_t l, intptr_t *out);
void xbox_FramebufferSetFullscreen(int on);
int  xbox_FramebufferIsFullscreen(void);

/* No sound is made, and none is lost, until GetTickCount() passes this. 0: carry on. */
extern volatile uint32_t mcpx_apu_hold_until;
#endif
