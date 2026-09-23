# assets/ — source artwork for the desktop build

Everything the XP-style desktop draws is either generated procedurally
from the scripts in `tools/` or derived from the one photo in this
folder. Nothing is copied from any commercial operating system.

## wallpaper-src-rolling-hills.jpg

| Field    | Value |
| -------- | ----- |
| Title    | *Rolling hills (Unsplash).jpg* |
| Author   | Bruno Soares, 2015 |
| Source   | https://commons.wikimedia.org/wiki/File:Rolling_hills_(Unsplash).jpg (originally https://unsplash.com/photos/ISKDP90vvgU) |
| Licence  | **CC0 1.0 Universal (Public Domain Dedication)** — no attribution required; credited here anyway |
| This copy | the 1280 px Wikimedia rendition, unmodified |

`tools/gen_wallpaper.py` crops it to 4:3, boosts saturation a little,
tints the upper sky towards a deeper blue, downsamples to 512x384 and
palettises it into `src/kernel/asset_wallpaper.c` (about 90 KiB of RLE
data). The kernel bilinearly upscales that to the framebuffer size once
at boot and caches the result. The 48x48 "user picture" on the Welcome
screen and in the Start menu header is a tile cut from the same photo.

This is deliberately *not* Microsoft's "Bliss" photograph, which is
copyrighted. It is a different, freely licensed picture of a similar
kind of scene.

## Icons

`tools/gen_icons.py` draws every icon (My Computer, folders, Recycle
Bin, globe, Notepad, Calculator, Paint palette, mine, cards, terminal,
Control Panel, Help, Run, Search, Log Off, Turn Off, games, user, clock,
WordPad) with Pillow primitives at 8x supersampling and emits
`src/kernel/asset_icons.c` (32x32 and 16x16 variants, alpha-keyed).
They are original drawings in the general spirit of early-2000s
desktop icons, not traced or extracted from any icon set.

## Regenerating

```bash
pip install pillow
python3 tools/gen_wallpaper.py     # -> src/kernel/asset_wallpaper.c
python3 tools/gen_icons.py         # -> src/kernel/asset_icons.c
```

Both generated `.c` files are checked in, so a normal `make` never
needs Pillow.
