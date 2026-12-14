// SPDX-License-Identifier: GPL-3.0-only
// An FM-1 firmware as an Enaga app: the virtual FM-1 (vfm1.c) runs it, this maps the SmplTrek's panel onto the
// FM-1's and shows its screen.
//
// The panel, for every firmware alike:
//   pads 1-15      the FM-1's note keys F3-G4        STEP 1-12   its keys G#4-G5 (the rest of the 27)
//   knobs A-D      its knobs K1-K4                    VALUE       its SELECT encoder
//   UP / DOWN      its ALGORITHM encoder              LEFT/RIGHT  its PRESET encoder
//   F1-F8          FX SEL ENV LFO EDIT GLO ARP SEQ    OK SAVE, CLR HOME
//   OCTAVE < >     OCT- OCT+                          STEP 15 REC, STEP 16 PLAY
#include <enaga/app.hpp>

#include "vfm1.h"

extern "C" void vfm1_firmware_entry(void);   // the firmware's start (fw_entry.c, made by tools/port.py)

namespace {

int button_for_key(int key)
{
    switch (key) {
    case ENAGA_KEY_F1: return VFM1_BTN_FX;
    case ENAGA_KEY_F2: return VFM1_BTN_SEL;
    case ENAGA_KEY_F3: return VFM1_BTN_ENV;
    case ENAGA_KEY_F4: return VFM1_BTN_LFO;
    case ENAGA_KEY_F5: return VFM1_BTN_EDIT;
    case ENAGA_KEY_F6: return VFM1_BTN_GLO;
    case ENAGA_KEY_F7: return VFM1_BTN_ARP;
    case ENAGA_KEY_F8: return VFM1_BTN_SEQ;
    case ENAGA_KEY_OK: return VFM1_BTN_SAVE;
    case ENAGA_KEY_CLR: return VFM1_BTN_HOME;
    case ENAGA_KEY_OCTAVE_LEFT: return VFM1_BTN_OCT_DOWN;
    case ENAGA_KEY_OCTAVE_RIGHT: return VFM1_BTN_OCT_UP;
    case ENAGA_KEY_STEP1 + 14: return VFM1_BTN_REC;
    case ENAGA_KEY_STEP1 + 15: return VFM1_BTN_PLAY;
    default: break;
    }
    if (key >= ENAGA_KEY_STEP1 && key < ENAGA_KEY_STEP1 + 12) return VFM1_KEY0 + 15 + (key - ENAGA_KEY_STEP1);
    return -1;
}

}  // namespace

class Fm1App : public enaga::App {
public:
    bool init() override {
        vfm1_init(vfm1_firmware_entry);
        return true;
    }

    void update(uint32_t ms) override {
        vfm1_run_main(500);
        if (ms - logged_ >= 2000) {
            logged_ = ms;
            char line[40];
            for (int part = 0; part < 2; part++) {
                vfm1_status(line, sizeof line, part);
                enaga::log(line);
            }
        }
    }

    void audio(const float *, float *out, uint32_t frames) override { vfm1_audio(out, frames); }

    void on_pad_press(int pad, int velocity) override { vfm1_press(VFM1_KEY0 + pad, velocity); }
    void on_pad_release(int pad) override { vfm1_press(VFM1_KEY0 + pad, 0); }

    void on_key(int key, bool down) override {
        switch (key) {
        case ENAGA_KEY_UP: if (down) vfm1_turn(VFM1_ENC_ALGO, 1); return;
        case ENAGA_KEY_DOWN: if (down) vfm1_turn(VFM1_ENC_ALGO, -1); return;
        case ENAGA_KEY_RIGHT: if (down) vfm1_turn(VFM1_ENC_PRESET, 1); return;
        case ENAGA_KEY_LEFT: if (down) vfm1_turn(VFM1_ENC_PRESET, -1); return;
        default: break;
        }
        const int id = button_for_key(key);
        if (id >= 0) vfm1_press(id, down ? 100 : 0);
    }

    void on_encoder(int encoder, int delta) override {
        if (encoder >= 0 && encoder < 4) vfm1_turn(VFM1_ENC_K1 + encoder, delta);
        else if (encoder == 4) vfm1_turn(VFM1_ENC_SELECT, delta);
    }

    // The FM-1's 240 x 240 colour screen, its grey level averaged over each of our pixels' areas (15 / 8 of one).
    void draw(enaga::Canvas &canvas) override {
        const uint16_t *lcd = vfm1_screen(nullptr);
        for (int y = 0; y < enaga::Canvas::height; y++) {
            const int y0 = y * VFM1_LCD_H / enaga::Canvas::height, y1 = (y + 1) * VFM1_LCD_H / enaga::Canvas::height;
            for (int x = 0; x < enaga::Canvas::width; x++) {
                const int x0 = x * VFM1_LCD_W / enaga::Canvas::width, x1 = (x + 1) * VFM1_LCD_W / enaga::Canvas::width;
                uint32_t sum = 0, n = 0;
                for (int j = y0; j < y1; j++) {
                    for (int i = x0; i < x1; i++) {
                        const uint32_t p = lcd[j * VFM1_LCD_W + i];
                        const uint32_t r = (p >> 11) & 31u, g = (p >> 5) & 63u, b = p & 31u;
                        sum += r * 2u * 77u + g * 150u + b * 2u * 29u;   // 0..63 each, weighted: 0..16128
                        n++;
                    }
                }
                canvas.pixel(x, y, uint8_t(n ? (sum / n) * 16u / 16129u : 0u));
            }
        }
    }

private:
    uint32_t logged_ = 0;
};

ENAGA_APP(Fm1App)
