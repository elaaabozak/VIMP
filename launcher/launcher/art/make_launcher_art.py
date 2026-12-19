# VI Launcher's own pictures, made here (synthwave evening, palms, neon signs), so that every build,
# the public one included, has pictures of ours: the menu background, the loading screen and the four
# tiles. Writes into assets/ (the names the build looks for):
#   Launcher.jpg (menu background), loading.png (loading screen), loading.bmp (VI-SP's own copy),
#   tile_continue.jpg, tile_updates.jpg, tile_vimp.jpg, tile_settings.jpg
# Uses make_art.py's scene. Usage: python make_launcher_art.py <assets folder>
import math
import os
import sys

from PIL import Image, ImageDraw

import make_art as art

OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "assets")


def size(W, H, S=1):
    art.W, art.H, art.S = W, H, S
    art.w, art.h = W * S, H * S


def background(seed, horizon, sun_x, W, H):
    size(W, H)
    img, _ = art.scene(seed, horizon, sun_x)
    return img


def tile(seed, sun_x, sign):
    size(1200, 1300)
    img, _ = art.scene(seed, 0.68, sun_x)
    w, h = art.w, art.h
    cx, cy, R = w // 2, int(h * 0.36), int(w * 0.2)
    img, _ = art.neon(img, lambda d: sign(d, cx, cy, R), (255, 90, 190), 14)
    return img


def play(d, cx, cy, R):
    d.polygon([(cx - R * 0.55, cy - R * 0.8), (cx - R * 0.55, cy + R * 0.8), (cx + R * 0.85, cy)], outline=255, width=14)
    d.ellipse([cx - R * 1.2, cy - R * 1.2, cx + R * 1.2, cy + R * 1.2], outline=255, width=10)


def download(d, cx, cy, R):
    d.line([(cx, cy - R), (cx, cy + R * 0.45)], fill=255, width=14)
    d.line([(cx - R * 0.55, cy - R * 0.05), (cx, cy + R * 0.5), (cx + R * 0.55, cy - R * 0.05)], fill=255, width=14, joint="curve")
    d.line([(cx - R, cy + R * 0.95), (cx + R, cy + R * 0.95)], fill=255, width=14)


def globe(d, cx, cy, R):
    d.ellipse([cx - R, cy - R, cx + R, cy + R], outline=255, width=10)
    for k in range(1, 4):
        rx = int(R * math.cos(k * math.pi / 8))
        d.ellipse([cx - rx, cy - R, cx + rx, cy + R], outline=255, width=6)
    for k in (-2, 0, 2):
        y = cy + int(R * math.sin(k * math.pi / 8))
        rx = int(R * math.cos(k * math.pi / 8))
        d.line([(cx - rx, y), (cx + rx, y)], fill=255, width=6)


def gear(d, cx, cy, R):
    teeth = 8
    pts = []
    for i in range(teeth * 4):
        a = i * math.pi * 2 / (teeth * 4)
        r = R if (i % 4) in (0, 1) else R * 0.78
        pts.append((cx + r * math.cos(a), cy + r * math.sin(a)))
    pts.append(pts[0])
    d.line(pts, fill=255, width=12, joint="curve")
    d.ellipse([cx - R * 0.35, cy - R * 0.35, cx + R * 0.35, cy + R * 0.35], outline=255, width=12)


def main():
    os.makedirs(OUT, exist_ok=True)
    background(21, 0.62, 0.62, 1920, 1080).save(os.path.join(OUT, "Launcher.jpg"), quality=90)
    loading = background(33, 0.66, 0.38, 1920, 1080)
    loading.save(os.path.join(OUT, "loading.png"))
    loading.save(os.path.join(OUT, "loading.bmp"))
    for name, seed, sun_x, sign in (("tile_continue", 5, 0.3, play), ("tile_updates", 8, 0.7, download), ("tile_vimp", 13, 0.5, globe),
                                    ("tile_settings", 17, 0.25, gear)):
        tile(seed, sun_x, sign).save(os.path.join(OUT, name + ".jpg"), quality=88)


if __name__ == "__main__":
    main()
