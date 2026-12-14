# enaga-fm1

FM-1 firmwares as [Enaga](https://github.com/seawaffle/enaga) apps, built from their own source.

Most FM-1 firmwares share Felucca's hardware layer (`hal/`), and their own code reaches the hardware only through
it. This repository runs such a firmware on a **virtual FM-1**: the firmware's C code runs natively on the SmplTrek,
and its hardware is modelled.

- `tools/rewrite.py` turns every hardware access in the (preprocessed) source into a call to `vfm1_io()`, and the
  CPU's own instructions (`cli`, `sti`, `csync`...) into calls too. Nothing else in the firmware changes, whichever
  version of `hal/` it carries.
- `runtime/vfm1.c` is the virtual FM-1: the panel's key matrix behind its 74HC595 chain, the encoders, the analog
  key rows (velocity from the pads'), the timers, the audio DMA (two half buffers, 44.1 kHz, converted to 48 kHz), the
  screen's ST7789 controller on SPI1, the flash chip on SPI0, the ADC, a USB controller with no host. The firmware's
  main code runs on its own stack, resumed from the app's `update()` for a time slice. Its audio interrupt runs from
  the app's main context too, ahead of the sound (a firmware may take longer than an Enaga block to render a half);
  TIMER5, its 10 kHz tick, runs from Enaga's audio callback.
- `runtime/vfm1_app.cpp` is the Enaga app: the SmplTrek's panel mapped onto the FM-1's, and the FM-1's 240 x 240
  colour screen shown on Enaga's 128 x 128 grey one.
- `tools/port.py RECIPE FIRMWARE_DIR` builds a firmware into an app; `recipes/` says how each one builds: its units,
  include folders and defines, its entry, the files declaring its interrupt wrappers, the generators to run first
  (`prepare`), and, rarely, a text replacement for what the rewrite cannot see (`replace`: a check that a buffer
  lies in FM-1 RAM, say).
- `tools/discover.py REPO...` writes recipes for firmwares built the Felucca way (`firmware/{hal,src,gen}` and a
  `tools/build.py` compiling one unity file); their `prepare` step runs the firmware's own `generate()`, its Python
  generators, so only run it on firmwares you would build anyway.
- `tools/batch.py RECIPES REPOS` ports each and tries it on the emulator, with a table of what happened.
- `tests/emulate_app.py APP_DIR` plays a built app on Enaga's emulator: a pad, its release, a STEP key; it reports
  the pitch and level of each and keeps the last screen.

## The panel

| SmplTrek | FM-1 |
| --- | --- |
| pads 1-15 | note keys F3-G4 |
| STEP 1-12 | note keys G#4-G5 |
| knobs A-D | K1-K4 |
| VALUE | SELECT encoder |
| UP / DOWN | ALGORITHM encoder |
| LEFT / RIGHT | PRESET encoder |
| F1-F8 | FX, SEL, ENV, LFO, EDIT, GLO, ARP, SEQ |
| OK, CLR | SAVE, HOME |
| OCTAVE < > | OCT-, OCT+ |
| STEP 15, STEP 16 | REC, PLAY |

## Status

A prototype. On Enaga's emulator, three firmwares from different bases run with their screens, keys and sound in
tune: Dinghy (`recipes/dinghy.json`), fm-106 (`recipes/fm-106.json`) and fm1-base's template
(`recipes/fm1-base-template.json`, with felucca-bsp in its `bsp/`). Not yet: USB and Bluetooth (the firmware sees
neither connected), MIDI, the LEDs, keeping the flash on the card, the second core, a unit.

## Licence

GPL-3.0-only, as the firmwares and Felucca's hardware layer it follows.
