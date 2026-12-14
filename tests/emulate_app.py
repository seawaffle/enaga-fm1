#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Run a ported firmware on Enaga's emulator: boot it, play a pad and a STEP key, measure the pitch and the level,
and keep the last screen.

    ENAGA_EMULATOR=... emulate_app.py APP_DIR [--boot-ms 2500]
"""
import argparse, math, os, sys
from pathlib import Path

ENAGA = Path(os.environ.get("ENAGA", Path.home() / "workspace" / "enaga"))
sys.path.insert(0, str(ENAGA / "tools"))
from emulate import Emulation  # noqa: E402

MS = 372_000
STEP1 = 32


def samples(emu):
    import struct
    raw, info = emu.cpu.audio_output()          # the emulator's last 0.68 s, as the codec got it
    words = struct.unpack(f"<{len(raw) // 4}i", raw)
    return words if info["first_capture_slot"] == 0 else words[1:]


def pitch_and_level(emu, ms=200):
    left = samples(emu)[0::2][-48 * ms:]
    peak = max(abs(v) for v in left) / 2 ** 31 if left else 0
    hz = 0.0
    if peak > 0.001:                            # the fundamental by autocorrelation (zero crossings miscount a rich
        import numpy as np                      # patch: a sub oscillator, a chorus)
        x = np.array(left, dtype=float)
        x -= x.mean()
        c = np.fft.irfft(np.abs(np.fft.rfft(x, 2 * len(x))) ** 2)[: len(x)]
        lo, hi = 48000 // 1200, 48000 // 40      # 40 Hz .. 1.2 kHz
        lag = lo + int(np.argmax(c[lo:hi]))
        if c[lag] > 0.3 * c[0]:
            a, b, d = c[lag - 1], c[lag], c[lag + 1]
            lag = lag + 0.5 * (a - d) / (a - 2 * b + d)
            hz = 48000 / lag
    return hz, peak


def pad(emu, n, reading):
    for _ in range(2):
        emu.cpu.uart_receive(1, bytes([0xB0 | n, reading & 0x7F, reading >> 7]))
        emu.run(4 * MS)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("app")
    ap.add_argument("--boot-ms", type=int, default=2500)
    ap.add_argument("--gap-ms", type=int, default=1500, help="after the pad's release, before the STEP key")
    args = ap.parse_args()
    emu = Emulation(args.app, keep_audio=True)
    emu.run(args.boot_ms * MS)
    hz, peak = pitch_and_level(emu)
    print(f"idle: {hz:.1f} Hz, peak {peak:.3f}")
    pad(emu, 0, 6000)
    emu.run(300 * MS)
    hz, peak = pitch_and_level(emu)
    print(f"pad 1 held: {hz:.1f} Hz, peak {peak:.3f}  (F3 = 174.6 Hz)")
    pad(emu, 0, 0)
    emu.run(args.gap_ms * MS)
    hz, peak = pitch_and_level(emu)
    print(f"{args.gap_ms} ms after: {hz:.1f} Hz, peak {peak:.3f}")
    emu.key(STEP1, True)
    emu.run(300 * MS)
    hz, peak = pitch_and_level(emu)
    print(f"STEP 1 held: {hz:.1f} Hz, peak {peak:.3f}  (G#4 = 415.3 Hz)")
    emu.key(STEP1, False)
    emu.run(300 * MS)
    for line in emu.log()[-6:]:
        print("  log:", line)
    out = Path(args.app) / "build"
    frame, _ = emu.cpu.oled_frame()
    from display import png                     # the emulator's own
    (out / "frame.png").write_bytes(png(frame))
    wav, _ = emu.audio_wav()
    if wav:
        (out / "emulate.wav").write_bytes(wav)
    print("overruns:", emu.word("audio_overruns"))
    return 0


if __name__ == "__main__":
    sys.exit(main())
