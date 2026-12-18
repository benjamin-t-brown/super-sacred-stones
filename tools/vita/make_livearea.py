"""Generate the PS Vita bubble icon, boot image and LiveArea art.

Builds every image from the project's own artwork (docs/images/logo.png with
its ribbon relettered, and the desktop exe icon packaging/windows/fe8.ico),
never from ROM graphics, and writes them under packaging/vita/sce_sys/. The Vita installer
rejects truecolor PNGs in sce_sys, so every file is saved as 8-bit indexed.

Usage: python tools/vita/make_livearea.py
"""
import math
import random
from pathlib import Path

from PIL import Image, ImageDraw, ImageFilter, ImageFont

ROOT = Path(__file__).resolve().parents[2]
LOGO = ROOT / "docs/images/logo.png"
OUT = ROOT / "packaging/vita/sce_sys"

# Navy of the desktop icon: centre glow to edge.
INNER = (26, 46, 92)
OUTER = (8, 13, 30)
GEM = (70, 150, 255)

# Ribbon lettering on docs/images/logo.png (x0, x1, y0, y1) and its rewrite.
RIBBON_BOX = (186, 750, 327, 371)
RIBBON_TEXT = "SUPER SACRED STONES"
RIBBON_INK = (59, 33, 20)
RIBBON_FONT = "C:/Windows/Fonts/segoeuib.ttf"
# Desktop exe icon (Eirika); its largest entry becomes the bubble icon.
WIN_ICON = ROOT / "packaging/windows/fe8.ico"


