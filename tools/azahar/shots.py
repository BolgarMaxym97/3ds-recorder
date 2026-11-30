#!/usr/bin/env python3
"""shots.py <sdmc dir>: screenshots for the UI tour (tour.sh) on Azahar's SD card, as the recorder
module and Rosalina write them (2.1's Gallery shows both):
  3ds/recorder/screenshots/<today>_101500.bmp          ours, both screens (400 x 480)
  3ds/recorder/screenshots/<yesterday>_213000.bmp      ours, the top screen alone (400 x 240)
  luma/screenshots/<2 days ago>_18-05-09.412_top.bmp   Rosalina's, its two files
                                          ..._bot.bmp
  luma/screenshots/top_0001.bmp                        an older Luma's name (the file's time)
Synthetic pictures (a sky, hills, a sun; a menu on the bottom screen): no game's art.
"""
import datetime
import math
import os
import struct
import sys


def bmp(path, w, h, pixel):
    """24-bit bottom-up BMP; pixel(x, y from the top) -> (r, g, b)"""
    rows = bytearray()
    for y in range(h - 1, -1, -1):
        for x in range(w):
            r, g, b = pixel(x, y)
            rows += bytes((b, g, r))
    head = b"BM" + struct.pack("<IHHI", 54 + len(rows), 0, 0, 54)
    head += struct.pack("<IiiHHIIiiII", 40, w, h, 1, 24, 0, len(rows), 2835, 2835, 0, 0)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(head + rows)


def top(x, y, hue=0):
    """a sky, the sun, two rows of hills"""
    sky = (40 + y // 3, 90 + y // 2, 200 - y // 4)
    if (x - 300) ** 2 + (y - 60) ** 2 < 28 ** 2:
        return (255, 214, 90)
    h1 = 150 + 20 * math.sin((x + hue) / 40)
    h2 = 185 + 14 * math.sin((x + 2 * hue) / 23 + 1)
    if y > h2:
        return (40, 120 + (y - 180) // 2, 60)
    if y > h1:
        return (70, 150, 80)
    return sky


def bottom(x, y):
    """a game's menu: a dark panel, three buttons, a cursor"""
    c = (24, 28, 40)
    for i in range(3):
        if 40 <= x < 280 and 40 + i * 60 <= y < 88 + i * 60:
            c = (230, 90, 70) if i == 1 else (60, 70, 100)
    if 30 <= x < 38 and 104 <= y < 120:
        c = (255, 255, 255)
    return c


def both(x, y):
    if y < 240:
        return top(x, y)
    return bottom(x - 40, y - 240) if 40 <= x < 360 else (0, 0, 0)


def main():
    sd = sys.argv[1]
    now = datetime.datetime.now()
    day = lambda n: (now - datetime.timedelta(days=n)).strftime("%Y%m%d")
    ours = os.path.join(sd, "3ds/recorder/screenshots")
    luma = os.path.join(sd, "luma/screenshots")
    bmp(f"{ours}/{day(0)}_101500.bmp", 400, 480, both)
    bmp(f"{ours}/{day(1)}_213000.bmp", 400, 240, lambda x, y: top(x, y, 90))
    d2 = now - datetime.timedelta(days=2)
    stem = d2.strftime("%Y-%m-%d") + "_18-05-09.412"
    bmp(f"{luma}/{stem}_top.bmp", 400, 240, lambda x, y: top(x, y, 200))
    bmp(f"{luma}/{stem}_bot.bmp", 320, 240, bottom)
    old = f"{luma}/top_0001.bmp"
    bmp(old, 400, 240, lambda x, y: top(x, y, 400))
    t = (now - datetime.timedelta(days=9)).timestamp()
    os.utime(old, (t, t))


if __name__ == "__main__":
    main()
