Magic Jewelry - PNG/BMP/TGA Mod Packs
=================================
Toggle live in-game: F3 (next pack) / Shift+F3 (previous pack)
Or start directly:   <exe> --mod <pack_name>

Included packs:
  template_1x      - 128x128 RGBA, exact 1x sheets (drawing template)
  hd_smooth_2x     - 256x256 RGBA, 2x upscaled sample sheets

Create your own pack:
  1. Copy the 1x template pack to mods/my_pack
  2. Edit any PNG (16x16 grid of tiles, 256 tiles total):
       128x128 = 1x (8x8 px/tile)
       256x256 = 2x HD (16x16 px/tile)
       512x512 = 4x HD (32x32 px/tile)
  3. Folder layout inside a pack (themes configured by the game):
       <theme>/bg_p0.png .. bg_p3.png     background tiles per palette 0..3
       <theme>/spr_p0.png .. spr_p3.png   sprite tiles per palette 0..3
       <theme>/bg.png, <theme>/spr.png    fallback for all palettes
       bg_p0.png ..., bg.png, spr.png     fallback for every theme
     Lookup priority (most specific first):
       <theme>/<bg|spr>_p<pal>.png -> <theme>/<bg|spr>.png
       -> <bg|spr>_p<pal>.png -> <bg|spr>.png
     Missing sheets and transparent pixels (alpha 0) fall back to the built-in tiles.
  4. Packs are read from mods/ next to the exe, one folder up, or in the working directory.
  Themes in this project: main
  Regenerate sheets from the project data: python tools/export_mods.py
