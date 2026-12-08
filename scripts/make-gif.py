#!/usr/bin/env python3
"""Render a terminal-style animated GIF from a seL4test suite log.

Usage: make-gif.py <suite.log> <out.gif>
Requires Pillow and a monospace TTF (DejaVu Sans Mono by default).
"""
import re
import sys
from PIL import Image, ImageDraw, ImageFont

LOG = sys.argv[1] if len(sys.argv) > 1 else "evidence/sel4-suite.log"
OUT = sys.argv[2] if len(sys.argv) > 2 else "sel4-suite.gif"
FONT = "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"

ansi = re.compile(r"\x1b\[[0-9;?]*[a-zA-Z]")
lines = []
with open(LOG, errors="replace") as f:
    for raw in f:
        s = ansi.sub("", raw.replace("\r", "")).rstrip("\n")
        if s.strip():
            lines.append(s)

keep = []
for s in lines:
    if "Linux version" in s and not keep:
        keep.append(s[:120])
    m = re.match(r"Running test ([A-Z0-9_]+) \((.+)\)", s)
    if m:
        keep.append(f"[{m.group(1)}] {m.group(2)[:80]}")
    if re.match(r"Test [A-Z0-9_]+ passed", s):
        keep.append("  -> PASSED " + s.split()[1])
    if "Test suite passed" in s or "All is well" in s:
        keep.append(s)
if not any("All is well" in s for s in keep):
    keep.append("(run truncated)")

W, H, LH = 980, 620, 22
F = ImageFont.truetype(FONT, 15)
FB = ImageFont.truetype(FONT, 16)
BG, FG, GRN, YEL, CYA = (12, 14, 18), (210, 214, 220), (80, 220, 120), (230, 200, 80), (110, 200, 230)


def render(window, title):
    im = Image.new("RGB", (W, H), BG)
    d = ImageDraw.Draw(im)
    d.rectangle([0, 0, W, 26], fill=(30, 34, 40))
    d.text((10, 5), f"QEMU - seL4 x86_64 - {title}", font=FB, fill=CYA)
    y = 36
    for s in window:
        color = FG
        if "PASSED" in s:
            color = GRN
        elif s.startswith("["):
            color = YEL
        elif "Linux version" in s or "All is well" in s or "Test suite" in s:
            color = CYA
        d.text((10, y), s[:118], font=F, fill=color)
        y += LH
    return im


per_screen = (H - 40) // LH - 1
frames = [render(keep[i:i + per_screen], "suite")
          for i in range(0, max(1, len(keep) - per_screen) + 1, 3)]
frames.append(render(keep[-per_screen:], "final"))
frames = frames[-60:]
frames[0].save(OUT, save_all=True, append_images=frames[1:], duration=350, loop=0, optimize=True)
print("frames:", len(frames), "lines:", len(keep), "->", OUT)
