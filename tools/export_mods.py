#!/usr/bin/env python3
"""Export editable tile-atlas mod packs (RGBA PNG sheets) from a project's extracted data.

Generic, config-driven (no game names hardcoded).  Zero third-party dependencies.

Manifest (JSON, default tools/mods.json, run from the project root):

    {
      "title": "My Game",
      "tiles": "src/assets.h:TILE_DATA",        # 8192-byte tile array: bank 0 (bg) +4096 (sprites)
      "rgb": "src/pallete.h:VIDEO_RGB_TABLE",  # 64 x RGB table (VIDEO_RGB_TABLE or uint8_t[64][3])
      "themes": {                               # theme name -> 32-byte colours array (8 x 4 colours)
        "main": "src/assets.h:GAME_COLORS"
      },
      "layers": { "bg": 0, "spr": 1 },          # optional: tile bank for bg/spr sheets (default 0/1)
      "packs": {                                # output pack name -> scale / optional sample polish
        "template_1x":  { "scale": 1 },
        "hd_smooth_2x": { "scale": 2, "boost": 1.18, "bright": 1.04 }
      }
    }

If a project renders sprites from the same tile bank as the background, set both layers to 0:
colours still come from the proper palette group (bg = colors[pal*4], sprites = colors[16+pal*4]).

Arrays are `static const ... NAME[...] = { ... };` C initialisers in the given header (paths are
relative to the project root; arrays without a file prefix reuse the "tiles" header).

Output (under --out, default `mods`):
    mods/<pack>/<theme>/bg_p0.png .. bg_p3.png    background tiles per palette 0..3
    mods/<pack>/<theme>/spr_p0.png .. spr_p3.png  sprite tiles per palette 0..3
    mods/README.txt                               generic instructions for pack authors

Sheet sizes: always a 16 x 16 grid (256 tiles), RGBA:
    scale 1 -> 128x128 (8x8 px/tile), scale 2 -> 256x256 (16x16), scale 4 -> 512x512 (32x32).
Colour index 0 is transparent.  scale 2/4 packs are generated with AdvMAME Scale2x (applied once
for 2x, twice for 4x); optional "boost"/"bright" add a subtle saturation/brightness polish to
opaque pixels of sample HD packs.

Examples:
    python tools/export_mods.py
    python tools/export_mods.py --config tools/mods.json --out mods --pack hd_smooth_2x
"""
from __future__ import annotations

import argparse
import json
import re
import struct
import sys
import zlib
from pathlib import Path

DEFAULT_MANIFEST = {
    "title": "Tile/Sprite C11 + SDL2 project",
    "tiles": "src/assets.h:TILE_DATA",
    "rgb": "src/pallete.h:VIDEO_RGB_TABLE",
    "themes": {"main": "src/assets.h:GAME_COLORS"},
    "packs": {
        "template_1x": {"scale": 1},
        "hd_smooth_2x": {"scale": 2, "boost": 1.18, "bright": 1.04},
    },
}

def strip_c_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    text = re.sub(r"//[^\n]*", " ", text)
    return text


def parse_c_array(text: str, name: str) -> list[int]:
    """Return all integer literals inside `... NAME[...] = { ... };` (braces/commas ignored)."""
    clean = strip_c_comments(text)
    pat = re.compile(
        r"\b" + re.escape(name) + r"\s*\[[^\]]*\](?:\s*\[[^\]]*\])?\s*=\s*\{(.*?)\};",
        re.S,
    )
    m = pat.search(clean)
    if not m:
        raise ValueError(f"C array not found: {name}")
    vals = [int(tok, 0) for tok in re.findall(r"0[xX][0-9A-Fa-f]+|\d+", m.group(1))]
    return vals


def split_spec(spec: str, default_file: str | None) -> tuple[str, str]:
    if ":" in spec:
        f, arr = spec.rsplit(":", 1)
        return f, arr
    if default_file is None:
        raise ValueError(f"array reference needs a file prefix: {spec}")
    return default_file, spec


def resolve_path(path_str: str, config_path: Path) -> Path:
    """Manifest paths are relative to the project root (CWD); also try config-relative fallbacks."""
    p = Path(path_str)
    if p.is_absolute() or p.exists():
        return p
    for base in (config_path.parent.parent, config_path.parent):
        cand = base / path_str
        if cand.exists():
            return cand
    return p


