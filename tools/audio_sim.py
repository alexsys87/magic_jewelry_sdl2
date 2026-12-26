#!/usr/bin/env python3
"""Offline model of the original sound driver (music sequencer + SFX register writes).

Development tool: reads the PRG/CHR bytes of the ROM (passed with --rom), simulates the
music driver frame by frame exactly as the disassembly does, and writes APU register
logs in the `frame REG VALUE` format understood by the kit's render_pcm.py.  The logs
are then rendered to PCM clips by render_pcm.py; the game itself only plays PCM.

Usage:
    python audio_sim.py --rom game.nes --out work/audio --clips work/audio/clips.json
"""
import argparse
import json
import os
import pathlib
import sys

DEFAULT_ROM = os.environ.get("MJ_ROM", "game.nes")


class Image:
    def __init__(self, rom_path):
        rom = pathlib.Path(rom_path).read_bytes()
        if rom[:4] != b"NES\x1a":
            raise SystemExit("not an iNES file: %s" % rom_path)
        prg_banks = rom[4]
        chr_banks = rom[5]
        off = 16 + (512 if rom[6] & 4 else 0)
        self.prg = rom[off:off + prg_banks * 16384]
        self.chr = rom[off + prg_banks * 16384:off + prg_banks * 16384 + chr_banks * 8192]

    def rb(self, addr):
        addr &= 0xFFFF
        if addr >= 0x8000:
            return self.prg[addr - 0x8000]
        if addr < 0x2000:
            return self.chr[addr]
        return 0

    def rw(self, addr):
        return self.rb(addr) | (self.rb(addr + 1) << 8)


class Driver:
    def __init__(self, img):
        self.img = img
        self.track = 0
        self.ptr1 = self.ptr2 = self.ptr3 = 0
        self.e1 = self.e2 = 0
        self.f2 = 0
        self.e0 = 0
        self.phase1 = self.phase2 = self.phase3 = 0

    def rb(self, a):
        return self.img.rb(a)

    def f04f(self, track):
        self.track = track & 0xFF
        a = track & 0x0F
        x = a
        if a >= 0x0C:
            a -= 0x0C
        y = a * 2
        self.ptr1 = self.img.rw(0xF095 + y)
        self.ptr2 = self.img.rw(0xF0AD + y)
        self.ptr3 = self.img.rw(0xF0C5 + y)
        self.e1 = 1
        self.e2 = 1
        self.f2 = self.rb(0xF0DD + x)
        self.e0 = self.rb(0xF0ED + x)

    def key(self):
        return (self.ptr1, self.ptr2, self.ptr3, self.e1, self.e2,
                self.phase1, self.phase2, self.phase3, self.e0, self.f2, self.track & 0x0F)

    def tick(self, w):
        if self.e2 == 0:
            raise RuntimeError("tick with e2=0")
        self.e2 = (self.e2 - 1) & 0xFF
        if self.e2 != 0:
            return
        self.e2 = self.e0
        w.append((0x4015, 0x0F))
        c = (self.track & 0x0F) << 1
        self.e1 = (self.e1 - 1) & 0xFF
        if self.e1 == 0:
            self.e1 = self.f2

        # pulse 1
        addr = self.ptr1
        y = 0
        if self.e1 == self.f2:
            self.phase1 = self.rb(addr)
            y = 1
        carry = (self.phase1 & 0x80) != 0
        self.phase1 = (self.phase1 << 1) & 0xFF
        if carry:
            b = self.rb(addr + y)
            if b == 0x80:
                self.f04f(self.track)
                return
            x = c
            w.append((0x4000, self.rb(0xF0FD + x)))
            w.append((0x4001, 0x00))
            mask = self.rb(0xF0FE + x)
            note = (b + self.rb(0xF15D + x)) & 0xFF
            w.append((0x4003, self.rb(0xF33C + note) | mask))
            w.append((0x4002, self.rb(0xF300 + note)))
            y += 1
        self.ptr1 = (addr + y) & 0xFFFF

        # pulse 2 (with its own restart path)
        addr = self.ptr2
        y = 0
        while True:
            if self.e1 == self.f2:
                self.phase2 = self.rb(addr)
                y = 1
            carry = (self.phase2 & 0x80) != 0
            self.phase2 = (self.phase2 << 1) & 0xFF
            if not carry:
                break
            b = self.rb(addr + y)
            if b == 0x80:
                x = c & 6
                addr = self.img.rw(0xF0AD + x)
                y = 0
                continue
            x = c
            w.append((0x4004, self.rb(0xF11D + x)))
            w.append((0x4005, 0x00))
            mask = self.rb(0xF11E + x)
            w.append((0x4007, self.rb(0xF33C + b) | mask))
            w.append((0x4006, self.rb(0xF300 + b)))
            y += 1
            break
        self.ptr2 = (addr + y) & 0xFFFF

        # triangle
        addr = self.ptr3
        y = 0
        if self.e1 == self.f2:
            self.phase3 = self.rb(addr)
            y = 1
        carry = (self.phase3 & 0x80) != 0
        self.phase3 = (self.phase3 << 1) & 0xFF
        if carry:
            b = self.rb(addr + y)
            if b == 0x80:
                self.f04f(self.track)
                return
            x = c
            w.append((0x4008, self.rb(0xF13D + x)))
            w.append((0x4009, 0x00))
            mask = self.rb(0xF13E + x)
            note = (b + self.rb(0xF15E + x)) & 0xFF
            w.append((0x400B, self.rb(0xF33C + note) | mask))
            w.append((0x400A, self.rb(0xF300 + note)))
            y += 1
        self.ptr3 = (addr + y) & 0xFFFF


