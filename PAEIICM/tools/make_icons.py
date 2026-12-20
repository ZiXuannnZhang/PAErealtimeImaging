"""Generate the icon resources of PAimage FPGA Control.

Outputs (next to this script's parent, i.e. resources/):
  app.ico                window / Explorer icon, 16..256 px
  icons/app-256.png      large icon for the About box
  icons/check(@2x).png   checkbox check mark used by the style sheet
  icons/arrow_*(@2x).png combo box and spin box arrows used by the style sheet

The palette is the one shared with PAimageReceiverDiagnostics: background
#1E1E1E, frame #3C3C3C, teal #009999, blue #0078D4. Run with Python 3 + Pillow:
  python tools/make_icons.py
"""
from __future__ import annotations

import os
from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
RESOURCES = os.path.join(os.path.dirname(HERE), "resources")
ICONS = os.path.join(RESOURCES, "icons")

BACKGROUND = (0x1E, 0x1E, 0x1E, 255)
FRAME = (0x3C, 0x3C, 0x3C, 255)
TEAL = (0x2F, 0xC4, 0xB2, 255)
BLUE = (0x58, 0xA6, 0xFF, 255)
WHITE = (0xFF, 0xFF, 0xFF, 255)
GREY = (0xCC, 0xCC, 0xCC, 255)
DARK_GREY = (0x88, 0x88, 0x88, 255)
SCALE = 8  # supersampling factor


def save_scaled(image: Image.Image, size: int, path: str) -> None:
    image.resize((size, size), Image.LANCZOS).save(path)


def app_icon(size: int) -> Image.Image:
    """Rounded dark tile with a teal pulse train and one blue trigger pulse."""
    side = size * SCALE
    image = Image.new("RGBA", (side, side), (0, 0, 0, 0))
    draw = ImageDraw.Draw(image)
    pad = side * 0.03
    radius = side * 0.22
    draw.rounded_rectangle((pad, pad, side - pad, side - pad), radius=radius,
                           fill=BACKGROUND, outline=FRAME, width=max(1, side // 64))
    unit = side / 48.0
    stroke = max(1, round(unit * 3.2))

    def pulse(points, colour):
        draw.line([(x * unit, y * unit) for x, y in points], fill=colour, width=stroke,
                  joint="curve")
        r = stroke / 2
        for x, y in (points[0], points[-1]):
            draw.ellipse((x * unit - r, y * unit - r, x * unit + r, y * unit + r), fill=colour)

    # Three high pulses: the STEP / trigger train the FPGA emits.
    pulse([(8, 33), (8, 17), (15, 17), (15, 33), (22, 33), (22, 17), (29, 17), (29, 33),
           (40, 33)], TEAL)
    # One blue DAQ trigger rising later than the train it synchronises.
    pulse([(8, 40), (33, 40), (33, 26), (40, 26)], BLUE)
    return image


def check_mark(size: int) -> Image.Image:
    side = size * SCALE
    image = Image.new("RGBA", (side, side), (0, 0, 0, 0))
    draw = ImageDraw.Draw(image)
    k = side / 12.0
    width = round(2.6 * k)
    points = [(2 * k, 6.4 * k), (5 * k, 9.2 * k), (10 * k, 2.6 * k)]
    draw.line(points, fill=WHITE, width=width, joint="curve")
    r = width / 2
    for x, y in (points[0], points[-1]):
        draw.ellipse((x - r, y - r, x + r, y + r), fill=WHITE)
    return image


def triangle(width: int, height: int, points, colour) -> Image.Image:
    image = Image.new("RGBA", (width * SCALE, height * SCALE), (0, 0, 0, 0))
    kx, ky = width * SCALE / 10.0, height * SCALE / 10.0
    ImageDraw.Draw(image).polygon([(x * kx, y * ky) for x, y in points], fill=colour)
    return image


def main() -> None:
    os.makedirs(ICONS, exist_ok=True)
    big = app_icon(256)
    save_scaled(big, 256, os.path.join(ICONS, "app-256.png"))
    big.save(os.path.join(RESOURCES, "app.ico"),
             sizes=[(256, 256), (128, 128), (64, 64), (48, 48), (32, 32), (16, 16)])

    save_scaled(check_mark(12), 12, os.path.join(ICONS, "check.png"))
    save_scaled(check_mark(24), 24, os.path.join(ICONS, "check@2x.png"))
    combo = [(0.5, 0.6), (9.5, 0.6), (5, 5.6)]
    up = [(5, 1.4), (9, 8.2), (1, 8.2)]
    down = [(1, 1.8), (9, 1.8), (5, 8.6)]
    shapes = {
        "arrow_combobox": (10, 6, combo, DARK_GREY),
        "arrow_combobox_hover": (10, 6, combo, GREY),
        "arrow_up": (10, 10, up, GREY),
        "arrow_up_hover": (10, 10, up, WHITE),
        "arrow_down": (10, 10, down, GREY),
        "arrow_down_hover": (10, 10, down, WHITE),
    }
    for name, (width, height, points, colour) in shapes.items():
        image = triangle(width, height, points, colour)
        image.resize((width, height), Image.LANCZOS).save(os.path.join(ICONS, name + ".png"))
        image.resize((width * 2, height * 2), Image.LANCZOS).save(
            os.path.join(ICONS, name + "@2x.png"))


if __name__ == "__main__":
    main()