def load_arrays(cache: dict[Path, str], file_str: str, config_path: Path) -> str:
    path = resolve_path(file_str, config_path)
    if path not in cache:
        if not path.exists():
            raise FileNotFoundError(f"header not found: {file_str} (looked at {path})")
        cache[path] = path.read_text(encoding="utf-8", errors="replace")
    return cache[path]


def write_png_rgba(path: Path, w: int, h: int, pixels: bytearray) -> None:
    """Write an 8-bit RGBA PNG using only stdlib zlib + struct."""
    def chunk(tag: bytes, data: bytes) -> bytes:
        crc = zlib.crc32(tag + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)

    raw = bytearray()
    stride = w * 4
    for y in range(h):
        raw.append(0)  # filter type 0 (None)
        raw.extend(pixels[y * stride:(y + 1) * stride])

    ihdr = struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)
    compressed = zlib.compress(bytes(raw), level=9)
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", compressed) + chunk(b"IEND", b"")
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(png)


def decode_tile(tile_data: list[int], bank: int, tile: int) -> list[list[int]]:
    """8x8 matrix of colour indices 0..3 from 2bpp tile data (16 bytes/tile)."""
    base = bank * 4096 + tile * 16
    out: list[list[int]] = []
    for row in range(8):
        lo = tile_data[base + row]
        hi = tile_data[base + row + 8]
        r = []
        for col in range(8):
            bit = 7 - col
            r.append(((lo >> bit) & 1) | (((hi >> bit) & 1) << 1))
        out.append(r)
    return out


def scale2x_grid(grid: list[list[tuple[int, int, int, int]]]) -> list[list[tuple[int, int, int, int]]]:
    """AdvMAME Scale2x / EPX on a square RGBA grid (borders clamped) -> 2n x 2n grid."""
    n = len(grid)

    def px(x: int, y: int) -> tuple[int, int, int, int]:
        if x < 0:
            x = 0
        elif x >= n:
            x = n - 1
        if y < 0:
            y = 0
        elif y >= n:
            y = n - 1
        return grid[y][x]

    out = [[(0, 0, 0, 0)] * (n * 2) for _ in range(n * 2)]
    for y in range(n):
        for x in range(n):
            E = px(x, y)
            B = px(x, y - 1)
            D = px(x - 1, y)
            F = px(x + 1, y)
            H = px(x, y + 1)
            e0 = e1 = e2 = e3 = E
            if B != H and D != F:
                if D == B:
                    e0 = D
                if B == F:
                    e1 = F
                if D == H:
                    e2 = D
                if H == F:
                    e3 = F
            out[y * 2][x * 2] = e0
            out[y * 2][x * 2 + 1] = e1
            out[y * 2 + 1][x * 2] = e2
            out[y * 2 + 1][x * 2 + 1] = e3
    return out


def polish_rgb(rgb: tuple[int, int, int], boost: float, bright: float) -> tuple[int, int, int]:
    """Optional sample-pack polish: saturation boost and gentle brightness lift."""
    r, g, b = rgb
    avg = (r + g + b) / 3.0

    def ch(v: float) -> int:
        nv = (avg + (v - avg) * boost) * bright
        return 0 if nv < 0 else (255 if nv > 255 else int(round(nv)))

    return (ch(r), ch(g), ch(b))


