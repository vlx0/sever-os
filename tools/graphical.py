"""Select the X11 runtime and its ELF dependencies for the live image."""
import gzip
import json
import posixpath
import stat
import struct
from pathlib import PurePosixPath
from fetch import CACHE, ROOT

def gtk_entries():
    data=gzip.decompress((CACHE/"gtk.gz").read_bytes())
    offset=0
    while data[offset:offset+6]==b"070701":
        fields=[int(data[offset+i:offset+i+8],16) for i in range(6,110,8)]
        name=data[offset+110:offset+109+fields[11]].decode().removeprefix("./")
        offset=(offset+110+fields[11]+3)&~3
        if name=="TRAILER!!!": break
        if not stat.S_ISDIR(fields[1]):
            yield name,(fields[1],data[offset:offset+fields[6]])
        offset=(offset+fields[6]+3)&~3

def needed(blob):
    if blob[:5]!=b"\x7fELF\x02": return []
    start=struct.unpack_from("<Q",blob,40)[0]
    size,count=struct.unpack_from("<HH",blob,58)
    sections=[struct.unpack_from("<IIQQQQIIQQ",blob,start+i*size) for i in range(count)]
    for section in sections:
        if section[1]!=6: continue
        strings=sections[section[6]][4]
        names=[]
        for i in range(section[4],section[4]+section[5],section[9]):
            tag,value=struct.unpack_from("<QQ",blob,i)
            if tag==1:
                begin=strings+value
                names.append(blob[begin:blob.index(b"\0",begin)].decode())
        return names
    return []

def install_graphics(root,archive):
    files=dict(gtk_entries())
    packages=json.loads((ROOT/"tools/desktop-packages.json").read_text())
    for package in packages:
        with archive(package) as tar:
            for member in tar:
                name=member.name.removeprefix("./")
                if member.isfile(): files[name]=(stat.S_IFREG|member.mode,tar.extractfile(member).read())
                elif member.issym(): files[name]=(0o120777,member.linkname.encode())
                elif member.islnk(): files[name]=(0o120777,("/"+member.linkname.removeprefix("./")).encode())
                if name.endswith("/copyright") and member.isfile():
                    root.put("share/licenses/"+package+".txt",files[name][1])
    def resolve(name):
        for _ in range(20):
            mode,data=files[name]
            if not stat.S_ISLNK(mode): return mode,data
            name=posixpath.normpath(posixpath.join(posixpath.dirname(name),data.decode())).lstrip("/")
        raise ValueError("Symlink cycle: "+name)
    libraries={PurePosixPath(n).name:n for n in files if posixpath.dirname(n) in
               ("lib/x86_64-linux-gnu","usr/lib/x86_64-linux-gnu","lib","usr/lib")}
    done=set()
    missing=set()
    def install(name,destination=None):
        destination=destination or name
        if destination in done: return
        done.add(destination)
        mode,data=resolve(name)
        root.put(destination,data,mode)
        for dep in needed(data):
            if dep not in libraries:
                missing.add(dep)
                continue
            install(libraries[dep],"lib/x86_64-linux-gnu/"+dep)
    for binary in ("Xorg","xkbcomp","setxkbmap","xauth","fluxbox","xterm","wish8.6","wmctrl","xprop","xdotool","xrandr"):
        install("usr/bin/"+binary)
    for name in files:
        if name.endswith(("/evdev_drv.so","/fbdev_drv.so","/libfbdevhw.so","/libshadow.so")):
            install(name)
        elif name.startswith(("usr/share/X11/xkb/","usr/share/tcltk/","etc/fonts/","usr/share/fontconfig/","usr/share/X11/locale/","usr/share/X11/app-defaults/XTerm","lib/terminfo/","usr/lib/locale/C.utf8/")):
            if stat.S_ISLNK(files[name][0]):
                root.put(name,files[name][1],0o120777)
            else: install(name)
        elif name.endswith(("/DejaVuSansMono.ttf","/DejaVuSans-Bold.ttf")):
            install(name)
        elif name.endswith("/evdev.ko"):
            install(name,"drivers/00-evdev.ko")
    root.put("usr/share/fonts/truetype/sever/DejaVuSans.ttf",(ROOT/"assets/DejaVuSans.ttf").read_bytes())
    # Core X11 font needed by legacy clients, including xterm's initial fontset.
    fonts="usr/share/fonts/X11/misc/"
    fixed=next(n for n in files if n.startswith(fonts) and n.endswith("/6x13.pcf.gz"))
    install(fixed)
    xlfd="-misc-fixed-medium-r-semicondensed--13-120-75-75-c-60-iso8859-1"
    root.put(fonts+"fonts.dir",f"1\n6x13.pcf.gz {xlfd}\n".encode())
    root.put(fonts+"fonts.alias",f"fixed {xlfd}\n".encode())
    root.put("usr/share/X11/XErrorDB",files["usr/share/X11/XErrorDB"][1])
    if missing: raise ValueError("Missing desktop libraries: "+", ".join(sorted(missing)))
    for name in ("init","keys","menu","apps","style"):
        root.put("etc/sever/fluxbox/"+name,(ROOT/"src/fluxbox"/name).read_bytes())
    style=root.entries["etc/sever/fluxbox/style"][1].decode()
    for name in ("close","maximize","iconify"):
        for variant,back,fore in [("","#274f52","#f5f8f4"),(".unfocus","#c9dbd6","#345757"),(".pressed","#557f78","#ffffff")]:
            rows=[]
            for y in range(30):
                row=""
                for x in range(30):
                    mark=(name=="close" and 10<=x<=20 and (x==y or x+y==30))
                    mark|=(name=="maximize" and 10<=x<=20 and 10<=y<=20 and (x in (10,20) or y in (10,20)))
                    mark|=(name=="iconify" and 10<=x<=20 and y==19)
                    row+="+" if mark else "."
                rows.append(row)
            pixels=["30 30 2 1",". c "+back,"+ c "+fore,*rows]
            image="/* XPM */\nstatic char *button[]={\n"+",\n".join('"'+line+'"' for line in pixels)+"\n};\n"
            path=f"/etc/sever/fluxbox/{name}{variant}.xpm"
            root.put(path.lstrip("/"),image.encode())
            style+=f"\nwindow.{name}{variant}.pixmap: {path}\n"
    root.put("etc/sever/fluxbox/style",style.encode())
    for name in ("shell.tcl","panels.tcl","applications.tcl","files.tcl","session-x","severctl","xorg.conf"):
        root.put("etc/sever/"+name,(ROOT/"src"/name).read_bytes().replace(b"\r\n",b"\n"),0o100755)
