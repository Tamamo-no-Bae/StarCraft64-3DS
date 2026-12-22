"""Original 256x128 store banner (no game art): planet at dawn, starfield, metal lettering.
usage: python tools/make_banner.py port3ds/banner.png "Starcraft Normal.ttf"   (numpy + Pillow)
The lettering font is not included: https://www.dafont.com/starcraft.font (free for personal use)."""
import sys
import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

S = 6; W, H = 256 * S, 128 * S
rng = np.random.default_rng(64)
Y, X = np.mgrid[0:H, 0:W].astype(np.float32) / S


def noise(cell, seed):
    """fractal value noise 0..1"""
    r = np.random.default_rng(seed); out = np.zeros((H, W), np.float32); amp = tot = 0; a = 1.0
    for k in range(5):
        c = max(2, cell / 2 ** k); g = r.random((int(128 / c) + 3, int(256 / c) + 3))
        im = Image.fromarray((g * 255).astype(np.uint8)).resize((W, H), Image.BICUBIC)
        out += np.asarray(im, np.float32) / 255 * a; tot += a; a *= .5
    return out / tot


def mix(a, b, t): return a + (np.array(b, np.float32) - a) * t[..., None]


# space + nebula
img = np.zeros((H, W, 3), np.float32) + (5, 7, 18)
n = np.clip((noise(70, 1) - .42) * 3, 0, 1); n2 = np.clip((noise(46, 2) - .5) * 3.2, 0, 1)
img = mix(img, (38, 44, 110), n * .75); img = mix(img, (120, 34, 40), n2 * .5 * np.clip(1.2 - X / 230, 0, 1))
im = Image.fromarray(img.clip(0, 255).astype(np.uint8)); d = ImageDraw.Draw(im)
for _ in range(170):
    x, y = rng.random() * W, rng.random() * H; r = rng.choice([.28, .35, .5, .75], p=[.45, .3, .18, .07]) * S; v = int(rng.integers(120, 256))
    d.ellipse((x - r, y - r, x + r, y + r), fill=(v, v, min(255, v + 30)))
img = np.asarray(im, np.float32)

# planet: huge disc rising from the bottom, lit from the upper right
cx, cy, R = 150, 262, 176
u, v = (X - cx) / R, (Y - cy) / R; q = np.sqrt(u * u + v * v)
z = np.sqrt(np.clip(1 - q * q, 0, 1)); light = np.clip(u * .62 - v * .62 + z * .28 - .20, 0, 1)
land = np.clip((noise(38, 5) - .47) * 9, 0, 1); tex = noise(14, 6)
surf = mix(np.zeros_like(img) + (22, 70, 120), (150, 92, 52), land) * (.65 + .7 * tex[..., None])
surf = surf * (light[..., None] * 1.7 + .03) + np.array((70, 150, 230)) * (np.clip(1 - z * 2.3, 0, 1) * np.clip(light * 2.2, 0, 1))[..., None]
edge = np.clip((1 - q) * R * S, 0, 1)[..., None]
halo = np.exp(-np.clip(q - 1, 0, 9) * R / 5.5) * np.clip(u * .8 - v * .5 - .1, 0, 1)
img = (img + np.array((70, 150, 255)) * halo[..., None]) * (1 - edge) + surf * edge
# sun on the limb
sx, sy = cx + R * .52, cy - R * .855; dd = np.hypot(X - sx, Y - sy)
glow = np.exp(-dd / 5) * 1.3 + np.exp(-dd / 26) * .5 + np.exp(-np.abs(Y - sy) / .7) * np.exp(-np.abs(X - sx) / 34) * .75
img = img + np.array((255, 214, 160)) * glow[..., None]
im = Image.fromarray(img.clip(0, 255).astype(np.uint8)).convert('RGBA')


def metal(text, font, size, x0, width, y, cols, kern={}):
    """bevelled lettering, scaled to `width` picture pixels, top at y"""
    global im
    f = ImageFont.truetype(font, size * S); cur = 0; pos = []
    for i, ch in enumerate(text): pos.append(cur); cur += f.getlength(ch) + kern.get(text[i:i + 2], 0) * size * S
    m = Image.new('L', (int(cur) + 40, size * S * 2), 0); md = ImageDraw.Draw(m)
    for ch, p in zip(text, pos): md.text((p + 20, 10), ch, font=f, fill=255)
    m = m.crop(m.getbbox()); h = int(m.height * width * S / m.width); m = m.resize((width * S, h), Image.LANCZOS)
    full = Image.new('L', (W, H), 0); full.paste(m, (x0 * S, y * S))
    sh = full.filter(ImageFilter.MaxFilter(2 * S + 1)).filter(ImageFilter.GaussianBlur(S * 1.1)).point(lambda a: min(255, int(a * 1.5)))
    im.paste((3, 5, 14, 255), (0, 0), sh)
    a = np.asarray(full, np.float32) / 255; t = np.clip((Y - y) / (h / S), 0, 1)
    ks = [0, .46, .5, 1]; g = np.stack([np.interp(t, ks, [c[i] for c in cols]) for i in range(3)], -1)
    b = np.asarray(full.filter(ImageFilter.GaussianBlur(S * .55)), np.float32) / 255; o = max(1, int(S * .7))
    bev = np.roll(b, (o, o), (0, 1)) - np.roll(b, (-o, -o), (0, 1))
    g = g - bev[..., None] * 95
    im.paste(Image.fromarray(g.clip(0, 255).astype(np.uint8)), (0, 0), full)
    return y + h / S


F = sys.argv[2]
y = metal('starcraft', F, 60, 10, 236, 20, [(240, 247, 255), (150, 176, 214), (80, 102, 146), (182, 204, 236)],
          {'ta': -.19, 'st': -.02, 'rc': .02, 'cr': .02, 'ra': .02})
metal('64', F, 60, 97, 64, int(y) + 2, [(255, 240, 190), (246, 172, 62), (190, 96, 26), (252, 190, 90)], {'64': -.03})
out = im.convert('RGB').resize((256, 128), Image.LANCZOS)
out.save(sys.argv[1], optimize=True)