def build_sheet(
    tile_data: list[int],
    rgb_table: list[tuple[int, int, int]],
    colors32: list[int],
    tile_bank: int,
    pal_group: int,
    pal_idx: int,
    scale: int,
    boost: float,
    bright: float,
) -> tuple[int, int, bytearray]:
    tpx = 8 * scale
    size = 16 * tpx
    buf = bytearray(size * size * 4)
    pal_base = (0 if pal_group == 0 else 16) + pal_idx * 4
    do_polish = (boost != 1.0 or bright != 1.0)

    for tile in range(256):
        idx_grid = decode_tile(tile_data, tile_bank, tile)
        rgba: list[list[tuple[int, int, int, int]]] = []
        for row in range(8):
            rr: list[tuple[int, int, int, int]] = []
            for col in range(8):
                ci = idx_grid[row][col]
                if ci == 0:
                    rr.append((0, 0, 0, 0))
                else:
                    rgb = rgb_table[colors32[pal_base + ci] & 0x3F]
                    rr.append((rgb[0], rgb[1], rgb[2], 255))
            rgba.append(rr)

        grid = rgba
        for _ in range({1: 0, 2: 1, 4: 2}[scale]):
            grid = scale2x_grid(grid)

        ox = (tile & 15) * tpx
        oy = (tile >> 4) * tpx
        for row in range(tpx):
            for col in range(tpx):
                r, g, b, a = grid[row][col]
                if a == 0:
                    continue
                if do_polish:
                    r, g, b = polish_rgb((r, g, b), boost, bright)
                off = ((oy + row) * size + (ox + col)) * 4
                buf[off] = r
                buf[off + 1] = g
                buf[off + 2] = b
                buf[off + 3] = a
    return size, size, buf


def write_readme(out_dir: Path, title: str, pack_names: list[str], pack_cfg: dict, theme_names: list[str]) -> None:
    out_dir.mkdir(parents=True, exist_ok=True)
    lines = [
        f"{title} - PNG/BMP/TGA Mod Packs",
        "=" * max(8, len(title) + 20),
        "Toggle live in-game: F3 (next pack) / Shift+F3 (previous pack)",
        "Or start directly:   <exe> --mod <pack_name>",
        "",
        "Included packs:",
    ]
    for name in pack_names:
        cfg = pack_cfg[name]
        sc = cfg["scale"]
        note = "exact 1x sheets (drawing template)" if sc == 1 else f"{sc}x upscaled sample sheets"
        lines.append(f"  {name:<16} - {128 * sc}x{128 * sc} RGBA, {note}")
    lines += [
        "",
        "Create your own pack:",
        "  1. Copy the 1x template pack to mods/my_pack",
        "  2. Edit any PNG (16x16 grid of tiles, 256 tiles total):",
        "       128x128 = 1x (8x8 px/tile)",
        "       256x256 = 2x HD (16x16 px/tile)",
        "       512x512 = 4x HD (32x32 px/tile)",
        "  3. Folder layout inside a pack (themes configured by the game):",
        "       <theme>/bg_p0.png .. bg_p3.png     background tiles per palette 0..3",
        "       <theme>/spr_p0.png .. spr_p3.png   sprite tiles per palette 0..3",
        "       <theme>/bg.png, <theme>/spr.png    fallback for all palettes",
        "       bg_p0.png ..., bg.png, spr.png     fallback for every theme",
        "     Lookup priority (most specific first):",
        "       <theme>/<bg|spr>_p<pal>.png -> <theme>/<bg|spr>.png",
        "       -> <bg|spr>_p<pal>.png -> <bg|spr>.png",
        "     Missing sheets and transparent pixels (alpha 0) fall back to the built-in tiles.",
        "  4. Packs are read from mods/ next to the exe, one folder up, or in the working directory.",
        f"  Themes in this project: {', '.join(theme_names)}",
        "  Regenerate sheets from the project data: python tools/export_mods.py",
        "",
    ]
    (out_dir / "README.txt").write_text("\n".join(lines), encoding="utf-8")


