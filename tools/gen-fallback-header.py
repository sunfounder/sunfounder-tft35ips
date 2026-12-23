# -*- coding: utf-8 -*-
"""Generate tools/sf-tft-fallback.h: the no-HDMI screen shown on the panel."""
from PIL import Image, ImageDraw, ImageFont
import os

W, H = 480, 320
BG = (9, 16, 28)
YEL = (255, 204, 64)
WHITE = (235, 240, 248)
DIM = (130, 150, 180)

img = Image.new("RGB", (W, H), BG)
d = ImageDraw.Draw(img)

def font(name, size):
    for p in (r"C:\Windows\Fonts\%s.ttf" % name, "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"):
        try:
            return ImageFont.truetype(p, size)
        except Exception:
            pass
    return ImageFont.load_default()

# top / bottom accent lines
d.rectangle([0, 0, W, 6], fill=(0, 140, 255))
d.rectangle([0, H - 6, W, H], fill=(0, 140, 255))

t1 = "HDMI NOT DETECTED"
t2 = "Connect an HDMI display,"
t3 = "the small screen will follow again."
t4 = "3.5 inch display is on"

f1 = font("consolab", 44)
f2 = font("consola", 24)
f3 = font("consola", 24)
f4 = font("consolab", 16)

def centered(text, f, y, fill):
    bb = d.textbbox((0, 0), text, font=f)
    w = bb[2] - bb[0]
    d.text(((W - w) // 2 - bb[0], y - bb[1]), text, font=f, fill=fill)

centered(t1, f1, 70, YEL)
centered(t2, f2, 150, WHITE)
centered(t3, f2, 185, WHITE)
centered(t4, f4, 260, DIM)

# threshold to hard colours and quantise to the RGB565 values actually stored
def q(c):
    return ((c[0] >> 3) << 3, (c[1] >> 2) << 2, (c[2] >> 3) << 3)

bgq, yelq, whq, dimq = [q(c) for c in (BG, YEL, WHITE, DIM)]
px = img.load()
def nearest(c):
    best, bd = None, 1 << 30
    for pal in (bgq, yelq, whq, dimq):
        dd = sum((a - b) ** 2 for a, b in zip(c, pal))
        if dd < bd:
            bd, best = dd, pal
    return best

def rgb565(c):
    return ((c[0] >> 3) << 11) | ((c[1] >> 2) << 5) | (c[2] >> 3)

colors = []
for y in range(H):
    for x in range(W):
        c = px[x, y]
        m = nearest(c)
        colors.append(rgb565(m))

# RLE: (run_length << 16) | rgb565
rle = []
run_c, run_n = colors[0], 1
for c in colors[1:]:
    if c == run_c and run_n < 65535:
        run_n += 1
    else:
        rle.append((run_n << 16) | run_c)
        run_c, run_n = c, 1
rle.append((run_n << 16) | run_c)

out = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'sf-tft-fallback.h')
with open(out, "w", encoding="utf-8", newline="\n") as f:
    f.write("/* Generated: no-HDMI fallback screen for sf-tft-mirror (480x320 RGB565, RLE). */\n")
    f.write("#ifndef SF_TFT_FALLBACK_H\n#define SF_TFT_FALLBACK_H\n#include <stdint.h>\n")
    f.write("#define SF_TFT_FALLBACK_W 480\n#define SF_TFT_FALLBACK_H_ 320\n")
    f.write("static const uint32_t sf_tft_fallback_rle[] = {\n")
    for i in range(0, len(rle), 8):
        f.write("    " + ", ".join("0x%08xu" % v for v in rle[i:i + 8]) + ",\n")
    f.write("};\n#endif\n")

print("runs", len(rle), "bytes header", os.path.getsize(out), "total pixels", sum(r >> 16 for r in rle))