def analyze_track(img, track):
    """Return (period_frames, base_frame, log_lines) for one track."""
    d = Driver(img)
    d.f04f(track)
    seen = {}
    period = None
    for f in range(1, 40000):
        w = []
        d.tick(w)
        if w:
            k = d.key()
            if k in seen:
                period = f - seen[k]
                break
            seen[k] = f
    if period is None:
        raise RuntimeError("no loop found for track %d" % track)
    # Generate: silence, then F04F at frame `base`, ticks from base+1.
    base = period + 10
    total = base + 2 * period + 12
    d = Driver(img)
    lines = []
    for f in range(1, total + 1):
        if f == base + 1:
            d.f04f(track)
        if f <= base:
            continue
        w = []
        d.tick(w)
        for reg, val in w:
            lines.append((f, reg, val))
    # check that the write stream really repeats with `period`
    d = Driver(img)
    d.f04f(track)
    seq = []
    for f in range(2 * period):
        w = []
        d.tick(w)
        seq.append(tuple(w))
    if seq[:period] != seq[period:]:
        raise RuntimeError("track %d is not periodic with %d frames" % (track, period))
    return period, base, lines


def sfx_lines():
    """Register writes of the SFX routines (E224 with X=0,3,6 and the clear jingle)."""
    out = {}

    def tri(vals):
        # E224: $400C = vol, $400E = period/mode, $400F = length ($400D is unused)
        return [(1, 0x4015, 0x0F)] + [(1, reg, v) for reg, v in zip((0x400C, 0x400E, 0x400F), vals)]

    out["rotate"] = tri([0x0E, 0x09, 0x80])       # E8ED[0..2]
    out["land"] = tri([0x0F, 0x8F, 0x90])         # E8ED[3..5]
    out["gameover"] = tri([0x0B, 0x05, 0x90])     # E8ED[6..8]
    jingle = [0x8F, 0xBB, 0xBB, 0x98, 0x8F, 0xBB, 0xBB, 0x98]  # E8E5[0..7] -> $4000..$4007
    out["clear"] = [(1, 0x4015, 0x0F)] + [(1, 0x4000 + i, v) for i, v in enumerate(jingle)]
    return out


def write_log(path, lines):
    with open(path, "w", encoding="ascii", newline="\n") as f:
        for fr, reg, val in lines:
            f.write("%d %04X %02X\n" % (fr, reg, val))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--rom", default=DEFAULT_ROM)
    ap.add_argument("--out", required=True)
    ap.add_argument("--clips", required=True)
    ap.add_argument("--frames", type=int, default=26, help="SFX render frames")
    args = ap.parse_args()
    img = Image(args.rom)
    out = pathlib.Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    clips = {"sfx": [], "music": []}
    for idx, name in enumerate(["rotate", "land", "gameover"]):
        lines = sfx_lines()[name]
        log = "sfx_%s.txt" % name
        write_log(out / log, lines)
        clips["sfx"].append({"id": idx, "name": name, "capture": log, "frames": 24, "tail": 12,
                             "trim": True, "peak": 0.82})
    lines = sfx_lines()["clear"]
    write_log(out / "sfx_clear.txt", lines)
    clips["sfx"].append({"id": 3, "name": "clear", "capture": "sfx_clear.txt", "frames": 24, "tail": 12,
                         "trim": True, "peak": 0.82})
    for t in range(16):
        period, base, lines = analyze_track(img, t)
        log = "track_%02d.txt" % t
        write_log(out / log, lines)
        clips["music"].append({"id": t, "name": "track_%02d" % t, "capture": log,
                               "start_frame": base + 1, "frames": period, "loop": True,
                               "preroll": period, "peak": 0.50})
        print("track %2d: loop %d frames (%.2f s), log %d lines" % (t, period, period * 44100.0 / 60.0988 / 44100.0, len(lines)))
    pathlib.Path(args.clips).write_text(json.dumps(clips, indent=2) + "\n", encoding="utf-8")
    print("wrote", args.clips)


if __name__ == "__main__":
    main()