def main() -> int:
    ap = argparse.ArgumentParser(description="Export tile-atlas mod packs from a config-driven manifest.")
    ap.add_argument("--config", default="tools/mods.json", help="manifest JSON (default: tools/mods.json)")
    ap.add_argument("--out", default="mods", help="output mods directory (default: mods)")
    ap.add_argument("--pack", action="append", default=[], help="only export this pack (repeatable)")
    args = ap.parse_args()

    cfg_path = Path(args.config)
    if cfg_path.exists():
        manifest = json.loads(cfg_path.read_text(encoding="utf-8"))
    else:
        if args.config != "tools/mods.json":
            print(f"ERROR: manifest not found: {cfg_path}", file=sys.stderr)
            return 1
        print("No tools/mods.json found; using default manifest (works only if project arrays match it).")
        manifest = json.loads(json.dumps(DEFAULT_MANIFEST))

    title = manifest.get("title", DEFAULT_MANIFEST["title"])
    packs: dict = manifest.get("packs", DEFAULT_MANIFEST["packs"])
    themes: dict = manifest.get("themes", {})
    if not themes:
        print("ERROR: manifest has no 'themes'", file=sys.stderr)
        return 1

    files: dict[Path, str] = {}
    try:
        tiles_file, tiles_arr = split_spec(manifest.get("tiles", DEFAULT_MANIFEST["tiles"]), None)
        tile_data = parse_c_array(load_arrays(files, tiles_file, cfg_path), tiles_arr)
        if len(tile_data) < 8192:
            raise ValueError(f"{tiles_arr}: expected 8192 bytes (2 tile banks x 256 tiles), got {len(tile_data)}")
        tile_data = tile_data[:8192]

        rgb_file, rgb_arr = split_spec(manifest.get("rgb", DEFAULT_MANIFEST["rgb"]), None)
        rgb_vals = parse_c_array(load_arrays(files, rgb_file, cfg_path), rgb_arr)
        if len(rgb_vals) < 192:
            raise ValueError(f"{rgb_arr}: expected 64 RGB entries (192 bytes/numbers), got {len(rgb_vals)}")
        rgb_table = [(rgb_vals[i * 3], rgb_vals[i * 3 + 1], rgb_vals[i * 3 + 2]) for i in range(64)]

        theme_cols: dict[str, list[int]] = {}
        for tname, spec in themes.items():
            f, arr = split_spec(spec, tiles_file)
            vals = parse_c_array(load_arrays(files, f, cfg_path), arr)
            if len(vals) < 32:
                raise ValueError(f"{arr}: expected 32 colour indices (8 palettes x 4), got {len(vals)}")
            theme_cols[tname] = vals[:32]
    except (ValueError, FileNotFoundError, json.JSONDecodeError) as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1

    for pname, pcfg in packs.items():
        sc = int(pcfg.get("scale", 1))
        if sc not in (1, 2, 4):
            print(f"ERROR: pack {pname}: scale must be 1, 2 or 4", file=sys.stderr)
            return 1

    layers_cfg = manifest.get("layers", {})
    if not isinstance(layers_cfg, dict):
        print("ERROR: manifest 'layers' must be an object like {\"bg\": 0, \"spr\": 1}", file=sys.stderr)
        return 1
    layer_defs: list[tuple[str, int]] = []
    for lname, default_bank in (("bg", 0), ("spr", 1)):
        bank = int(layers_cfg.get(lname, default_bank))
        if bank not in (0, 1):
            print(f"ERROR: layer {lname}: tile bank must be 0 or 1", file=sys.stderr)
            return 1
        layer_defs.append((lname, bank))

    out_dir = Path(args.out)
    selected = [n for n in packs if not args.pack or n in args.pack]
    for missing in args.pack:
        if missing not in packs:
            print(f"ERROR: pack not in manifest: {missing}", file=sys.stderr)
            return 1

    total_bytes = 0
    for pname in selected:
        pcfg = packs[pname]
        sc = int(pcfg.get("scale", 1))
        boost = float(pcfg.get("boost", 1.0))
        bright = float(pcfg.get("bright", 1.0))
        count = 0
        pack_bytes = 0
        for tname, colors32 in theme_cols.items():
            for pal_group, (lname, tile_bank) in enumerate(layer_defs):
                for pal in range(4):
                    w, h, px = build_sheet(tile_data, rgb_table, colors32, tile_bank, pal_group, pal, sc, boost, bright)
                    out = out_dir / pname / tname / f"{lname}_p{pal}.png"
                    write_png_rgba(out, w, h, px)
                    count += 1
                    pack_bytes += out.stat().st_size
        total_bytes += pack_bytes
        print(f"Generated {pname}: {count} PNG sheets {128 * sc}x{128 * sc} RGBA, {pack_bytes / 1024:.1f} KB -> {out_dir / pname}")

    all_pack_names = list(packs.keys())
    write_readme(out_dir, title, all_pack_names, packs, list(theme_cols.keys()))
    print(f"Wrote {out_dir / 'README.txt'}; themes: {', '.join(theme_cols.keys())}; total PNG bytes: {total_bytes}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
