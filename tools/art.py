"""Original landscape and UI surfaces, rasterized for the guest framebuffer."""
import math
import random
import struct
from functools import lru_cache
from PIL import Image, ImageDraw, ImageFont
from fetch import ROOT

W, H = 1024, 768
FONT = ROOT / "assets/DejaVuSans.ttf"

@lru_cache
def font(size):
    return ImageFont.truetype(str(FONT), size)

def label(draw, xy, text, size, color):
    draw.text(xy, text, font=font(size), fill=color, anchor="lt")

def mix(a, b, t):
    return tuple(round(x + (y-x)*t) for x,y in zip(a,b))

def landscape():
    img = Image.new("RGB", (W,H))
    draw = ImageDraw.Draw(img)
    for y in range(H):
        draw.line((0,y,W,y), fill=mix((17,39,58),(152,177,170),min(1,y/560)))
    pixels = img.load()
    for x in range(W):
        crest = 121 + 58*math.sin(x/218) + 37*math.sin(x/119+.7)
        width = 31 + 10*math.sin(x/153)
        strength = .34 + .23*math.cos(x/210-.8)
        for y in range(max(0,int(crest-145)),min(H,int(crest+108))):
            glow = math.exp(-((y-crest)/width)**2/2)
            bloom = math.exp(-((y-crest+34)/63)**2/2)
            pixels[x,y] = mix(pixels[x,y], (109,204,170), strength*(.62*glow+.38*bloom))
    rng = random.Random(248)
    for _ in range(155):
        x,y = rng.randrange(W),rng.randrange(222)
        draw.point((x,y),fill=mix(pixels[x,y],(226,235,219),rng.uniform(.2,.7)))
    draw.ellipse((755,81,816,142),fill=(235,222,177))
    # Alpine ridges become darker and more sharply defined towards the foreground.
    for baseline, amplitude, tint, shadow, snowy in [
        (391,100,(157,177,178),(119,151,160),True),
        (459,135,(120,156,158),(77,120,132),True),
        (521,125,(87,133,137),(53,100,113),False),
        (591,77,(62,110,113),(43,89,100),False),
        (671,69,(39,82,89),(28,66,78),False),
    ]:
        anchors=[(-90,baseline)]
        while anchors[-1][0] < W+105:
            px=anchors[-1][0]+rng.randint(48,112)
            anchors.append((px,baseline-int(amplitude*rng.uniform(.08,1))))
        ridge=[]
        for (ax,ay),(bx,by) in zip(anchors,anchors[1:]):
            for x in range(ax,bx):
                t=(x-ax)/(bx-ax)
                jitter=(2*math.sin(x*.15)+3*math.sin(x*.072))*math.sin(t*math.pi)
                ridge.append((x,round(ay+(by-ay)*t+jitter)))
        draw.polygon(ridge+[(ridge[-1][0],H),(ridge[0][0],H)],fill=tint)
        for i in range(1,len(anchors)-1):
            ax,ay=anchors[i-1]; px,py=anchors[i]; bx,by=anchors[i+1]
            if py>=min(ay,by): continue
            foot=px+int((bx-px)*.42)
            draw.polygon([(px,py),(bx,by),(foot,baseline+34),(px+8,py+25)],fill=shadow)
            if snowy:
                draw.polygon([(px,py),(round(px+(bx-px)*.34),round(py+(by-py)*.34)),
                              (px+9,py+6),(px+7,py+13),(px,py+6),(px-7,py+11),
                              (round(px+(ax-px)*.25),round(py+(ay-py)*.25))],fill=mix(tint,(222,227,209),.64))
    # A close pine-covered slope gives the desktop a clean bottom edge.
    floor=[]
    for x in range(-10,W+12):
        y=int(679+25*math.sin(x/147)+16*math.cos(x/74))
        floor.append((x,y))
        if x%6==0:
            h=rng.randint(7,28); spread=h*.22
            draw.polygon([(x,y-h),(x-spread,y+2),(x+spread,y+2)],fill=(22,55,64))
    draw.polygon(floor+[(W+12,H),(-10,H)],fill=(22,55,64))
    return img

INK = "#17333e"
MUTED = "#526b72"
PANEL = "#f5f7f2"