def backdrop(w, h, glow_y=0.45, seed=8):
    """Radial navy gradient with a soft gem-blue glow and a few sparkles."""
    img = Image.new("RGB", (w, h))
    px = img.load()
    cx, cy = w / 2, h * glow_y
    rmax = math.hypot(max(cx, w - cx), max(cy, h - cy))
    for y in range(h):
        for x in range(w):
            t = min(1.0, math.hypot(x - cx, (y - cy) * 1.25) / rmax)
            t = t ** 0.8
            px[x, y] = tuple(round(INNER[i] + (OUTER[i] - INNER[i]) * t) for i in range(3))
    glow = Image.new("L", (w, h), 0)
    r = min(w, h) * 0.32
    ImageDraw.Draw(glow).ellipse((cx - r, cy - r, cx + r, cy + r), fill=70)
    glow = glow.filter(ImageFilter.GaussianBlur(r * 0.45))
    img = Image.composite(Image.new("RGB", (w, h), GEM), img, glow)
    draw = ImageDraw.Draw(img)
    rng = random.Random(seed)
    for _ in range(w * h // 9000):
        x, y = rng.randrange(w), rng.randrange(h)
        s = rng.choice((1, 1, 1, 2))
        c = rng.choice(((255, 214, 120), (190, 215, 255), (255, 240, 200)))
        draw.rectangle((x, y, x + s - 1, y + s - 1), fill=c)
        if s == 2 and rng.random() < 0.5:  # four-point twinkle
            draw.line((x - 3, y, x + 4, y), fill=c)
            draw.line((x, y - 3, x, y + 4), fill=c)
    return img


def ribbon_logo():
    """The logo with its ribbon text replaced by RIBBON_TEXT."""
    logo = Image.open(LOGO).convert("RGBA")
    px = logo.load()
    x0, x1, y0, y1 = RIBBON_BOX
    # Repaint the old lettering from the parchment just above and below it,
    # keeping the ribbon's vertical shading.
    for x in range(x0, x1):
        top, bottom = px[x, y0 - 1], px[x, y1]
        for y in range(y0, y1):
            t = (y - y0 + 1) / (y1 - y0 + 1)
            px[x, y] = tuple(round(top[i] + (bottom[i] - top[i]) * t) for i in range(3)) + (255,)
    draw = ImageDraw.Draw(logo)
    cap = y1 - y0 - 10
    font = ImageFont.truetype(RIBBON_FONT, cap * 4 // 3)
    left, top_, right, bottom_ = draw.textbbox((0, 0), RIBBON_TEXT, font=font)
    cx, cy = (x0 + x1) / 2, (y0 + y1) / 2
    draw.text((cx - (left + right) / 2, cy - (top_ + bottom_) / 2), RIBBON_TEXT, font=font, fill=RIBBON_INK)
    return logo


def place_logo(img, width_frac, centre_y_frac, shadow=True):
    logo = ribbon_logo()
    w = round(img.width * width_frac)
    h = round(logo.height * w / logo.width)
    if h > img.height * 0.9:
        h = round(img.height * 0.9)
        w = round(logo.width * h / logo.height)
    logo = logo.resize((w, h), Image.LANCZOS)
    x = (img.width - w) // 2
    y = round(img.height * centre_y_frac - h / 2)
    out = img.convert("RGBA")
    if shadow:
        sh = Image.new("RGBA", logo.size, (0, 0, 0, 0))
        sh.putalpha(logo.getchannel("A").point(lambda a: a * 0.6))
        sh = sh.filter(ImageFilter.GaussianBlur(max(2, w // 120)))
        out.alpha_composite(sh, (x + max(1, w // 160), y + max(2, w // 100)))
    out.alpha_composite(logo, (x, y))
    return out.convert("RGB")


def indexed(img):
    return img.convert("RGB").quantize(colors=256, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)


def icon0():
    # Same Eirika portrait as the desktop exe icon.
    ico = Image.open(WIN_ICON)
    ico.size = max(ico.info["sizes"])
    icon = ico.convert("RGBA").resize((128, 128), Image.LANCZOS)
    base = Image.new("RGBA", icon.size, OUTER + (255,))
    base.alpha_composite(icon)
    return base.convert("RGB")


def livearea_bg():
    """LiveArea background: brighter backdrop with the logo's dragons and gem
    large and faded behind the start gate."""
    img = backdrop(840, 500, 0.42, seed=3).convert("RGBA")
    tint = Image.new("RGBA", img.size, (40, 90, 170, 60))
    img.alpha_composite(tint)
    logo = ribbon_logo()
    w = 1000
    logo = logo.resize((w, round(logo.height * w / logo.width)), Image.LANCZOS)
    logo.putalpha(logo.getchannel("A").point(lambda a: a * 0.24))
    img.alpha_composite(logo, ((img.width - w) // 2, (img.height - logo.height) // 2 - 10))
    # Darken the edges so the system's frame and text stay readable.
    vignette = Image.new("L", img.size, 0)
    ImageDraw.Draw(vignette).rectangle((0, 0, img.width, img.height), fill=110)
    ImageDraw.Draw(vignette).ellipse((-60, -40, img.width + 60, img.height + 40), fill=0)
    vignette = vignette.filter(ImageFilter.GaussianBlur(60))
    img = Image.composite(Image.new("RGBA", img.size, OUTER + (255,)), img, vignette)
    return img.convert("RGB")


def main():
    (OUT / "livearea/contents").mkdir(parents=True, exist_ok=True)
    files = {
        "icon0.png": icon0(),
        # Shown full screen while the app boots.
        "pic0.png": place_logo(backdrop(960, 544, 0.48), 0.78, 0.48),
        # LiveArea background; the start gate sits over the middle, so keep
        # this decorative and the logo on the gate itself.
        "livearea/contents/bg.png": livearea_bg(),
        "livearea/contents/startup.png": place_logo(backdrop(280, 158, 0.5, seed=5), 0.92, 0.5),
    }
    for name, img in files.items():
        indexed(img).save(OUT / name, optimize=True)
        print(OUT / name, img.size)
    (OUT / "livearea/contents/template.xml").write_text(
        '<?xml version="1.0" encoding="utf-8"?>\n'
        '<livearea style="a1" format-ver="01.00" content-rev="1">\n'
        "  <livearea-background>\n"
        "    <image>bg.png</image>\n"
        "  </livearea-background>\n"
        "  <gate>\n"
        "    <startup-image>startup.png</startup-image>\n"
        "  </gate>\n"
        "</livearea>\n",
        encoding="utf-8", newline="\n")


if __name__ == "__main__":
    main()
