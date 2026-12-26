#!/usr/bin/env python3
"""Pack editable WAV files into compact 22.05 kHz mono 4-bit IMA ADPCM C headers.

Pipeline (dev time only; the shipped game plays pre-rendered audio and never encodes):
    render_pcm.py / render_tones.py  ->  build/audio/sfx_<id>_<name>.wav, music_<id>_<name>.wav
    wav2h.py                         ->  assets/audio/*.wav (22.05 kHz IMA ADPCM, editable in Audacity)
                                         src/sfx_pcm.h, src/music_pcm.h (WAV byte arrays)

Why: IMA ADPCM stores 4 bits/sample instead of 16 and 22.05 kHz is enough for the
original chip audio, so the embedded bank is ~8x smaller in raw bytes (~4-5x smaller
in the compiled exe) with the same perceived quality.  The runtime decoder in
src/sfx.c (sfx_load_wav / sfx_music_play_wav) streams standard Microsoft IMA ADPCM
WAV arrays; SFX clips are decoded once into RAM, music is streamed sample by sample
with seamless looping.

File naming in --src / --assets:
    sfx_<id>_<name>.wav      one-shot effects, id 0..31 (slot number)
    music_<id>_<name>.wav    music loops / jingles (id used as MUSIC_WAV_TABLE index)

Usage:
    python tools/kit/wav2h.py --src build/audio --assets assets/audio \
        --sfx-header src/sfx_pcm.h --music-header src/music_pcm.h
    python tools/kit/wav2h.py            # re-pack assets/audio in place after editing

Accepted inputs: mono PCM S16 WAV at any sample rate, or mono IMA ADPCM WAV.
An already 22050 Hz IMA ADPCM WAV is kept byte-for-byte (no generation loss).
Zero third-party dependencies (Python stdlib only).
"""
from __future__ import annotations

import argparse
import hashlib
import math
import re
import struct
import sys
from pathlib import Path

TARGET_RATE = 22050
BLOCK_ALIGN = 512
SAMPLES_PER_BLOCK = (BLOCK_ALIGN - 4) * 2 + 1  # 1017 samples per 512-byte block
SFX_SLOT_LIMIT = 32
FILE_RE = re.compile(r"^(sfx|music)_(\d+)_(.+)\.wav$", re.IGNORECASE)

# Standard Microsoft/DVI IMA ADPCM tables.
INDEX_TABLE = (
    -1, -1, -1, -1, 2, 4, 6, 8,
    -1, -1, -1, -1, 2, 4, 6, 8,
)
STEP_TABLE = (
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31,
    34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
    157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658,
    724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024,
    3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
    15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
)


def clamp16(v: int) -> int:
    if v > 32767:
        return 32767
    if v < -32768:
        return -32768
    return v


def _make_fir_lowpass(taps: int = 15, cutoff: float = 0.43) -> list[float]:
    """Windowed-sinc (Blackman) FIR low-pass for 2x decimation (cutoff in cycles/input sample)."""
    half = taps // 2
    coeffs: list[float] = []
    for n in range(taps):
        k = n - half
        if k == 0:
            sinc = 2.0 * cutoff
        else:
            sinc = math.sin(2.0 * math.pi * cutoff * k) / (math.pi * k)
        w = 0.42 - 0.5 * math.cos(2.0 * math.pi * n / (taps - 1)) + 0.08 * math.cos(4.0 * math.pi * n / (taps - 1))
        coeffs.append(sinc * w)
    s = sum(coeffs)
    return [c / s for c in coeffs]


FIR_2X = _make_fir_lowpass(15, 0.43)


