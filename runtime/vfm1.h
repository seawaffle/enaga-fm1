/* SPDX-License-Identifier: GPL-3.0-only */
/* The virtual FM-1 as the Enaga app drives it (vfm1_app.cpp). */
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VFM1_LCD_W 240
#define VFM1_LCD_H 240

/* FM-1 panel ids (the hardware's, as Felucca's fm1_input.h numbers them): 0..13 buttons, 14..40 note keys F3..G5 */
enum {
    VFM1_BTN_OCT_DOWN = 0, VFM1_BTN_OCT_UP, VFM1_BTN_FX, VFM1_BTN_SEL, VFM1_BTN_ENV, VFM1_BTN_LFO, VFM1_BTN_EDIT,
    VFM1_BTN_GLO, VFM1_BTN_HOME, VFM1_BTN_SAVE, VFM1_BTN_ARP, VFM1_BTN_SEQ, VFM1_BTN_PLAY, VFM1_BTN_REC,
    VFM1_KEY0 = 14, VFM1_NKEYS = 27, VFM1_NIDS = 41
};
/* encoders, in the order of the hardware's table */
enum { VFM1_ENC_SELECT, VFM1_ENC_ALGO, VFM1_ENC_K1, VFM1_ENC_K2, VFM1_ENC_K3, VFM1_ENC_K4, VFM1_ENC_PRESET, VFM1_NENC };

void vfm1_init(void (*entry)(void));
void vfm1_run_main(uint32_t slice_us);          /* main context: run the firmware's main loop for about this long */
void vfm1_audio(float *out, uint32_t frames);   /* audio context: interrupts, then 48 kHz stereo out */
void vfm1_press(int id, int velocity);          /* main context: 1..127 down, 0 up */
void vfm1_turn(int encoder, int detents);       /* main context */
const uint16_t *vfm1_screen(uint32_t *frame);   /* the 240 x 240 RGB565 picture, and its count of pixel writes */
uint32_t vfm1_status(char *text, uint32_t size, int part);   /* the virtual FM-1's state for the log: part 0, 1 */

#ifdef __cplusplus
}
#endif
