/* WiiU-PORT-LAB: the native sound output and controllers under BT4's SDL3 subset (wiiu/sdl_wiiu.c). GPL-3.0.
 *
 * Like gx2_rt.h: io_rt.c is built WITHOUT the wpl-le pass, by devkitPPC's GCC, and talks to WUT (sndcore2 = AX,
 * vpad, padscore = KPAD) in the console's own byte order. Between it and sdl_wiiu.c (built with the pass) only plain
 * values cross, and pointers to bytes whose order is spelled out here.
 */
#ifndef WPL_IO_RT_H
#define WPL_IO_RT_H
#include <stdint.h>

/* ---- sound: AX, 48 kHz, two voices (left, right) to the TV and the GamePad ----------------------------------- */
#define IORT_RATE 48000
/* fill(dst, frames): writes `frames` frames of 16-bit stereo, interleaved L R, each sample little-endian (as the LE
   side stores it), into dst; returns the frames written (the rest is silence). Called on io_rt's own sound thread
   (core 2), about every 2 ms, at most IORT_CHUNK frames at a time. */
#define IORT_CHUNK 512
typedef int (*iort_fill_fn)(uint8_t *dst, int frames);
int iort_audio_start(iort_fill_fn fill);       /* AX + the voices + the thread; 0 = failed */
uint32_t iort_audio_underruns(void);           /* times the output caught up with what was written */

/* Calls into the port's SDL callbacks (an audio stream's "get", the post-mix) made from native code, as real SDL
   makes them: an indirect call in the wpl-le code converts pointer arguments that fall in the address window into
   game addresses (the game-address call ABI), which these callbacks, port code, do not expect. */
void iort_call_get(void *fn, void *user, void *stream, int additional, int total);
void iort_call_postmix(void *fn, void *user, const void *spec, void *buffer, int bytes);

/* ---- controllers: slot 0 the GamePad (VPAD), slots 1..4 the Wii U Pro / Classic Controllers on KPAD 0..3 ---- */
#define IORT_PADS 5
enum { IORT_KIND_NONE, IORT_KIND_GAMEPAD, IORT_KIND_PRO, IORT_KIND_CLASSIC };
/* SDL3's gamepad buttons by bit (SDL_GamepadButton numbers: south 0, east 1, west 2, north 3, back 4, guide 5,
   start 6, left stick 7, right stick 8, left shoulder 9, right shoulder 10, d-pad up 11, down 12, left 13, right 14),
   by position: the bottom face button (B on Nintendo's controllers) is south. */
int iort_pad_kind(int slot);                   /* IORT_KIND_*, read fresh (at most every 4 ms) */
uint32_t iort_pad_buttons(int slot);
int iort_pad_axis(int slot, int axis);         /* SDL_GamepadAxis order: LX, LY, RX, RY, LT, RT; SDL's ranges (Y down) */
int iort_pad_rumble(int slot, int on, uint32_t ms); /* the motor on for ms (0 = off); 0 = this pad has none */

#endif