def downsample_to_target(samples: list[int], src_rate: int, is_loop: bool) -> list[int]:
    if src_rate == TARGET_RATE:
        return samples
    n_in = len(samples)
    if n_in == 0:
        return []
    if src_rate == TARGET_RATE * 2:
        half = len(FIR_2X) // 2
        n_out = n_in // 2
        out = [0] * n_out
        for i in range(n_out):
            base = i * 2
            acc = 0.0
            for j, h in enumerate(FIR_2X):
                idx = base + j - half
                if is_loop:
                    idx %= n_in
                elif idx < 0:
                    idx = 0
                elif idx >= n_in:
                    idx = n_in - 1
                acc += samples[idx] * h
            out[i] = clamp16(int(round(acc)))
        return out
    ratio = src_rate / TARGET_RATE
    n_out = max(1, int(round(n_in / ratio)))
    out = [0] * n_out
    for i in range(n_out):
        pos = i * ratio
        p0 = int(pos)
        frac = pos - p0
        if is_loop:
            s0 = samples[p0 % n_in]
            s1 = samples[(p0 + 1) % n_in]
        else:
            s0 = samples[min(p0, n_in - 1)]
            s1 = samples[min(p0 + 1, n_in - 1)]
        out[i] = clamp16(int(round(s0 + (s1 - s0) * frac)))
    return out


def encode_ima_nibble(sample: int, predictor: int, index: int) -> tuple[int, int, int]:
    step = STEP_TABLE[index]
    diff = sample - predictor
    nibble = 0
    if diff < 0:
        nibble = 8
        diff = -diff
    vpdiff = step >> 3
    if diff >= step:
        nibble |= 4
        diff -= step
        vpdiff += step
    if diff >= (step >> 1):
        nibble |= 2
        diff -= step >> 1
        vpdiff += step >> 1
    if diff >= (step >> 2):
        nibble |= 1
        vpdiff += step >> 2
    if nibble & 8:
        predictor -= vpdiff
    else:
        predictor += vpdiff
    predictor = clamp16(predictor)
    index += INDEX_TABLE[nibble]
    if index < 0:
        index = 0
    elif index > 88:
        index = 88
    return nibble, predictor, index


def decode_ima_nibble(nibble: int, predictor: int, index: int) -> tuple[int, int]:
    step = STEP_TABLE[index]
    diff = step >> 3
    if nibble & 4:
        diff += step
    if nibble & 2:
        diff += step >> 1
    if nibble & 1:
        diff += step >> 2
    if nibble & 8:
        predictor -= diff
    else:
        predictor += diff
    predictor = clamp16(predictor)
    index += INDEX_TABLE[nibble]
    if index < 0:
        index = 0
    elif index > 88:
        index = 88
    return predictor, index


def encode_ima_wav(samples: list[int], rate: int = TARGET_RATE, block_align: int = BLOCK_ALIGN) -> bytes:
    """Encode mono 16-bit PCM samples into a standard Microsoft IMA ADPCM WAV file."""
    total_samples = len(samples)
    spb = (block_align - 4) * 2 + 1
    n_blocks = (total_samples + spb - 1) // spb if total_samples > 0 else 0
    data_chunks = bytearray()
    index = 0

    for b in range(n_blocks):
        start = b * spb
        predictor = samples[start] if start < total_samples else 0
        block = bytearray(block_align)
        struct.pack_into("<hBB", block, 0, predictor, index, 0)
        byte_pos = 4
        s_pos = start + 1
        while byte_pos < block_align:
            s0 = samples[s_pos] if s_pos < total_samples else predictor
            s_pos += 1
            n0, predictor, index = encode_ima_nibble(s0, predictor, index)
            s1 = samples[s_pos] if s_pos < total_samples else predictor
            s_pos += 1
            n1, predictor, index = encode_ima_nibble(s1, predictor, index)
            block[byte_pos] = (n0 & 0x0F) | ((n1 & 0x0F) << 4)
            byte_pos += 1
        data_chunks.extend(block)

    data_size = len(data_chunks)
    fmt_size = 20
    fact_size = 4
    avg_bytes_per_sec = int(round(rate * block_align / spb))
    riff_size = 4 + (8 + fmt_size) + (8 + fact_size) + (8 + data_size)

    out = bytearray()
    out.extend(b"RIFF")
    out.extend(struct.pack("<I", riff_size))
    out.extend(b"WAVE")
    out.extend(b"fmt ")
    out.extend(struct.pack("<IHHIIHHHH", fmt_size, 0x0011, 1, rate, avg_bytes_per_sec, block_align, 4, 2, spb))
    out.extend(b"fact")
    out.extend(struct.pack("<II", fact_size, total_samples))
    out.extend(b"data")
    out.extend(struct.pack("<I", data_size))
    out.extend(data_chunks)
    return bytes(out)


