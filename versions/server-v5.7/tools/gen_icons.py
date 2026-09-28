#!/usr/bin/env python3
"""gen_icons.py — draw SmolOS's desktop / Start-menu icon set and emit
src/kernel/asset_icons.c via tools/img2c.py.

Every icon is drawn procedurally here with Pillow (no third-party
artwork, nothing traced from any commercial OS) at 8x supersampling and
downsampled to 32x32 and 16x16 with an alpha channel. img2c reserves
palette index 0 for transparent pixels so the blitter can composite them
over the wallpaper.

Run from the repo root:  python3 tools/gen_icons.py
"""
import os
import subprocess
import sys

from PIL import Image, ImageDraw

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT_C = os.path.join(ROOT, 'src', 'kernel', 'asset_icons.c')
TMP = os.path.join(ROOT, 'build', 'assets', 'icons')
os.makedirs(TMP, exist_ok=True)

S = 8            # supersample factor
N = 32 * S       # canvas size


def canvas():
    im = Image.new('RGBA', (N, N), (0, 0, 0, 0))
    return im, ImageDraw.Draw(im)


def lerp(a, b, t):
    return tuple(int(a[i] + (b[i] - a[i]) * t) for i in range(3))


def vgrad(im, box, top, bottom, mask=None):
    """Vertical gradient inside box, optionally clipped by a mask image."""
    x0, y0, x1, y1 = box
    layer = Image.new('RGBA', im.size, (0, 0, 0, 0))
    d = ImageDraw.Draw(layer)
    h = max(1, y1 - y0)
    for y in range(y0, y1):
        d.line([(x0, y), (x1 - 1, y)], fill=lerp(top, bottom, (y - y0) / h) + (255,))
    if mask is not None:
        im.paste(layer, (0, 0), mask)
    else:
        im.alpha_composite(layer)


def shape_mask(fn):
    m = Image.new('L', (N, N), 0)
    fn(ImageDraw.Draw(m))
    return m


def rrect_mask(box, r):
    return shape_mask(lambda d: d.rounded_rectangle(box, radius=r, fill=255))


def ellipse_mask(box):
    return shape_mask(lambda d: d.ellipse(box, fill=255))


def poly_mask(pts):
    return shape_mask(lambda d: d.polygon(pts, fill=255))


def outline(im, mask_fn, color, width=S):
    d = ImageDraw.Draw(im)
    mask_fn(d, color, width)


def p(v):
    return int(v * S)


# --------------------------------------------------------------------
# Icons. Each returns an RGBA image N x N.
# --------------------------------------------------------------------
def icon_mycomputer():
    im, d = canvas()
    # stand
    vgrad(im, (p(10), p(24), p(22), p(28)), (200, 200, 190), (130, 130, 120),
          rrect_mask((p(10), p(24), p(22), p(28)), p(1)))
    vgrad(im, (p(7), p(27), p(25), p(30)), (215, 215, 205), (120, 120, 110),
          rrect_mask((p(7), p(27), p(25), p(30)), p(1)))
    # bezel
    vgrad(im, (p(2), p(3), p(30), p(24)), (236, 233, 216), (170, 165, 150),
          rrect_mask((p(2), p(3), p(30), p(24)), p(2)))
    d.rounded_rectangle((p(2), p(3), p(30) - 1, p(24) - 1), radius=p(2),
                        outline=(90, 90, 80, 255), width=S)
    # screen
    vgrad(im, (p(5), p(6), p(27), p(21)), (60, 130, 240), (20, 60, 170),
          rrect_mask((p(5), p(6), p(27), p(21)), p(1)))
    d.rectangle((p(5), p(6), p(27) - 1, p(21) - 1), outline=(20, 30, 60, 255), width=S)
    # glare
    d.polygon([(p(6), p(7)), (p(15), p(7)), (p(6), p(14))], fill=(150, 200, 255, 120))
    return im


