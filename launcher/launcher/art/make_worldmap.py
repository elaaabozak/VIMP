# VI-MP: makes vimp_worldmap.jpg, VI-Browser Home's neon world map (RCDATA 26).
# The whole world, equirectangular, 180W..180E and 78N..56S (vimp_worldmap.inc uses the same frame to
# place the server lights). Land from the global-land-mask package (MIT, Todd Karin; NOAA GLOBE data).
#   pip install global-land-mask numpy scipy pillow
#   python make_worldmap.py
# Part of VI-MP (GPL-3.0-or-later).
import numpy as np
from global_land_mask import globe
from PIL import Image, ImageFilter
from scipy import ndimage

W, H = 1600, 595
LAT0, LAT1 = 78.0, -56.0
SS = 2   # land sampled at twice the size, then scaled down (smooth coasts)

lons = np.linspace(-180, 180, W * SS, endpoint=False) + 180 / (W * SS)
lats = np.linspace(LAT0, LAT1, H * SS, endpoint=False) + (LAT1 - LAT0) / (2 * H * SS)
LO, LA = np.meshgrid(lons, lats)
land = globe.is_land(LA, LO)
land = ndimage.binary_opening(land, iterations=1)
lab, n = ndimage.label(land)
sizes = ndimage.sum(land, lab, range(1, n + 1))
land = land & np.isin(lab, np.where(sizes >= 12)[0] + 1)   # no lone specks

def down(a):
    return np.array(Image.fromarray((a * 255).astype(np.uint8)).resize((W, H), Image.LANCZOS)).astype(np.float32) / 255

def blur(a, r):
    return np.array(Image.fromarray(np.clip(a * 255, 0, 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(r))).astype(np.float32) / 255

land_s = down(land)
edge_s = down(land & ~ndimage.binary_erosion(land, iterations=2))
# Neon colour by longitude: cyan (the Americas), violet, pink (Europe, Africa, Asia).
t = np.linspace(0, 1, W)[None, :].repeat(H, 0)[..., None]
cyan, violet, pink = (np.array(c, np.float32) for c in ((80, 235, 255), (190, 110, 255), (255, 100, 205)))
col = cyan + (violet - cyan) * np.clip((t - 0.30) / 0.16, 0, 1)
col = col + (pink - col) * np.clip((t - 0.46) / 0.14, 0, 1)
# Dark violet background, a faint grid every 15 degrees.
top, bottom = np.array((30, 12, 48), np.float32), np.array((44, 16, 62), np.float32)
img = (top + (bottom - top) * np.linspace(0, 1, H)[:, None, None]) * np.ones((H, W, 3), np.float32)
grid = np.zeros((H, W), np.float32)
for lon in range(-180, 181, 15):
    x = int((lon + 180) / 360 * (W - 1))
    grid[:, x:x + 1] = 1
for lat in range(-45, 76, 15):
    y = int((LAT0 - lat) / (LAT0 - LAT1) * (H - 1))
    grid[y:y + 1, :] = 1
img += grid[..., None] * np.array((120, 70, 170), np.float32) * 0.22
# Land: a faint tint; coasts: a wide glow, a tight glow and a light core line.
img = img * (1 - land_s[..., None] * 0.55) + land_s[..., None] * (col * 0.16 + np.array((40, 18, 60), np.float32) * 0.55)
img += col * (blur(edge_s, 7)[..., None] * 1.8 * 0.6 + blur(edge_s, 2.4)[..., None] * 1.3 * 0.65)
img += edge_s[..., None] * (col * 0.6 + 255 * 0.35)
Image.fromarray(np.clip(img, 0, 255).astype(np.uint8)).save('vimp_worldmap.jpg', quality=88, optimize=True)
print('vimp_worldmap.jpg written')