def shell_art(dest):
    landscape().save(dest/"wall.png",optimize=True)
    for key,kind in [("start","start"),("files","files"),("terminal","term"),("settings","settings"),("desks","desks"),("bell","bell")]:
        tile=Image.new("RGBA",(128,128))
        d=ImageDraw.Draw(tile)
        if kind in ("start","files","term"):
            icon(d,10,12,kind,4)
        elif kind=="settings":
            for y,c in [(31,42),(65,84),(97,54)]:
                d.rounded_rectangle((16,y-4,111,y+4),radius=4,fill="#396769")
                d.ellipse((c-10,y-10,c+10,y+10),fill="#2d7273",outline="#e4f0ec",width=4)
        elif kind=="desks":
            d.rounded_rectangle((13,25,83,83),radius=7,outline="#486e71",width=7)
            d.rounded_rectangle((47,48,116,105),radius=7,fill="#89aaa1",outline="#385c60",width=6)
        else:
            d.arc((32,23,95,91),180,360,fill=INK,width=7)
            d.line([(33,54),(30,78),(20,90),(105,90),(95,78),(93,54)],fill=INK,width=7)
            d.arc((50,85,77,108),0,180,fill=INK,width=6)
        tile.resize((32,32),Image.Resampling.LANCZOS).save(dest/(key+".png"))

def icon(d,x,y,kind,scale=1):
    def points(coords):
        return [(int(x+a*scale),int(y+b*scale)) for a,b in coords]
    if kind == "start":
        d.polygon(points([(13,0),(25,23),(13,17),(1,23)]),fill="#1c6469")
        d.polygon(points([(13,5),(13,17),(5,20)]),fill="#91bd9a")
    if kind == "files":
        d.polygon(points([(0,5),(9,5),(12,8),(25,8),(25,22),(0,22)]),fill="#aa6f28")
        d.rounded_rectangle([*points([(1,10)])[0],*points([(26,24)])[0]],radius=3,fill="#e9b453")
    if kind == "term":
        d.rounded_rectangle([*points([(0,3)])[0],*points([(26,23)])[0]],radius=4,fill=INK)
        d.line(points([(5,9),(10,13),(5,17)]),fill="#bddeaf",width=2)
        d.line(points([(13,17),(19,17)]),fill="#bddeaf",width=2)

def surfaces(dest):
    wallpaper = landscape()
    d = ImageDraw.Draw(wallpaper)
    d.rectangle((0,704,W,H), fill="#eaf0eb")
    d.line((0,704,W,704),fill="#ffffff")
    label(d,(25,729),"Север",18,INK)
    for x,k in [(424,"start"),(488,"files"),(552,"term")]:
        d.rounded_rectangle((x,713,x+48,760),radius=13,fill="#dce7df")
        icon(d,x+11,724,k)
    (dest/"desk.rgb").write_bytes(wallpaper.tobytes())

    menu=Image.new("RGB",(386,286))
    m=ImageDraw.Draw(menu)
    menu.paste(wallpaper.crop((319,401,705,687)))
    m.rounded_rectangle((0,0,385,285),radius=20,fill=PANEL,outline="#c5d1c9")
    label(m,(26,24),"Пуск",29,INK)
    for y,k,title,sub,key in [(77,"files","Файлы","Домашняя папка","F"),(148,"term","Терминал","Командная оболочка Bash","T")]:
        m.rounded_rectangle((16,y-7,369,y+53),radius=11,fill="#e7eee7")
        icon(m,32,y+7,k,1.2)
        label(m,(83,y+1),title,18,INK)
        label(m,(84,y+28),sub,13,MUTED)
        label(m,(341,y+11),key,14,MUTED)
    m.line((25,218,359,218),fill="#ccd7cc")
    label(m,(26,241),"Выключить",15,INK)
    label(m,(250,242),"Esc  ·  закрыть",13,MUTED)
    (dest/"menu.rgb").write_bytes(menu.tobytes())

    pane=wallpaper.crop((166,118,858,600))
    p=ImageDraw.Draw(pane)
    p.rounded_rectangle((0,0,691,481),radius=17,fill=PANEL,outline="#bdccc4")
    icon(p,25,22,"files")
    label(p,(69,22),"Файлы",23,INK)
    label(p,(645,19),"×",26,INK)
    p.line((0,67,691,67),fill="#ced9d1")
    label(p,(28,88),"‹  Назад",15,MUTED)
    p.line((24,127,665,127),fill="#d9e2da")
    label(p,(27,449),"↑ ↓  Выбрать     Enter  Открыть     Backspace  Назад",13,MUTED)
    (dest/"files.rgb").write_bytes(pane.tobytes())

    # Index by Unicode codepoint to support Cyrillic filenames.
    chars = list(range(32,127))+list(range(0x400,0x500))+[0x2026]
    with (dest/"font.bin").open("wb") as f:
        for code in chars:
            cell=Image.new("L",(20,24))
            ImageDraw.Draw(cell).text((0,0),chr(code),font=font(16),fill=255)
            f.write(struct.pack("<HB",code,min(20,round(font(16).getlength(chr(code))))))
            f.write(cell.tobytes())