def icon_folder(paper=True):
    im, d = canvas()
    # back
    vgrad(im, (p(2), p(6), p(30), p(28)), (255, 230, 140), (220, 170, 60),
          rrect_mask((p(2), p(6), p(30), p(28)), p(2)))
    d.polygon([(p(2), p(6)), (p(12), p(6)), (p(14), p(4)), (p(2), p(4))],
              fill=(240, 200, 90, 255))
    if paper:
        d.rectangle((p(8), p(9), p(24), p(24)), fill=(255, 255, 255, 255),
                    outline=(120, 120, 120, 255), width=S // 2)
        for i in range(4):
            d.line([(p(10), p(12 + i * 3)), (p(22), p(12 + i * 3))],
                   fill=(150, 150, 160, 255), width=S // 2)
    # front flap
    vgrad(im, (p(2), p(13), p(30), p(28)), (255, 220, 110), (225, 160, 40),
          rrect_mask((p(2), p(13), p(30), p(28)), p(2)))
    d.rounded_rectangle((p(2), p(13), p(30) - 1, p(28) - 1), radius=p(2),
                        outline=(160, 110, 20, 255), width=S // 2)
    return im


def icon_recycle():
    im, d = canvas()
    body = poly_mask([(p(7), p(9)), (p(25), p(9)), (p(23), p(29)), (p(9), p(29))])
    vgrad(im, (p(7), p(9), p(25), p(29)), (200, 220, 240), (110, 140, 180), body)
    d.polygon([(p(7), p(9)), (p(25), p(9)), (p(23), p(29)), (p(9), p(29))],
              outline=(60, 80, 110, 255), width=S // 2)
    # ribs
    for x in (12, 16, 20):
        d.line([(p(x), p(11)), (p(x), p(27))], fill=(70, 95, 130, 150), width=S // 2)
    # lid
    vgrad(im, (p(5), p(6), p(27), p(10)), (225, 235, 245), (140, 165, 200),
          rrect_mask((p(5), p(6), p(27), p(10)), p(1)))
    d.rounded_rectangle((p(5), p(6), p(27) - 1, p(10) - 1), radius=p(1),
                        outline=(60, 80, 110, 255), width=S // 2)
    d.rectangle((p(13), p(4), p(19), p(6)), fill=(140, 165, 200, 255),
                outline=(60, 80, 110, 255), width=S // 2)
    # recycle arrows (green triangle hint)
    d.polygon([(p(16), p(14)), (p(20), p(21)), (p(12), p(21))],
              outline=(30, 120, 40, 255), width=S)
    return im


def icon_network():
    im, d = canvas()
    # globe
    vgrad(im, (p(4), p(4), p(28), p(28)), (120, 190, 255), (20, 80, 190),
          ellipse_mask((p(4), p(4), p(28), p(28))))
    # land
    d.polygon([(p(8), p(12)), (p(14), p(8)), (p(18), p(11)), (p(14), p(16)), (p(9), p(16))],
              fill=(70, 170, 70, 255))
    d.polygon([(p(17), p(17)), (p(24), p(15)), (p(25), p(21)), (p(20), p(25)), (p(16), p(22))],
              fill=(70, 170, 70, 255))
    d.ellipse((p(4), p(4), p(28) - 1, p(28) - 1), outline=(20, 50, 110, 255), width=S // 2)
    # meridians
    d.ellipse((p(10), p(4), p(22) - 1, p(28) - 1), outline=(255, 255, 255, 90), width=S // 2)
    d.line([(p(4), p(16)), (p(28), p(16))], fill=(255, 255, 255, 90), width=S // 2)
    return im


def icon_browser():
    # a browser window (blue title bar, white page) with a globe in front
    im, d = canvas()
    win = rrect_mask((p(2), p(4), p(26), p(24)), p(2))
    vgrad(im, (p(2), p(4), p(26), p(24)), (250, 250, 250), (220, 228, 240), win)
    vgrad(im, (p(2), p(4), p(26), p(9)), (80, 140, 235), (30, 85, 200),
          rrect_mask((p(2), p(4), p(26), p(9)), p(2)))
    d.rectangle((p(4), p(11), p(15), p(12)), fill=(150, 160, 180, 255))
    d.rectangle((p(4), p(14), p(12), p(15)), fill=(150, 160, 180, 255))
    d.rectangle((p(4), p(17), p(13), p(18)), fill=(150, 160, 180, 255))
    d.rounded_rectangle((p(2), p(4), p(26) - 1, p(24) - 1), radius=p(2), outline=(40, 70, 130, 255), width=S // 2)
    g = (p(14), p(12), p(30), p(28))
    vgrad(im, g, (120, 190, 255), (20, 80, 190), ellipse_mask(g))
    d.polygon([(p(17), p(17)), (p(21), p(14)), (p(24), p(16)), (p(21), p(20)), (p(18), p(20))], fill=(70, 170, 70, 255))
    d.polygon([(p(23), p(22)), (p(28), p(20)), (p(28), p(24)), (p(25), p(27)), (p(22), p(25))], fill=(70, 170, 70, 255))
    d.ellipse((g[0], g[1], g[2] - 1, g[3] - 1), outline=(20, 50, 110, 255), width=S // 2)
    d.ellipse((p(18), p(12), p(26) - 1, p(28) - 1), outline=(255, 255, 255, 90), width=S // 2)
    d.line([(p(14), p(20)), (p(30), p(20))], fill=(255, 255, 255, 90), width=S // 2)
    return im


def icon_notepad():
    im, d = canvas()
    # page with folded corner
    page = poly_mask([(p(6), p(3)), (p(22), p(3)), (p(27), p(8)), (p(27), p(29)), (p(6), p(29))])
    vgrad(im, (p(6), p(3), p(27), p(29)), (255, 255, 255), (225, 225, 230), page)
    d.polygon([(p(6), p(3)), (p(22), p(3)), (p(27), p(8)), (p(27), p(29)), (p(6), p(29))],
              outline=(90, 90, 110, 255), width=S // 2)
    d.polygon([(p(22), p(3)), (p(27), p(8)), (p(22), p(8))], fill=(200, 200, 210, 255),
              outline=(90, 90, 110, 255), width=S // 2)
    for i in range(6):
        d.line([(p(9), p(11 + i * 3)), (p(24), p(11 + i * 3))],
               fill=(100, 130, 200, 255), width=S // 2)
    # spiral binding
    for x in range(8, 22, 3):
        d.ellipse((p(x), p(1), p(x + 2), p(5)), outline=(80, 80, 90, 255), width=S // 2)
    return im


def icon_calculator():
    im, d = canvas()
    vgrad(im, (p(5), p(2), p(27), p(30)), (215, 215, 225), (140, 140, 155),
          rrect_mask((p(5), p(2), p(27), p(30)), p(2)))
    d.rounded_rectangle((p(5), p(2), p(27) - 1, p(30) - 1), radius=p(2),
                        outline=(60, 60, 75, 255), width=S // 2)
    d.rectangle((p(8), p(5), p(24), p(11)), fill=(190, 230, 190, 255),
                outline=(60, 80, 60, 255), width=S // 2)
    d.text((p(15), p(6)), '0', fill=(30, 50, 30, 255))
    for r in range(4):
        for c in range(4):
            col = (60, 90, 200, 255) if c == 3 else (245, 245, 250, 255)
            d.rectangle((p(8 + c * 4.2), p(13 + r * 4), p(11 + c * 4.2), p(16 + r * 4)),
                        fill=col, outline=(70, 70, 80, 255), width=S // 2)
    return im


def icon_paint():
    im, d = canvas()
    # palette (rounded blob)
    vgrad(im, (p(3), p(6), p(29), p(29)), (250, 235, 200), (205, 170, 120),
          ellipse_mask((p(3), p(6), p(29), p(29))))
    d.ellipse((p(3), p(6), p(29) - 1, p(29) - 1), outline=(120, 90, 50, 255), width=S // 2)
    d.ellipse((p(18), p(19), p(25), p(26)), fill=(0, 0, 0, 0))
    for (x, y, c) in ((8, 11, (220, 40, 40)), (14, 9, (250, 200, 30)),
                      (20, 11, (40, 120, 230)), (9, 18, (50, 170, 60)),
                      (13, 23, (170, 60, 200))):
        d.ellipse((p(x), p(y), p(x + 4), p(y + 4)), fill=c + (255,),
                  outline=(80, 60, 40, 255), width=S // 2)
    # brush
    d.line([(p(29), p(3)), (p(19), p(17))], fill=(150, 100, 50, 255), width=p(2))
    d.line([(p(20), p(16)), (p(17), p(20))], fill=(60, 60, 60, 255), width=p(2))
    return im


def icon_minesweeper():
    im, d = canvas()
    vgrad(im, (p(2), p(2), p(30), p(30)), (215, 215, 215), (170, 170, 170),
          rrect_mask((p(2), p(2), p(30), p(30)), p(1)))
    d.rectangle((p(2), p(2), p(30) - 1, p(30) - 1), outline=(110, 110, 110, 255), width=S // 2)
    d.line([(p(2), p(2)), (p(30), p(2))], fill=(255, 255, 255, 255), width=S)
    d.line([(p(2), p(2)), (p(2), p(30))], fill=(255, 255, 255, 255), width=S)
    # mine
    d.ellipse((p(9), p(9), p(23), p(23)), fill=(20, 20, 20, 255))
    for (x0, y0, x1, y1) in ((16, 5, 16, 27), (5, 16, 27, 16), (8, 8, 24, 24), (8, 24, 24, 8)):
        d.line([(p(x0), p(y0)), (p(x1), p(y1))], fill=(20, 20, 20, 255), width=p(1.5))
    d.ellipse((p(12), p(12), p(15), p(15)), fill=(255, 255, 255, 255))
    return im


def icon_solitaire():
    im, d = canvas()
    # back card (red-backed)
    vgrad(im, (p(11), p(3), p(29), p(27)), (255, 255, 255), (230, 230, 230),
          rrect_mask((p(11), p(3), p(29), p(27)), p(2)))
    d.rounded_rectangle((p(11), p(3), p(29) - 1, p(27) - 1), radius=p(2),
                        outline=(80, 80, 80, 255), width=S // 2)
    d.rectangle((p(13), p(5), p(27), p(25)), fill=(190, 40, 40, 255))
    # front card (ace of spades-ish)
    vgrad(im, (p(3), p(7), p(21), p(31)), (255, 255, 255), (235, 235, 235),
          rrect_mask((p(3), p(7), p(21), p(31)), p(2)))
    d.rounded_rectangle((p(3), p(7), p(21) - 1, p(31) - 1), radius=p(2),
                        outline=(80, 80, 80, 255), width=S // 2)
    d.polygon([(p(12), p(12)), (p(17), p(19)), (p(7), p(19))], fill=(20, 20, 20, 255))
    d.ellipse((p(6), p(16), p(12), p(22)), fill=(20, 20, 20, 255))
    d.ellipse((p(12), p(16), p(18), p(22)), fill=(20, 20, 20, 255))
    d.rectangle((p(11), p(20), p(13), p(26)), fill=(20, 20, 20, 255))
    return im


def icon_terminal():
    im, d = canvas()
    vgrad(im, (p(2), p(4), p(30), p(28)), (60, 120, 220), (20, 50, 140),
          rrect_mask((p(2), p(4), p(30), p(28)), p(2)))
    d.rectangle((p(4), p(9), p(28), p(26)), fill=(0, 0, 0, 255))
    d.rounded_rectangle((p(2), p(4), p(30) - 1, p(28) - 1), radius=p(2),
                        outline=(10, 25, 70, 255), width=S // 2)
    d.text((p(6), p(11)), 'C:\\>', fill=(220, 220, 220, 255))
    d.rectangle((p(6), p(19), p(11), p(22)), fill=(220, 220, 220, 255))
    return im


def icon_controlpanel():
    im, d = canvas()
    vgrad(im, (p(3), p(5), p(29), p(27)), (240, 240, 250), (180, 185, 210),
          rrect_mask((p(3), p(5), p(29), p(27)), p(2)))
    d.rounded_rectangle((p(3), p(5), p(29) - 1, p(27) - 1), radius=p(2),
                        outline=(70, 80, 120, 255), width=S // 2)
    for (x, y, c) in ((7, 9, (220, 60, 60)), (14, 9, (60, 160, 60)), (21, 9, (60, 90, 220)),
                      (7, 17, (240, 190, 40)), (14, 17, (160, 60, 200)), (21, 17, (60, 180, 200))):
        d.rounded_rectangle((p(x), p(y), p(x + 5), p(y + 5)), radius=p(1), fill=c + (255,))
    return im


def icon_help():
    im, d = canvas()
    vgrad(im, (p(4), p(4), p(28), p(28)), (120, 180, 255), (20, 70, 190),
          ellipse_mask((p(4), p(4), p(28), p(28))))
    d.ellipse((p(4), p(4), p(28) - 1, p(28) - 1), outline=(10, 40, 110, 255), width=S // 2)
    d.arc((p(11), p(8), p(21), p(18)), start=200, end=90, fill=(255, 255, 255, 255), width=p(2.5))
    d.line([(p(16), p(17)), (p(16), p(21))], fill=(255, 255, 255, 255), width=p(2.5))
    d.ellipse((p(14.5), p(23), p(17.5), p(26)), fill=(255, 255, 255, 255))
    return im


def icon_run():
    im, d = canvas()
    vgrad(im, (p(3), p(5), p(29), p(27)), (255, 255, 255), (215, 220, 235),
          rrect_mask((p(3), p(5), p(29), p(27)), p(2)))
    d.rounded_rectangle((p(3), p(5), p(29) - 1, p(27) - 1), radius=p(2),
                        outline=(60, 80, 140, 255), width=S // 2)
    d.rectangle((p(3), p(5), p(29), p(9)), fill=(40, 90, 210, 255))
    d.polygon([(p(9), p(13)), (p(23), p(19)), (p(9), p(25))], fill=(40, 160, 60, 255))
    return im


def icon_search():
    im, d = canvas()
    d.ellipse((p(4), p(4), p(21), p(21)), fill=(200, 230, 255, 255),
              outline=(60, 80, 120, 255), width=p(2))
    d.line([(p(18), p(18)), (p(28), p(28))], fill=(150, 100, 50, 255), width=p(3.5))
    d.polygon([(p(7), p(8)), (p(12), p(6)), (p(7), p(12))], fill=(255, 255, 255, 200))
    return im


def icon_logoff():
    im, d = canvas()
    d.ellipse((p(4), p(8), p(16), p(20)), fill=(240, 200, 60, 255),
              outline=(140, 100, 20, 255), width=S // 2)
    d.ellipse((p(8), p(12), p(12), p(16)), fill=(0, 0, 0, 0))
    d.line([(p(15), p(14)), (p(29), p(14))], fill=(240, 200, 60, 255), width=p(3))
    d.line([(p(24), p(14)), (p(24), p(19))], fill=(240, 200, 60, 255), width=p(2.5))
    d.line([(p(28), p(14)), (p(28), p(18))], fill=(240, 200, 60, 255), width=p(2.5))
    return im


def icon_poweroff():
    im, d = canvas()
    vgrad(im, (p(4), p(4), p(28), p(28)), (255, 130, 90), (200, 40, 30),
          ellipse_mask((p(4), p(4), p(28), p(28))))
    d.ellipse((p(4), p(4), p(28) - 1, p(28) - 1), outline=(120, 20, 10, 255), width=S // 2)
    d.arc((p(10), p(10), p(22), p(22)), start=300, end=240, fill=(255, 255, 255, 255), width=p(2.5))
    d.line([(p(16), p(8)), (p(16), p(16))], fill=(255, 255, 255, 255), width=p(2.5))
    return im


def icon_games():
    im, d = canvas()
    vgrad(im, (p(3), p(12), p(29), p(27)), (120, 120, 130), (50, 50, 60),
          rrect_mask((p(3), p(12), p(29), p(27)), p(4)))
    d.rounded_rectangle((p(3), p(12), p(29) - 1, p(27) - 1), radius=p(4),
                        outline=(20, 20, 30, 255), width=S // 2)
    d.rectangle((p(8), p(16), p(14), p(18)), fill=(230, 230, 230, 255))
    d.rectangle((p(10), p(14), p(12), p(20)), fill=(230, 230, 230, 255))
    d.ellipse((p(20), p(14), p(23), p(17)), fill=(230, 60, 60, 255))
    d.ellipse((p(24), p(17), p(27), p(20)), fill=(60, 180, 60, 255))
    d.line([(p(16), p(12)), (p(16), p(5))], fill=(120, 120, 130, 255), width=p(2))
    d.ellipse((p(13), p(2), p(19), p(8)), fill=(220, 50, 50, 255), outline=(90, 20, 20, 255), width=S // 2)
    return im


def icon_user():
    im, d = canvas()
    vgrad(im, (p(2), p(2), p(30), p(30)), (150, 200, 255), (40, 100, 200),
          rrect_mask((p(2), p(2), p(30), p(30)), p(3)))
    d.ellipse((p(11), p(6), p(21), p(16)), fill=(255, 225, 190, 255))
    d.chord((p(6), p(17), p(26), p(37)), start=180, end=360, fill=(240, 240, 250, 255))
    return im


def icon_clock():
    im, d = canvas()
    vgrad(im, (p(3), p(3), p(29), p(29)), (255, 255, 255), (200, 205, 220),
          ellipse_mask((p(3), p(3), p(29), p(29))))
    d.ellipse((p(3), p(3), p(29) - 1, p(29) - 1), outline=(50, 60, 90, 255), width=p(1.5))
    d.line([(p(16), p(16)), (p(16), p(8))], fill=(20, 20, 30, 255), width=p(1.5))
    d.line([(p(16), p(16)), (p(23), p(19))], fill=(20, 20, 30, 255), width=p(1.5))
    return im


def icon_wordpad():
    im, d = canvas()
    page = poly_mask([(p(6), p(3)), (p(22), p(3)), (p(27), p(8)), (p(27), p(29)), (p(6), p(29))])
    vgrad(im, (p(6), p(3), p(27), p(29)), (255, 255, 255), (225, 225, 230), page)
    d.polygon([(p(6), p(3)), (p(22), p(3)), (p(27), p(8)), (p(27), p(29)), (p(6), p(29))],
              outline=(90, 90, 110, 255), width=S // 2)
    d.rectangle((p(9), p(8), p(24), p(11)), fill=(40, 90, 210, 255))
    for i in range(4):
        d.line([(p(9), p(15 + i * 3)), (p(24), p(15 + i * 3))], fill=(120, 120, 130, 255), width=S // 2)
    return im


ICONS = {
    'mycomputer': icon_mycomputer,
    'mydocs': icon_folder,
    'recycle': icon_recycle,
    'network': icon_network,
    'notepad': icon_notepad,
    'calculator': icon_calculator,
    'paint': icon_paint,
    'minesweeper': icon_minesweeper,
    'solitaire': icon_solitaire,
    'terminal': icon_terminal,
    'controlpanel': icon_controlpanel,
    'help': icon_help,
    'run': icon_run,
    'search': icon_search,
    'logoff': icon_logoff,
    'poweroff': icon_poweroff,
    'games': icon_games,
    'user': icon_user,
    'clock': icon_clock,
    'wordpad': icon_wordpad,
    'browser': icon_browser,
}


def main():
    img2c = os.path.join(ROOT, 'tools', 'img2c.py')
    first = True
    sheet = Image.new('RGBA', (len(ICONS) * 36, 56), (58, 110, 165, 255))
    for i, (name, fn) in enumerate(ICONS.items()):
        big = fn()
        for size in (32, 16):
            small = big.resize((size, size), Image.LANCZOS)
            path = os.path.join(TMP, f'{name}_{size}.png')
            small.save(path)
            args = [sys.executable, img2c, '--name', f'icon_{name}_{size}',
                    '--colors', '48' if size == 32 else '32', '--alpha']
            if not first:
                args.append('--append')
            first = False
            subprocess.check_call(args + [path, OUT_C])
            if size == 32:
                sheet.alpha_composite(small, (i * 36 + 2, 2))
            else:
                sheet.alpha_composite(small, (i * 36 + 10, 38))
    sheet.save(os.path.join(TMP, 'sheet.png'))
    print('wrote', OUT_C)


if __name__ == '__main__':
    main()