def parse_wav(raw: bytes) -> tuple[int, int, list[int]]:
    """Parse PCM S16 or IMA ADPCM mono WAV. Returns (fmt_tag, sample_rate, decoded_samples)."""
    if len(raw) < 12 or raw[:4] != b"RIFF" or raw[8:12] != b"WAVE":
        raise ValueError("Not a RIFF/WAVE file")
    pos = 12
    fmt_tag = 0
    channels = 0
    rate = 0
    block_align = 0
    bits = 0
    spb = 0
    fact_samples = None
    data = None
    while pos + 8 <= len(raw):
        cid = raw[pos:pos + 4]
        csz = struct.unpack_from("<I", raw, pos + 4)[0]
        cstart = pos + 8
        cend = min(len(raw), cstart + csz)
        if cid == b"fmt " and csz >= 16:
            fmt_tag, channels, rate, _, block_align, bits = struct.unpack_from("<HHIIHH", raw, cstart)
            if fmt_tag == 0x0011 and csz >= 20:
                _, spb = struct.unpack_from("<HH", raw, cstart + 16)
        elif cid == b"fact" and csz >= 4:
            fact_samples = struct.unpack_from("<I", raw, cstart)[0]
        elif cid == b"data":
            data = raw[cstart:cend]
        pos = cstart + csz + (csz & 1)

    if data is None or fmt_tag == 0:
        raise ValueError("Missing fmt or data chunk")
    if channels != 1:
        raise ValueError(f"Expected mono WAV, got {channels} channels")

    if fmt_tag == 1:
        if bits != 16:
            raise ValueError(f"Expected 16-bit PCM WAV, got {bits}-bit")
        count = len(data) // 2
        samples = list(struct.unpack(f"<{count}h", data[:count * 2]))
        return fmt_tag, rate, samples

    if fmt_tag == 0x0011:
        if bits != 4 or block_align < 4:
            raise ValueError("Invalid IMA ADPCM format header")
        if spb == 0:
            spb = (block_align - 4) * 2 + 1
        n_blocks = len(data) // block_align
        out: list[int] = []
        for b in range(n_blocks):
            boff = b * block_align
            predictor, index, _ = struct.unpack_from("<hBB", data, boff)
            if index > 88:
                index = 88
            out.append(predictor)
            for i in range(4, block_align):
                byte = data[boff + i]
                predictor, index = decode_ima_nibble(byte & 0x0F, predictor, index)
                out.append(predictor)
                predictor, index = decode_ima_nibble((byte >> 4) & 0x0F, predictor, index)
                out.append(predictor)
        if fact_samples is not None and fact_samples <= len(out):
            out = out[:fact_samples]
        return fmt_tag, rate, out

    raise ValueError(f"Unsupported WAV format tag: 0x{fmt_tag:04x}")


def snr_db(orig: list[int], dec: list[int]) -> float:
    n = min(len(orig), len(dec))
    if n == 0:
        return 0.0
    sig = 0.0
    err = 0.0
    for i in range(n):
        s = float(orig[i])
        d = float(orig[i] - dec[i])
        sig += s * s
        err += d * d
    if err <= 0.0:
        return 99.0
    return 10.0 * math.log10(sig / err)


