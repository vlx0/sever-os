"""Bake original desktop artwork into the EFI executable. No guest graphics dependencies."""
from array import array
import math
import random
import sys

from PIL import Image, ImageChops, ImageDraw, ImageFilter
from art import font

KEY = "#ff00ff"
INK = "#172333"
MUTED = "#4c5e72"
PANEL = "#f4f7fb"
BAR = "#e7eff8"


def icon(d, x, y, kind, size):
    def box(a, b, c, e):
        return (x + a*size//32, y + b*size//32, x + c*size//32, y + e*size//32)
    if kind == "start":
        for i, shade in enumerate(("#37b8ff", "#159cff", "#1488f6", "#0872d5")):
            a, b = (i % 2)*16, (i//2)*16
            d.rectangle(box(a, b, a+13, b+13), fill=shade)
    elif kind == "files":
        d.rounded_rectangle(box(0, 4, 15, 20), radius=3, fill="#eda92c")
        d.rounded_rectangle(box(0, 8, 31, 28), radius=3, fill="#d99820")
        d.rounded_rectangle(box(2, 11, 29, 22), radius=2, fill="#fff2bf")
        d.rounded_rectangle(box(0, 14, 31, 29), radius=3, fill="#ffd563")
    elif kind == "terminal":
        d.rounded_rectangle(box(0, 3, 31, 29), radius=4, fill="#28394d")
        d.line(box(6, 10, 12, 16), fill="white", width=2)
        d.line(box(12, 16, 6, 22), fill="white", width=2)
        d.line(box(16, 22, 23, 22), fill="#a1e2ff", width=2)


def label(d, x, y, s, size=14, color=INK, anchor="lt"):
    d.text((x, y), s, font=font(size), fill=color, anchor=anchor)


def surface(w, h, color=KEY):
    im = Image.new("RGB", (w, h), color)
    return im, ImageDraw.Draw(im)


def wallpaper():
    # Northern lights over snowy mountains: the OS is called Sever (North).
    # Everything is baked into the image, so the guest only copies pixels.
    w, h = 640, 480
    rng = random.Random(20261224)
    im = Image.new("RGB", (w, h))
    d = ImageDraw.Draw(im)
    horizon = 305
    for y in range(h):
        t = min(1.0, y / horizon)
        r = int(5 + 9 * t + 13 * t * t)
        g = int(11 + 24 * t + 20 * t * t)
        b = int(32 + 56 * t + 34 * t * t)
        d.line((0, y, w, y), fill=(r, g, b))

    for _ in range(260):
        x = rng.randrange(w)
        y = rng.randrange(0, horizon - 30)
        bright = rng.random()
        if bright > 0.93:
            d.point((x, y), fill=(240, 248, 255))
            for dx, dy in ((-1, 0), (1, 0), (0, -1), (0, 1)):
                d.point((x + dx, y + dy), fill=(110, 140, 185))
        else:
            v = int(80 + 140 * bright)
            d.point((x, y), fill=(v, v, min(255, v + 25)))

    moon_x, moon_y, moon_r = 524, 74, 21
    halo = Image.new("RGB", (w, h), (0, 0, 0))
    hd = ImageDraw.Draw(halo)
    hd.ellipse((moon_x - moon_r - 26, moon_y - moon_r - 26,
                moon_x + moon_r + 26, moon_y + moon_r + 26), fill=(26, 34, 52))
    halo = halo.filter(ImageFilter.GaussianBlur(16))
    im = ImageChops.add(im, halo)
    moon = Image.new("L", (w, h), 0)
    md = ImageDraw.Draw(moon)
    md.ellipse((moon_x - moon_r, moon_y - moon_r, moon_x + moon_r, moon_y + moon_r), fill=255)
    md.ellipse((moon_x - moon_r + 10, moon_y - moon_r - 5, moon_x + moon_r + 10, moon_y + moon_r - 5), fill=0)
    im.paste((236, 242, 230), (0, 0), moon)

    glow = Image.new("RGB", (w, h), (0, 0, 0))
    gp = glow.load()
    bands = [
        (168, 24, 0.0125, 0.4, 128, (36, 255, 150), (30, 110, 255), 0.95),
        (206, 18, 0.0185, 2.1, 96, (70, 255, 196), (120, 80, 255), 0.72),
        (132, 16, 0.0095, 4.0, 84, (30, 220, 170), (60, 90, 230), 0.55),
    ]
    for base, amp, freq, phase, height, low, high, inten in bands:
        for x in range(w):
            y0 = base + amp * math.sin(x * freq + phase) + 0.4 * amp * math.sin(x * freq * 2.7 + phase * 1.7)
            hh = height * (0.72 + 0.28 * math.sin(x * freq * 1.9 + phase * 0.6))
            ray = 0.72 + 0.28 * math.sin(x * 0.23 + phase * 3.0)
            for k in range(int(hh)):
                t = k / hh
                a = (1 - t) ** 1.7 * inten * ray
                yy = int(y0 - k)
                if yy < 0 or yy >= h:
                    continue
                r = int(low[0] * (1 - t) + high[0] * t)
                g = int(low[1] * (1 - t) + high[1] * t)
                b = int(low[2] * (1 - t) + high[2] * t)
                px = gp[x, yy]
                gp[x, yy] = (min(255, px[0] + int(r * a)),
                             min(255, px[1] + int(g * a)),
                             min(255, px[2] + int(b * a)))
    glow = glow.filter(ImageFilter.GaussianBlur(3.4))
    im = ImageChops.add(im, glow)
    d = ImageDraw.Draw(im)

    def ridge(base, amp, seed, step=18):
        r = random.Random(seed)
        pts = []
        for x in range(0, w + step, step):
            y = base - abs(r.gauss(0, amp))
            pts.append((min(x, w), int(y)))
        return pts

    def mountains(pts, color, snow=None):
        d.polygon(pts + [(w, h), (0, h)], fill=color)
        if snow:
            for i in range(1, len(pts) - 1):
                x, y = pts[i]
                if y < pts[i - 1][1] and y <= pts[i + 1][1]:
                    spread = 10 + (pts[i - 1][1] - y) // 3
                    d.polygon([(x, y), (x - spread, y + 15), (x - spread // 3, y + 11),
                               (x, y + 16), (x + spread // 3, y + 10), (x + spread, y + 15)],
                              fill=snow)

    mountains(ridge(300, 22, 11), (24, 50, 84), (150, 182, 214))
    mountains(ridge(334, 30, 23), (15, 33, 58), (196, 220, 240))
    mountains(ridge(372, 26, 37), (8, 18, 34), (214, 232, 246))

    d.polygon([(0, 420), (90, 410), (210, 424), (330, 412), (470, 426), (580, 414), (w, 420),
               (w, h), (0, h)], fill=(206, 226, 242))
    d.polygon([(0, 444), (120, 436), (260, 450), (400, 438), (540, 452), (w, 442),
               (w, h), (0, h)], fill=(178, 204, 226))

    def pine(x, base_y, height, color):
        tiers = 4
        for i in range(tiers):
            t = i / tiers
            half = int(height * 0.30 * (1 - t * 0.55))
            top = base_y - height + int(height * 0.62 * t)
            bottom = base_y - height + int(height * 0.62 * (t + 1)) + 4
            d.polygon([(x, top), (x - half, bottom), (x + half, bottom)], fill=color)
        d.rectangle((x - 2, base_y - 6, x + 2, base_y + 4), fill=color)

    for x, base_y, height in ((64, 452, 86), (104, 446, 58), (556, 450, 78), (598, 444, 52),
                              (486, 440, 44), (150, 438, 36)):
        pine(x, base_y, height, (9, 22, 38))
    return im


def assets():
    yield "wall", wallpaper()
    im, d = surface(144, 48, BAR)
    for i, kind in enumerate(("start", "files", "terminal")):
        icon(d, i*48+11, 10, kind, 27)
    yield "task_icons", im
    for kind, title in (("files", "Проводник"), ("terminal", "Терминал")):
        im, d = surface(106, 64)
        icon(d, 34, 1, kind, 38)
        # Bake the label on a dark rounded plate so it reads on any wallpaper.
        width = round(font(13).getlength(title))
        d.rounded_rectangle((48-width//2, 43, 58+width//2, 63), radius=5, fill="#1e384b")
        label(d, 53, 46, title, 13, "white", "mt")
        yield "shortcut_" + kind, im
    im, d = surface(362, 194)
    d.rounded_rectangle((0, 0, 361, 193), radius=12, fill=PANEL, outline="#c5d3df")
    label(d, 25, 19, "Пуск", 22)
    label(d, 25, 59, "Закреплённые", 14)
    for i, (kind, title) in enumerate((("files", "Проводник"), ("terminal", "Терминал"))):
        x = 24 + 152*i
        d.rounded_rectangle((x, 84, x+141, 165), radius=7, fill="#e6eef7")
        icon(d, x+54, 94, kind, 33)
        label(d, x+71, 139, title, 14, INK, "mt")
    label(d, 181, 174, "Установить программу", 13, "#155a92", "mt")
    yield "menu", im
    im, d = surface(536, 342)
    d.rounded_rectangle((0, 0, 535, 341), radius=10, fill="#ffffff", outline="#bac9d8")
    d.rounded_rectangle((1, 1, 534, 48), radius=10, fill=PANEL)
    d.rectangle((1, 36, 534, 49), fill=PANEL)
    icon(d, 17, 12, "files", 25)
    label(d, 54, 17, "Проводник", 16)
    d.line((504, 18, 516, 30), fill=INK, width=2)
    d.line((516, 18, 504, 30), fill=INK, width=2)
    d.rectangle((1, 50, 158, 325), fill="#f1f5fa")
    d.line((159, 50, 159, 325), fill="#dbe3eb")
    label(d, 17, 71, "Расположение", 14, MUTED)
    label(d, 22, 113, "Загрузочный диск", 13)
    label(d, 22, 159, "Домашняя папка", 13)
    label(d, 22, 205, "Установка", 13)
    label(d, 22, 251, "Программы", 13)
    label(d, 180, 71, "Имя", 13, MUTED)
    d.line((180, 95, 514, 95), fill="#e4eaf0")
    yield "explorer", im
    im, d = surface(180, 24, "#ffffff")
    label(d, 1, 3, "Папка пуста", 14, MUTED)
    yield "empty_folder", im
    im, d = surface(132, 26, "#ffffff")
    d.rounded_rectangle((0, 0, 131, 25), radius=5, fill="#e3effb")
    label(d, 10, 5, "+ Новая заметка", 13)
    yield "new_note", im
    im, d = surface(342, 26, "#ffffff")
    for x, title in ((0, "Выбрать файл"), (115, "По ссылке"), (230, "Установить")):
        d.rounded_rectangle((x, 0, x+111, 25), radius=5, fill="#d9eafa")
        label(d, x+56, 6, title, 13, INK, "mt")
    yield "install_buttons", im
    im, d = surface(536, 44, PANEL)
    d.rounded_rectangle((15, 9, 35, 34), radius=3, fill="#3b83b9")
    for y in (15, 20, 25):
        d.line((19, y, 31, y), fill="#ffffff")
    label(d, 47, 12, "Блокнот", 16)
    d.rounded_rectangle((336, 7, 476, 36), radius=5, fill="#e0edf8")
    label(d, 346, 14, "Сохранить  Ctrl+S", 13)
    d.line((504, 16, 516, 28), fill=INK, width=2)
    d.line((516, 16, 504, 28), fill=INK, width=2)
    yield "note_header", im
    im, d = surface(325, 18*7, PANEL)
    for i, title in enumerate(("Сохранено", "Новая заметка", "Есть изменения",
                               "Достигнут предел в 460 байт", "Ошибка записи. Текст остался в редакторе.",
                               "Сохранить изменения?  Esc — продолжить.",
                               "Часть ввода пропущена. Проверьте текст.")):
        label(d, 0, 18*i+2, title, 12, MUTED)
    yield "note_status", im
    im, d = surface(124, 24, PANEL)
    d.rounded_rectangle((0, 0, 123, 23), radius=4, fill="#e0e7ef")
    label(d, 7, 4, "Не сохранять (D)", 12)
    yield "discard_note", im
    im, d = surface(95*14, 20, "#ffffff")
    for i in range(95):
        label(d, i*14, 2, chr(32+i), 13, INK, "la")
    yield "ascii", im


def build_art(work):
    asm = ['.section .rdata,"dr"']
    header = []
    for name, image in assets():
        path = work / (name + ".565")
        values = array("H", ((r >> 3) << 11 | (g >> 2) << 5 | b >> 3
                             for r, g, b in image.getdata()))
        if sys.byteorder != "little":
            values.byteswap()
        path.write_bytes(values.tobytes())
        asm.extend((".p2align 1", ".globl art_" + name, "art_" + name + ":",
                    '.incbin "' + path.as_posix() + '"'))
        header.extend((f"extern const uint16_t art_{name}[];",
                       f"static const struct sprite {name} = {{{image.width}, {image.height}, art_{name}}};"))
    (work / "desktop_art.h").write_text("\n".join(header), encoding="ascii")
    source = work / "desktop_images.S"
    source.write_text("\n".join(asm) + "\n", encoding="utf-8")
    return source
