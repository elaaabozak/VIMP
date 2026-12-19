# VI-MP's menus background (RCDATA 23): a violet-to-pink evening sky with palm tree silhouettes on
# the right, in the spirit of the game's own settings screens; drawn here, nothing copied.
# Writes vimp_bg.jpg beside this script. Usage: python make_mp_bg.py
import math
import os
import random

from PIL import Image, ImageDraw, ImageFilter

W, H = 1920, 1080
S = 2
HERE = os.path.dirname(os.path.abspath(__file__))


def lerp(a, b, t):
    return tuple(int(a[i] + (b[i] - a[i]) * t) for i in range(3))


def sky():
    img = Image.new("RGB", (W * S, H * S))
    px = img.load()
    a, b, c = (88, 52, 104), (122, 66, 126), (172, 92, 156)
    for y in range(H * S):
        for x in range(0, W * S):
            t = (x / (W * S)) * 0.7 + (1 - y / (H * S)) * 0.3
            col = lerp(a, b, t * 1.4) if t < 0.7 else lerp(b, c, (t - 0.7) / 0.3)
            px[x, y] = col
    return img


def bezier(p0, p1, p2, n=30):
    return [((1 - t) ** 2 * p0[0] + 2 * (1 - t) * t * p1[0] + t * t * p2[0],
             (1 - t) ** 2 * p0[1] + 2 * (1 - t) * t * p1[1] + t * t * p2[1]) for t in (i / n for i in range(n + 1))]


def palm(d, base, height, colour, rnd):
    bx, by = base
    lean = rnd.uniform(-0.12, 0.12)
    crown = (bx + height * lean, by - height)
    mid = (bx + height * lean * 0.3 + rnd.uniform(-20, 20), by - height * 0.5)
    trunk = bezier((bx, by), mid, crown)
    for i, (x, y) in enumerate(trunk):
        r = height * (0.028 - 0.012 * i / len(trunk))
        d.ellipse([x - r, y - r, x + r, y + r], fill=colour)
    # Fronds: long drooping leaves, each a filled outline with a ragged lower edge.
    for k in range(16):
        ang = -math.pi / 2 + (k / 15 - 0.5) * math.pi * 1.9 + rnd.uniform(-0.12, 0.12)
        length = height * rnd.uniform(0.38, 0.55)
        tip = (crown[0] + math.cos(ang) * length, crown[1] + math.sin(ang) * length * 0.55 + length * 0.45)
        ctrl = (crown[0] + math.cos(ang) * length * 0.6, crown[1] + math.sin(ang) * length * 0.6 - length * 0.2)
        top = bezier(crown, ctrl, tip, 40)
        poly = list(top)
        for i in range(len(top) - 1, -1, -1):
            x, y = top[i]
            t = i / (len(top) - 1)
            off = height * 0.035 * math.sin(math.pi * t) * (1.0 if i % 2 else 0.55)
            poly.append((x + off * 0.3, y + off))
        d.polygon(poly, fill=colour)


def main():
    img = sky()
    rnd = random.Random(6)
    far = Image.new("RGBA", img.size, (0, 0, 0, 0))
    dfar = ImageDraw.Draw(far)
    for bx, hgt in ((1400, 520), (1640, 600), (1880, 470), (1230, 400)):
        palm(dfar, (bx * S, (H + 40) * S), hgt * S, (110, 58, 122, 150), rnd)
    far = far.filter(ImageFilter.GaussianBlur(3 * S))
    img.paste(far, (0, 0), far)
    near = Image.new("RGBA", img.size, (0, 0, 0, 0))
    dnear = ImageDraw.Draw(near)
    for bx, hgt in ((1500, 720), (1780, 800)):
        palm(dnear, (bx * S, (H + 60) * S), hgt * S, (92, 46, 104, 190), rnd)
    near = near.filter(ImageFilter.GaussianBlur(1.2 * S))
    img.paste(near, (0, 0), near)
    img = img.resize((W, H), Image.LANCZOS)
    img.save(os.path.join(HERE, "vimp_bg.jpg"), quality=90)


if __name__ == "__main__":
    main()