def write_byte_array(lines: list[str], name: str, raw: bytes, comment: str) -> None:
    lines.append(f"/* {comment} ({len(raw)} bytes) */")
    lines.append(f"static const uint8_t {name}[{len(raw)}] = {{")
    per_line = 24
    for i in range(0, len(raw), per_line):
        chunk = raw[i:i + per_line]
        lines.append("    " + ",".join(f"0x{b:02X}" for b in chunk) + ",")
    lines.append("};")


def emit_header(path: Path, guard: str, struct_name: str, arr_prefix: str, table_name: str,
                entries: list[tuple[int, str, bytes, int]]) -> None:
    size = max(e[0] for e in entries) + 1
    lines = [
        "/* Auto-generated by tools/wav2h.py: 22.05 kHz mono 4-bit IMA ADPCM WAV assets. */",
        "/* Edit the WAVs in assets/audio/ (e.g. in Audacity), then run: python tools/wav2h.py */",
        f"#ifndef {guard}",
        f"#define {guard}",
        "#include <stdint.h>",
        f"#ifndef {struct_name.upper()}_DEFINED",
        f"#define {struct_name.upper()}_DEFINED",
        f"typedef struct {{ const uint8_t *data; uint32_t size; uint32_t samples; }} {struct_name};",
        "#endif",
        "",
    ]
    seen: dict[str, str] = {}
    refs: list[tuple[int, str, int, int]] = []
    for slot, label, raw, n_samples in entries:
        digest = hashlib.sha256(raw).hexdigest()
        if digest in seen:
            arr_name = seen[digest]
        else:
            arr_name = f"{arr_prefix}_{slot}"
            seen[digest] = arr_name
            dur = n_samples / float(TARGET_RATE)
            write_byte_array(lines, arr_name, raw, f"{label}, {dur:.3f} s, {n_samples} samples")
        refs.append((slot, arr_name, len(raw), n_samples))

    lines.append("")
    lines.append(f"static const {struct_name} {table_name}[{size}] = {{")
    for slot, arr_name, n_bytes, n_samples in refs:
        lines.append(f"    [{slot}] = {{ {arr_name}, {n_bytes}u, {n_samples}u }},")
    lines.append("};")
    lines.append(f"#define {table_name[:-6]}_COUNT {size}")
    lines.append(f"#endif /* {guard} */")
    lines.append("")
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("\n".join(lines), encoding="ascii")


def process_file(src_path: Path, dst_path: Path, is_loop: bool) -> tuple[bytes, int, float]:
    raw_in = src_path.read_bytes()
    fmt_tag, rate, samples = parse_wav(raw_in)
    if fmt_tag == 0x0011 and rate == TARGET_RATE:
        out_raw = raw_in
        if src_path.resolve() != dst_path.resolve():
            dst_path.parent.mkdir(parents=True, exist_ok=True)
            dst_path.write_bytes(out_raw)
        return out_raw, len(samples), 99.0

    ds = downsample_to_target(samples, rate, is_loop=is_loop)
    out_raw = encode_ima_wav(ds, rate=TARGET_RATE, block_align=BLOCK_ALIGN)
    dst_path.parent.mkdir(parents=True, exist_ok=True)
    dst_path.write_bytes(out_raw)
    _, _, dec = parse_wav(out_raw)
    quality = snr_db(ds, dec)
    return out_raw, len(ds), quality


def scan(src_dir: Path) -> tuple[list[tuple[int, str, Path]], list[tuple[int, str, Path]]]:
    sfx: dict[int, tuple[str, Path]] = {}
    music: dict[int, tuple[str, Path]] = {}
    for p in sorted(src_dir.iterdir()):
        m = FILE_RE.match(p.name)
        if not m or not p.is_file():
            continue
        kind, sid, name = m.group(1).lower(), int(m.group(2)), m.group(3)
        if kind == "sfx":
            if sid >= SFX_SLOT_LIMIT:
                raise ValueError(f"SFX slot {sid} out of range 0..{SFX_SLOT_LIMIT - 1}: {p.name}")
            if sid in sfx:
                raise ValueError(f"duplicate SFX slot {sid}: {p.name}")
            sfx[sid] = (name, p)
        else:
            if sid in music:
                raise ValueError(f"duplicate music slot {sid}: {p.name}")
            music[sid] = (name, p)
    return ([(i, sfx[i][0], sfx[i][1]) for i in sorted(sfx)],
            [(i, music[i][0], music[i][1]) for i in sorted(music)])


