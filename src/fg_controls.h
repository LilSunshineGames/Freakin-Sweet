/* What each key, mouse button and pad button does, and the mouse. Chosen in the settings menu, kept in familyguy.ini. */
#ifndef FG_CONTROLS_H
#define FG_CONTROLS_H
#include "input/input_map.h"

/* A pad's own buttons. Back is the menu's and the sticks stay sticks, so neither is here. */
enum { P_NONE, P_A, P_B, P_X, P_Y, P_LB, P_RB, P_LT, P_RT, P_UP, P_DOWN, P_LEFT, P_RIGHT, P_START, P_LS, P_RS,
       P_MISC, P_PAD1, P_PAD2, P_PAD3, P_PAD4, P_TOUCH, P_COUNT };
enum { PAD_XBOX, PAD_NINTENDO, PAD_PLAYSTATION };
#define FG_KEYS 2       /* keys or mouse buttons for one control */

void fg_controls_init(const char *ini);
void fg_controls_reset(void);
/* Give a control a key (0: none) or a pad button (P_NONE). What it had goes to the control that had the new one:
 * the answer is that control, or -1. */
int fg_controls_set_key(int control, int slot, int vk);
int fg_controls_set_pad(int control, int src);
int fg_controls_key(int control, int slot);
int fg_controls_pad(int control);
const wchar_t *fg_key_name(int vk, wchar_t out[24]);
const wchar_t *fg_pad_name(int src);

void fg_controls_from_keys(XBOX_GAMEPAD *g);
void fg_controls_from_pad(const unsigned char src[P_COUNT], XBOX_GAMEPAD *g);

/* fg_pad.c */
extern volatile LONG fg_pad_kind;
int fg_pad_pressed(void);       /* the button held on any pad, or P_NONE */

/* The mouse. The window's thread calls all but the last. */
extern volatile LONG fg_mouse_on, fg_mouse_speed, fg_mouse_updown;      /* updown: 0 normal, 1 reversed, 2 off */
int fg_mouse_message(HWND h, unsigned m, WPARAM w, LPARAM l, intptr_t *out);
void fg_mouse_tick(HWND h, int menu, int full);
void fg_mouse_grab(HWND h, int on);
int fg_mouse_grabbed(void);
void fg_mouse_step(float dt, float *x, float *y);       /* what it moved since the last step, as a push of the right stick */
#endif
