import math, random, sys
from PIL import Image, ImageDraw, ImageFilter, ImageChops

W, H = 1200, 1300
S = 2  # supersampling
w, h = W*S, H*S

def lerp(a, b, t): return tuple(int(a[i] + (b[i]-a[i])*t) for i in range(len(a)))

def vgrad(size, stops):
    gw, gh = size
    col = Image.new('RGB', (1, gh))
    px = col.load()
    for y in range(gh):
        t = y/(gh-1)
        for i in range(len(stops)-1):
            t0, c0 = stops[i]; t1, c1 = stops[i+1]
            if t0 <= t <= t1:
                px[0, y] = lerp(c0, c1, (t-t0)/(t1-t0) if t1 > t0 else 0); break
    return col.resize((gw, gh))

def glow(layer, radius):
    return layer.filter(ImageFilter.GaussianBlur(radius))

def add(base, layer):
    return ImageChops.add(base, layer)

def scene(seed, horizon, sun_x):
    random.seed(seed)
    img = vgrad((w, h), [(0, (24, 10, 52)), (0.35, (92, 26, 120)), (0.58, (232, 70, 150)), (0.70, (255, 150, 120)), (0.70001, (40, 14, 60)), (1, (12, 6, 24))])
    # sun with stripes
    sun = Image.new('L', (w, h), 0)
    d = ImageDraw.Draw(sun)
    R = int(w*0.26); cx, cy = int(w*sun_x), int(h*horizon) - int(R*0.25)
    d.ellipse([cx-R, cy-R, cx+R, cy+R], fill=255)
    for i in range(7):
        y = cy + int(R*0.15) + i*int(R*0.12)
        d.rectangle([cx-R, y, cx+R, y + int(R*0.025*(i+1))], fill=0)
    sunc = vgrad((w, h), [(0, (255, 230, 120)), (0.5, (255, 120, 140)), (1, (230, 60, 160))])
    img = Image.composite(sunc, img, sun)
    img = add(img, glow(Image.composite(Image.new('RGB', (w, h), (120, 40, 90)), Image.new('RGB', (w, h)), sun), 80*S))
    # skyline silhouettes (two layers)
    hy = int(h*horizon)
    for layer, (col, maxh, step) in enumerate([((70, 24, 96), 0.22, 60), ((28, 10, 44), 0.30, 90)]):
        sky = Image.new('L', (w, h), 0); dd = ImageDraw.Draw(sky)
        win = Image.new('RGB', (w, h), 0); dw = ImageDraw.Draw(win)
        x = -20
        while x < w:
            bw = random.randint(step, step*2)*S//2*2
            bh = int(h*maxh*random.uniform(0.25, 1.0))
            dd.rectangle([x, hy-bh, x+bw, hy], fill=255)
            if random.random() < 0.3:
                dd.rectangle([x+bw//3, hy-bh-random.randint(20, 80)*S, x+bw//3+6*S, hy-bh], fill=255)
            if layer == 1:
                for wy in range(hy-bh+14*S, hy-10*S, 18*S):
                    for wx in range(x+8*S, x+bw-8*S, 16*S):
                        if random.random() < 0.22:
                            dw.rectangle([wx, wy, wx+6*S, wy+8*S], fill=random.choice([(255, 170, 220), (255, 210, 140), (170, 140, 255)]))
            x += bw + random.randint(0, 10)*S
        img = Image.composite(Image.new('RGB', (w, h), col), img, sky)
        if layer == 1:
            img = add(img, win); img = add(img, glow(win, 6*S))
    # palms
    pal = Image.new('L', (w, h), 0); dp = ImageDraw.Draw(pal)
    for px0, ph, lean in [(int(w*0.06), 0.45, 0.10), (int(w*0.93), 0.52, -0.12), (int(w*0.84), 0.38, -0.05)]:
        top = (px0 + int(w*lean), hy - int(h*ph))
        pts = []
        for i in range(21):
            t = i/20
            x = px0 + (top[0]-px0)*t + math.sin(t*3)*12*S
            y = hy + (top[1]-hy)*t
            pts.append((x, y))
        for i in range(len(pts)-1):
            dp.line([pts[i], pts[i+1]], fill=255, width=int((16-10*i/20)*S))
        for k in range(9):
            a = -math.pi/2 + (k-4)*0.42
            L = random.uniform(150, 210)*S
            prev = top
            for j in range(1, 13):
                t = j/12
                x = top[0] + math.cos(a)*L*t
                y = top[1] + math.sin(a)*L*t + (L*0.55)*t*t
                dp.line([prev, (x, y)], fill=255, width=int((10-7*t)*S))
                for side in (-1, 1):
                    dp.line([(x, y), (x + side*math.sin(a)*22*S*(1-t), y + 18*S*(1-t))], fill=255, width=3*S)
                prev = (x, y)
    img = Image.composite(Image.new('RGB', (w, h), (14, 4, 22)), img, pal)
    # water reflection: mirrored + darkened stripes
    ref = img.crop((0, hy-int(h*0.3), w, hy)).transpose(Image.FLIP_TOP_BOTTOM)
    ref = ref.resize((w, h-hy))
    ref = Image.blend(ref, Image.new('RGB', ref.size, (20, 8, 34)), 0.55)
    dr = ImageDraw.Draw(ref)
    for y in range(0, ref.size[1], 10*S):
        dr.line([(0, y), (w, y)], fill=(16, 6, 28), width=3*S)
    img.paste(ref, (0, hy))
    return img, hy

def neon(img, draw_fn, color, width_glow=18):
    m = Image.new('L', img.size, 0)
    draw_fn(ImageDraw.Draw(m))
    colour = Image.new('RGB', img.size, color)
    g = Image.composite(colour, Image.new('RGB', img.size), m)
    img = add(img, glow(g, width_glow*S))
    img = add(img, glow(g, 4*S))
    core = Image.composite(Image.new('RGB', img.size, (255, 240, 250)), Image.new('RGB', img.size), m.filter(ImageFilter.MinFilter(3)))
    return Image.composite(colour, img, m), m

def person(d, cx, cy, r, fill):
    d.ellipse([cx-r*0.45, cy-r*1.05, cx+r*0.45, cy-r*0.15], fill=fill)
    d.pieslice([cx-r*0.85, cy-r*0.05, cx+r*0.85, cy+r*1.6], 180, 360, fill=fill)

def play_online():
    img, hy = scene(7, 0.66, 0.5)
    # globe
    cx, cy, R = w//2, int(h*0.36), int(w*0.27)
    def globe(d):
        d.ellipse([cx-R, cy-R, cx+R, cy+R], outline=255, width=5*S)
        for k in range(1, 6):
            rx = int(R*math.cos(k*math.pi/12))
            d.ellipse([cx-rx, cy-R, cx+rx, cy+R], outline=255, width=3*S)
        for k in range(-3, 4):
            y = cy + int(R*math.sin(k*math.pi/8))
            rx = int(R*math.cos(k*math.pi/8))
            d.line([(cx-rx, y), (cx+rx, y)], fill=255, width=3*S)
    # darken globe disc
    disc = Image.new('L', (w, h), 0); ImageDraw.Draw(disc).ellipse([cx-R, cy-R, cx+R, cy+R], fill=150)
    img = Image.composite(Image.new('RGB', (w, h), (30, 10, 60)), img, disc)
    img, _ = neon(img, globe, (200, 120, 255), 14)
    # player nodes + arcs
    random.seed(3)
    nodes = []
    for a, rr in [(-2.4, 0.75), (-1.2, 0.55), (-0.2, 0.8), (0.9, 0.5), (2.2, 0.7), (2.9, 0.35), (1.6, 0.85)]:
        nodes.append((cx + int(R*rr*math.cos(a)), cy + int(R*rr*math.sin(a)*0.9)))
    def arcs(d):
        for i in range(len(nodes)):
            for j in (i+1, i+3):
                if j < len(nodes):
                    (x0, y0), (x1, y1) = nodes[i], nodes[j]
                    mx, my = (x0+x1)/2, min(y0, y1) - 90*S
                    prev = (x0, y0)
                    for t in [k/30 for k in range(1, 31)]:
                        x = (1-t)**2*x0 + 2*(1-t)*t*mx + t*t*x1
                        y = (1-t)**2*y0 + 2*(1-t)*t*my + t*t*y1
                        d.line([prev, (x, y)], fill=255, width=4*S); prev = (x, y)
    img, _ = neon(img, arcs, (255, 80, 180), 10)
    d = ImageDraw.Draw(img)
    for (x, y) in nodes:
        r = 34*S
        pin = Image.new('L', (w, h), 0); dp = ImageDraw.Draw(pin)
        dp.rectangle([x-r, y-r, x+r, y+r], fill=255)
        img = add(img, glow(Image.composite(Image.new('RGB', (w, h), (255, 60, 170)), Image.new('RGB', (w, h)), pin), 16*S))
        d = ImageDraw.Draw(img)
        d.rectangle([x-r, y-r, x+r, y+r], fill=(236, 40, 140))
        d.rectangle([x-r, y-r, x+r, y+r], outline=(255, 220, 240), width=3*S)
        person(d, x, y+4*S, r*0.62, (255, 255, 255))
    return img

def host():
    img, hy = scene(11, 0.70, 0.30)
    # server tower
    x0, x1 = int(w*0.48), int(w*0.86)
    top, bot = int(h*0.30), int(h*0.88)
    dep = int(w*0.07)
    d = ImageDraw.Draw(img)
    shadow = Image.new('L', (w, h), 0); ImageDraw.Draw(shadow).rectangle([x0-40*S, bot-30*S, x1+dep+60*S, bot+50*S], fill=200)
    img = Image.composite(Image.new('RGB', (w, h), (6, 2, 12)), img, glow(shadow, 30*S))
    d = ImageDraw.Draw(img)
    # side face
    d.polygon([(x1, top), (x1+dep, top-dep//2), (x1+dep, bot-dep//2), (x1, bot)], fill=(34, 14, 58))
    d.polygon([(x0, top), (x0+dep, top-dep//2), (x1+dep, top-dep//2), (x1, top)], fill=(70, 30, 110))
    d.rectangle([x0, top, x1, bot], fill=(22, 10, 40))
    d.rectangle([x0, top, x1, bot], outline=(120, 60, 200), width=4*S)
    # units
    n = 8; uh = (bot-top-40*S)//n
    random.seed(5)
    leds = Image.new('RGB', (w, h)); dl = ImageDraw.Draw(leds)
    for i in range(n):
        y = top + 20*S + i*uh
        d.rectangle([x0+22*S, y+8*S, x1-22*S, y+uh-8*S], fill=(36, 16, 62), outline=(90, 46, 150), width=2*S)
        for k in range(10):
            vx = x0+50*S + k*22*S
            if vx < x1-170*S:
                d.rectangle([vx, y+uh//2-14*S, vx+8*S, y+uh//2+14*S], fill=(16, 6, 30))
        for k in range(4):
            c = random.choice([(80, 255, 160), (255, 80, 180), (180, 120, 255), (80, 255, 160)])
            lx = x1-140*S + k*28*S; ly = y+uh//2
            dl.rectangle([lx-7*S, ly-7*S, lx+7*S, ly+7*S], fill=c)
    img = add(img, glow(leds, 10*S)); img = add(img, leds)
    # broadcast waves from the top
    cx, cy = (x0+x1)//2, top - 40*S
    def waves(dd):
        for k in range(1, 4):
            r = k*70*S
            dd.arc([cx-r, cy-r, cx+r, cy+r], 215, 325, fill=255, width=8*S)
        dd.rectangle([cx-10*S, cy-10*S, cx+10*S, cy+10*S], fill=255)
    img, _ = neon(img, waves, (255, 90, 190), 14)
    # players connecting (left)
    nodes = [(int(w*0.16), int(h*0.30)), (int(w*0.28), int(h*0.17)), (int(w*0.12), int(h*0.52)), (int(w*0.30), int(h*0.44))]
    def lines(dd):
        for (x, y) in nodes:
            steps = 24
            for s_ in range(0, steps, 2):
                t0, t1 = s_/steps, (s_+1)/steps
                dd.line([(x+(x0-x)*t0, y+((top+bot)//2-y)*t0), (x+(x0-x)*t1, y+((top+bot)//2-y)*t1)], fill=255, width=4*S)
    img, _ = neon(img, lines, (190, 120, 255), 8)
    d = ImageDraw.Draw(img)
    for (x, y) in nodes:
        r = 34*S
        pin = Image.new('L', (w, h), 0); ImageDraw.Draw(pin).rectangle([x-r, y-r, x+r, y+r], fill=255)
        img = add(img, glow(Image.composite(Image.new('RGB', (w, h), (150, 70, 255)), Image.new('RGB', (w, h)), pin), 16*S))
        d = ImageDraw.Draw(img)
        d.rectangle([x-r, y-r, x+r, y+r], fill=(120, 50, 210)); d.rectangle([x-r, y-r, x+r, y+r], outline=(230, 210, 255), width=3*S)
        person(d, x, y+4*S, r*0.62, (255, 255, 255))
    return img

if __name__ == '__main__':
    import os
    here = os.path.dirname(os.path.abspath(__file__))
    for name, fn in [('vimp_play', play_online), ('vimp_host', host)]:
        im = fn().resize((W, H), Image.LANCZOS)
        im.save(os.path.join(here, f'{name}.jpg'), quality=90)
    print('ok')