def main() -> int:
    ap = argparse.ArgumentParser(description="Pack WAVs into 22.05 kHz mono IMA ADPCM C headers.")
    ap.add_argument("--src", type=Path, default=None,
                    help="Folder with rendered WAVs named sfx_<id>_<name>.wav / music_<id>_<name>.wav "
                         "(default: assets/audio, else build/audio).")
    ap.add_argument("--assets", type=Path, default=Path("assets/audio"),
                    help="Folder for the ADPCM WAV assets (default: assets/audio).")
    ap.add_argument("--sfx-header", type=Path, default=Path("src/sfx_pcm.h"))
    ap.add_argument("--music-header", type=Path, default=Path("src/music_pcm.h"))
    args = ap.parse_args()

    assets = args.assets
    src_dir = args.src
    if src_dir is None:
        src_dir = assets if assets.is_dir() and any(assets.glob("sfx_*.wav")) else Path("build/audio")
    if not src_dir.is_dir():
        print(f"ERROR: source folder not found: {src_dir}", file=sys.stderr)
        return 1
    src_dir = src_dir.resolve()
    assets = assets.resolve()
    assets.mkdir(parents=True, exist_ok=True)

    try:
        sfx_list, music_list = scan(src_dir)
    except ValueError as e:
        print(f"ERROR: {e}", file=sys.stderr)
        return 1
    if not sfx_list and not music_list:
        print(f"ERROR: no sfx_<id>_<name>.wav / music_<id>_<name>.wav files in {src_dir}", file=sys.stderr)
        return 1

    def kind_report(tag: str, items: list[tuple[int, str, Path]], is_music: bool):
        out = []
        total = 0
        print(f"=== {tag} ===")
        for slot, name, path in items:
            dst = assets / path.name
            raw, n_samples, quality = process_file(path, dst, is_loop=is_music)
            total += len(raw)
            dur = n_samples / float(TARGET_RATE)
            q_str = "kept" if quality >= 98.9 else f"SNR {quality:.1f} dB"
            print(f"  [{slot:2d}] {name:<20s} {len(raw):7d} B  {n_samples:7d} smp  {dur:7.2f} s  ({q_str})")
            out.append((slot, name, raw, n_samples))
        return out, total

    sfx_entries: list[tuple[int, str, bytes, int]] = []
    music_entries: list[tuple[int, str, bytes, int]] = []
    total = 0
    if sfx_list:
        e, t = kind_report("SFX", sfx_list, False)
        sfx_entries = [(s, n, r, c) for s, n, r, c in e]
        total += t
        emit_header(args.sfx_header, "SFX_PCM_H", "SndWav", "SND_WAV", "SND_WAV_TABLE", sfx_entries)
    if music_list:
        e, t = kind_report("MUSIC", music_list, True)
        music_entries = [(s, n, r, c) for s, n, r, c in e]
        total += t
        emit_header(args.music_header, "MUSIC_PCM_H", "MusicWav", "MUSIC_WAV", "MUSIC_WAV_TABLE", music_entries)

    print("=== DONE ===")
    if sfx_entries:
        print(f"  SFX   WAVs : {sum(len(r) for _, _, r, _ in sfx_entries) / 1024:.1f} KB -> {args.sfx_header}")
    if music_entries:
        print(f"  Music WAVs : {sum(len(r) for _, _, r, _ in music_entries) / 1024 / 1024:.2f} MB -> {args.music_header}")
    print(f"  Total ADPCM audio: {total / 1024 / 1024:.2f} MB "
          f"(16-bit 44.1 kHz PCM equivalent ~ {total * 8 / 1024 / 1024:.2f} MB)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
