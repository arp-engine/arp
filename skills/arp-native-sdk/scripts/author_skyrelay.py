"""Draw the original Sky Relay pixel art. Pillow is an offline dependency only."""
from pathlib import Path
from random import Random
import argparse

from PIL import Image, ImageDraw


def harbor():
    sky = Image.new("RGBA", (320, 180))
    pen = ImageDraw.Draw(sky)
    rng = Random(42)
    stops = [(0, (24, 32, 72)), (45, (62, 79, 152)), (84, (189, 110, 157)),
             (115, (255, 162, 126)), (148, (255, 217, 143)), (180, (121, 75, 116))]
    for (y0, a), (y1, b) in zip(stops, stops[1:]):
        for y in range(y0, y1):
            shade = tuple(x + (z - x) * (y - y0) // (y1 - y0) for x, z in zip(a, b))
            pen.line((0, y, 319, y), shade)
    for _ in range(83):
        x, y = rng.randrange(320), rng.randrange(22, 78)
        pen.point((x, y), "#cbc9ed")
    for x, y in ((34, 38), (106, 65), (189, 52), (290, 33), (149, 29)):
        pen.line((x - 1, y, x + 1, y), "#fff3de")
        pen.line((x, y - 2, x, y + 2), "#fff3de")
    pen.ellipse((217, 40, 255, 78), "#fff3b2")
    pen.ellipse((219, 41, 252, 74), "#fffbd8")
    for x, y, w in ((4, 59, 76), (85, 87, 49), (177, 69, 53), (261, 58, 96),
                    (-10, 112, 106), (130, 106, 101), (239, 96, 106)):
        for i in range(11):
            px = x + rng.randrange(w)
            r = rng.randint(4, 14)
            pen.ellipse((px - r, y - r, px + r, y + r // 3), "#fca2b0" if y > 80 else "#b488c2")
        pen.rectangle((x, y, x + w, y + 4), "#ef96ae")
        pen.line((x - 6, y + 5, x + w - 12, y + 5), "#ffd295")
    for top, col, light in ((117, "#ab658b", "#d68087"), (132, "#58487d", "#924f79"),
                            (145, "#2b365f", "#61517b")):
        for x in range(-30, 361, 30):
            h = top - rng.randrange(7, 32)
            pen.polygon([(x-45, 165), (x, h), (x+4, h), (x+43, 165)], col)
            pen.polygon([(x+3, h), (x+4, h), (x+27, h+26), (x+10, h+17)], light)
    pen.rectangle((0, 152, 319, 179), "#305785")
    for _ in range(330):
        x, y = rng.randrange(320), rng.randrange(153, 180)
        pen.line((x, y, x+rng.randint(2, 12), y),
                 rng.choice(("#eda28e", "#ffd190") if abs(x-234) < y-143 else ("#4d789d", "#233e70")))
    for x, y in ((6, 103), (288, 79), (306, 123), (47, 150), (135, 160)):
        pen.rectangle((x-6, y+9, x+6, 179), "#182745")
        pen.rectangle((x-4, y+11, x-1, 179), "#394572")
        pen.rectangle((x-8, y+6, x+8, y+9), "#152441")
        pen.rectangle((x-4, y, x+4, y+5), "#ffe193")
        pen.rectangle((x-1, y, x+1, y+5), "#fffdd7")
        pen.polygon([(x-7, y-1), (x, y-8), (x+7, y-1)], "#23294b")
        pen.line((x, y-13, x, y-8), "#272948")
        for row in range(y+18, 180, 10):
            pen.rectangle((x+1, row, x+2, row+3), "#ffbf6b")
    for x in range(320):
        h = rng.randint(3, 14) + max(0, 17-x//3, 18-(319-x)//3)
        pen.line((x, 180-h, x, 179), "#141d37")
    for y in (46, 89, 132):
        for x in range(26, 282, 10):
            pen.line((x, y, x+2, y), "#fee9c1")
        pen.polygon([(14, y-3), (18, y), (14, y+3)], "#ffe29e")
    pen.rectangle((0, 0, 319, 18), "#131c36")
    pen.line((0, 18, 319, 18), "#557497")
    pen.rectangle((0, 161, 319, 179), "#131c36")
    pen.line((0, 161, 319, 161), "#557497")
    return sky


def airship(frame):
    sprite = Image.new("RGBA", (44, 30))
    p = ImageDraw.Draw(sprite)
    ink = "#242039"
    p.line((11, 14, 15, 24), ink, 2)
    p.line((31, 14, 27, 24), ink, 2)
    p.polygon([(12, 22), (35, 22), (30, 28), (17, 28)], ink)
    p.rectangle((16, 23, 30, 25), "#c05447")
    for x in (18, 22, 26):
        p.rectangle((x, 23, x+1, 24), "#faffcb")
    p.polygon([(12, 10), (2, 3), (3, 17)], "#ff6039", ink)
    p.ellipse((5, 0, 41, 19), "#ac3448", ink, 2)
    p.ellipse((7, 2, 39, 15), "#f86a34")
    p.ellipse((9, 2, 36, 11), "#ffbb43")
    for x in (13, 28):
        p.arc((x, 1, x+10, 17), 95, 260, "#fff0aa", 3)
    p.line((15, 4, 24, 4), "#fffac0", 2)
    p.rectangle((7, 12, 38, 13), "#ffdb84")
    p.rectangle((7, 19, 13, 22), ink)
    p.rectangle((8, 20, 13, 21), "#50bfc8")
    p.line(((6, 16, 6, 25), (3, 18, 8, 23), (2, 21, 9, 21), (3, 23, 8, 18))[frame], "#acfffe", 2)
    return sprite


def produce(path):
    atlas = Image.new("RGBA", (320, 224))
    atlas.paste(harbor(), (0, 0))
    for i in range(4):
        atlas.paste(airship(i), (i * 44, 184))
    p = ImageDraw.Draw(atlas)
    for r, color in ((10, "#1b253f"), (8, "#0f908d"), (7, "#52fff0"), (5, "#0998ac"), (3, "#fffbd4")):
        p.polygon([(191, 196-r), (191+r*3//4, 196), (191, 196+r), (191-r*3//4, 196)], color)
    p.line((206, 186, 206, 190), "#fff59d")
    p.line((204, 188, 208, 188), "#fff59d")
    p.point((206, 188), "#ffffff")
    # Slices are declared in the companion metadata; refuse an accidental second output.
    if path.exists():
        raise SystemExit("ARP-RELAY-ART-EXISTS")
    atlas.save(path, format="PNG")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    produce(parser.parse_args().output)
