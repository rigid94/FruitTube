# Draws FruitTube's home icon: an original drawing of an orange with a leaf and a play triangle on it.
# python3 make_icon.py icon.png
import math, sys
from PIL import Image, ImageChops, ImageDraw, ImageFilter
S = 1024
def lerp(a, b, t): return tuple(int(a[i] + (b[i] - a[i]) * t) for i in range(3))

# background: deep plum, darker toward the bottom
bg = Image.new('RGB', (S, S)); px = bg.load()
top, bot = (52, 30, 70), (14, 9, 24)
for y in range(S):
    c = lerp(top, bot, y / (S - 1))
    for x in range(S): px[x, y] = c
img = bg.convert('RGBA')

CX, CY, R = 512, 572, 330
# a warm glow behind the fruit
g = Image.new('RGBA', (S, S), (0, 0, 0, 0)); d = ImageDraw.Draw(g)
d.ellipse((CX - R - 40, CY - R - 40, CX + R + 40, CY + R + 40), fill=(255, 140, 40, 90))
img.alpha_composite(g.filter(ImageFilter.GaussianBlur(70)))

# the fruit: lit from the top left
fruit = Image.new('RGB', (S, S)); fp = fruit.load()
light, mid, dark = (255, 196, 84), (255, 138, 44), (214, 72, 38)
for y in range(S):
    for x in range(S):
        t = math.hypot(x - (CX - 130), y - (CY - 150)) / (R * 1.75)
        t = 0 if t < 0 else 1 if t > 1 else t
        fp[x, y] = lerp(light, mid, t * 2) if t < 0.5 else lerp(mid, dark, t * 2 - 1)
mask = Image.new('L', (S, S), 0); ImageDraw.Draw(mask).ellipse((CX - R, CY - R, CX + R, CY + R), fill=255)
img.paste(fruit, (0, 0), mask)
# a soft shine near the top left
sh = Image.new('RGBA', (S, S), (0, 0, 0, 0)); d = ImageDraw.Draw(sh)
d.ellipse((CX - 235, CY - 265, CX - 65, CY - 150), fill=(255, 255, 255, 80))
sh = sh.filter(ImageFilter.GaussianBlur(26)); sh.putalpha(ImageChops.multiply(sh.getchannel('A'), mask))
img.alpha_composite(sh)

# the stem and the leaf
d = ImageDraw.Draw(img)
d.line([(CX - 4, CY - R + 26), (CX + 14, CY - R - 62)], fill=(104, 70, 44, 255), width=30)
leaf = Image.new('RGBA', (460, 220), (0, 0, 0, 0)); ld = ImageDraw.Draw(leaf)
ld.ellipse((20, 30, 440, 190), fill=(92, 196, 92, 255))
ld.pieslice((20, 30, 440, 190), 0, 180, fill=(62, 160, 74, 255))          # the lower half, in shade
ld.line([(40, 110), (420, 110)], fill=(40, 120, 58, 255), width=10)        # the vein
leaf = leaf.rotate(26, resample=Image.BICUBIC, expand=True)
img.alpha_composite(leaf, (CX + 2, CY - R - 190))

# the play triangle: white with rounded corners, a soft shadow under it
tri = [(CX - 92, CY - 158), (CX - 92, CY + 158), (CX + 176, CY)]
def triangle(color):
    t = Image.new('RGBA', (S, S), (0, 0, 0, 0)); td = ImageDraw.Draw(t)
    td.polygon(tri, fill=color); td.line(tri + [tri[0], tri[1]], fill=color, width=56, joint='curve')
    return t
shadow = triangle((120, 30, 10, 150)).filter(ImageFilter.GaussianBlur(20))
img.alpha_composite(shadow, (8, 18))
img.alpha_composite(triangle((255, 255, 255, 255)))

out = img.resize((256, 256), Image.LANCZOS).convert('RGB')
out.save(sys.argv[1])
print('wrote', sys.argv[1], out.size, out.mode)
