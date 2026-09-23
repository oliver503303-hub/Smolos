#!/usr/bin/env python3
"""gen_wallpaper.py — build the desktop wallpaper + login-screen user
picture from the CC0 source photo in assets/.

Source: assets/wallpaper-src-rolling-hills.jpg
    "Rolling hills (Unsplash).jpg" by Bruno Soares, 2015.
    https://commons.wikimedia.org/wiki/File:Rolling_hills_(Unsplash).jpg
    Licence: CC0 1.0 Public Domain Dedication (no attribution required;
    credited anyway). We do NOT ship Microsoft's "Bliss" — this is a
    different, freely licensed photo of a similar scene.

Pipeline:
  1. crop the 1280x851 frame to a 4:3 window centred on the hill,
  2. boost saturation/contrast a little and tint the upper sky towards a
     deeper blue so it reads like a classic early-2000s desktop,
  3. downsample to 512x384 (the kernel bilinearly upscales to the
     framebuffer size at boot; 512x384x8bpp RLE keeps the kernel image
     well inside stage2's 575 KiB load window),
  4. cut a 48x48 tile for the Welcome-screen user picture,
  5. run tools/img2c.py on both to produce src/kernel/asset_wallpaper.c.

Run from the repo root:  python3 tools/gen_wallpaper.py
"""
import os
import subprocess
import sys

from PIL import Image, ImageEnhance

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, 'assets', 'wallpaper-src-rolling-hills.jpg')
OUT_C = os.path.join(ROOT, 'src', 'kernel', 'asset_wallpaper.c')
TMP = os.path.join(ROOT, 'build', 'assets')
os.makedirs(TMP, exist_ok=True)

im = Image.open(SRC).convert('RGB')
crop = im.crop((300, 200, 1101, 801)).resize((1024, 768), Image.LANCZOS)
crop = ImageEnhance.Color(crop).enhance(1.7)
crop = ImageEnhance.Contrast(crop).enhance(1.25)

# Sky tint: blend towards a deep blue at the top, fading to nothing by
# the horizon (~y=560 of 768).
px = crop.load()
deep = (46, 110, 214)
for y in range(560):
    a = 0.45 * (1.0 - y / 560.0)
    for x in range(1024):
        r, g, b = px[x, y]
        px[x, y] = (int(r * (1 - a) + deep[0] * a),
                    int(g * (1 - a) + deep[1] * a),
                    int(b * (1 - a) + deep[2] * a))

full = os.path.join(TMP, 'wallpaper-1024.png')
crop.save(full)
small = os.path.join(TMP, 'wallpaper-512.png')
crop.resize((512, 384), Image.LANCZOS).save(small)

# User picture: a 48x48 square from the hill region.
tile = crop.crop((560, 540, 800, 780)).resize((48, 48), Image.LANCZOS)
tile_path = os.path.join(TMP, 'userpic-48.png')
tile.save(tile_path)

img2c = os.path.join(ROOT, 'tools', 'img2c.py')
subprocess.check_call([sys.executable, img2c, '--name', 'img_wallpaper',
                       '--colors', '256',
                       '--comment', 'CC0 photo by Bruno Soares (Unsplash via '
                       'Wikimedia Commons), see tools/gen_wallpaper.py',
                       small, OUT_C])
subprocess.check_call([sys.executable, img2c, '--name', 'img_userpic',
                       '--colors', '64', '--append',
                       tile_path, OUT_C])
print('wrote', OUT_C)
