"""Build a fresh BIOS El Torito ISO with an independent Linux initramfs."""
import gzip
import io
import os
import re
import shutil
import stat
import subprocess
import sys
import tarfile
from pathlib import Path
from fetch import CACHE, ROOT, fetch

sys.path.insert(0, str(CACHE / "python"))
import pycdlib
from art import shell_art
from graphical import install_graphics

def archive(name):
    raw=(CACHE/name).read_bytes()
    offset=8
    while offset<len(raw):
        hdr=raw[offset:offset+60]
        size=int(hdr[48:58])
        if hdr.startswith(b"data.tar"):
            return tarfile.open(fileobj=io.BytesIO(raw[offset+60:offset+60+size]))
        offset+=60+size+size%2
    raise ValueError(name)

def original_files():
    iso=pycdlib.PyCdlib()
    iso.open(str(CACHE/"mini.iso"))
    try:
        for name in ("linux","isolinux.bin","ldlinux.c32","initrd.gz"):
            with (CACHE/name).open("wb") as file:
                iso.get_file_from_iso_fp(file,rr_path="/"+name)
    finally:
        iso.close()
    data=gzip.decompress((CACHE/"initrd.gz").read_bytes())
    files={}
    p=0
    while data[p:p+6]==b"070701":
        fields=[int(data[p+i:p+i+8],16) for i in range(6,110,8)]
        name=data[p+110:p+109+fields[11]].decode().removeprefix("./")
        p=(p+110+fields[11]+3)&~3
        files[name]=data[p:p+fields[6]]
        p=(p+fields[6]+3)&~3
    return files

def compile_helpers(libc, libx11):
    sdk=CACHE/"sdk"
    for package in ("libc-dev.deb","linux-dev.deb","x11-dev.deb","x11proto-dev.deb"):
        with archive(package) as tar:
            for f in tar:
                name=f.name.removeprefix("./")
                if f.isfile() and (name.startswith("usr/include/") or name.endswith(("/crt1.o","/crti.o","/crtn.o"))):
                    path=sdk/name
                    path.parent.mkdir(parents=True,exist_ok=True)
                    path.write_bytes(tar.extractfile(f).read())
    (sdk/"libc.so.6").write_bytes(libc)
    (sdk/"libX11.so.6").write_bytes(libx11)
    unity=Path("C:/Program Files/Unity/Hub/Editor")
    found=sorted(unity.glob("*/Editor/Data/PlaybackEngines/WebGLSupport/BuildTools/Emscripten/llvm/clang.exe"))
    clang=os.getenv("CLANG") or shutil.which("clang") or (str(found[-1]) if found else "clang")
    local=Path(clang).with_name("lld.exe")
    linker=os.getenv("LLD") or (str(local) if local.exists() else "ld.lld")
    includes=sdk/"usr/include"
    crt=sdk/"usr/lib/x86_64-linux-gnu"
    args=[linker]
    if Path(linker).stem=="lld": args+=["-flavor","gnu"]
    for name, libraries in (("start-key", []), ("sever-layout", [sdk/"libX11.so.6"])):
        obj=CACHE/(name+".o")
        subprocess.run([clang,"--target=x86_64-linux-gnu","--sysroot="+str(sdk),"-isystem",str(includes/"x86_64-linux-gnu"),"-O2","-Wall","-Wextra","-Werror","-c",ROOT/"src"/(name+".c"),"-o",obj],check=True)
        subprocess.run(args+["-m","elf_x86_64","-z","noexecstack","--dynamic-linker","/lib64/ld-linux-x86-64.so.2",crt/"crt1.o",crt/"crti.o",obj,*libraries,sdk/"libc.so.6",crt/"crtn.o","-o",CACHE/name],check=True)

class Rootfs:
    def __init__(self):
        self.entries={}

    def put(self,name,data=b"",mode=0o100644):
        for parent in reversed(Path(name).parents):
            if str(parent)!=".":
                self.entries.setdefault(parent.as_posix(),(stat.S_IFDIR|0o755,b"",0,0))
        self.entries[name]=(mode,data,0,0)

    def pack(self):
        out=bytearray()
        for ino,(name,(mode,data,maj,minr)) in enumerate([*self.entries.items(),("TRAILER!!!",(0,b"",0,0))],1):
            name=name.encode()+b"\0"
            fields=(ino,mode,0,0,2 if stat.S_ISDIR(mode) else 1,0,len(data),0,0,maj,minr,len(name),0)
            out+=b"070701"+"".join(f"{x:08x}" for x in fields).encode()+name
            out+=bytes(-len(out)%4)
            out+=data
            out+=bytes(-len(out)%4)
        return gzip.compress(out,compresslevel=6,mtime=0)

def build():
    fetch()
    original=original_files()
    lib="lib/x86_64-linux-gnu/"
    shell_art(CACHE)
    root=Rootfs()
    for d in ("dev","etc","proc","sys","tmp","bin","home/guest/Documents"):
        root.put(d,mode=0o41777 if d=="tmp" else 0o40755)
    root.entries["dev/console"]=(0o20600,b"",5,1)
    root.put("bin/sh",b"busybox",0o120777)
    root.put("usr/bin/env",b"/bin/env",0o120777)
    zone=os.environ.get("SEVER_TIMEZONE","Asia/Yekaterinburg")
    if not re.fullmatch(r"[A-Za-z0-9_+-]+(?:/[A-Za-z0-9_+-]+)*",zone):
        raise ValueError("Invalid IANA time zone: "+zone)
    with archive("tzdata.deb") as tar:
        path="usr/share/zoneinfo/"+zone
        zone_data=tar.extractfile("./"+path).read()
        if not zone_data.startswith(b"TZif"): raise ValueError("Invalid TZif file: "+zone)
        root.put(path,zone_data)
        root.put("etc/localtime",("/"+path).encode(),0o120777)
        root.put("etc/timezone",(zone+"\n").encode())
        root.put("share/licenses/tzdata.txt",tar.extractfile("./usr/share/doc/tzdata/copyright").read())
    root.put("bin/blkid",original["sbin/blkid"],0o100755)
    for pkg,src,dest in [("busybox.deb","./bin/busybox","bin/busybox"),("bash.deb","./bin/bash-static","bin/bash")]:
        with archive(pkg) as tar:
            root.put(dest,tar.extractfile(src).read(),0o100755)
            for f in tar:
                if f.isfile() and f.name.endswith("/copyright"):
                    root.put("share/licenses/"+pkg+".txt",tar.extractfile(f).read())
    for name in ("libc.so.6","ld-linux-x86-64.so.2"):
        root.put(lib+name,original[lib+name],0o100755)
    root.put("lib64/ld-linux-x86-64.so.2",("/"+lib+"ld-linux-x86-64.so.2").encode(),0o120777)
    modules={Path(k).stem.replace("-","_"):v for k,v in original.items() if k.endswith(".ko")}
    for package in ("mouse.udeb","ata.udeb","sata.udeb","ext4.udeb"):
        with archive(package) as tar:
            modules.update({Path(f.name).stem.replace("-","_"):tar.extractfile(f).read() for f in tar if f.name.endswith(".ko")})
    builtins=next(v for k,v in original.items() if k.endswith("/modules.builtin"))
    seen={Path(k).stem.replace("-","_") for k in builtins.decode().splitlines()}
    sequence=[]
    def addmod(name):
        if name in seen: return
        seen.add(name)
        data=modules[name]
        match=re.search(rb"\x00depends=([^\x00]*)",data)
        for dep in match[1].decode().split(",") if match and match[1] else []:
            addmod(dep.replace("-","_"))
        sequence.append(name)
        root.put(f"drivers/{len(sequence):02d}-{name}.ko",data)
    # The ext4 checksum provider is requested at mount time, outside modinfo dependencies.
    for driver in ("psmouse","sd_mod","ahci","crc32c_generic","ext4"):
        addmod(driver)
    for src,dst in [("init","init"),("mount-home","etc/sever/mount-home"),("session","etc/session"),("bashrc","etc/bashrc")]:
        root.put(dst,(ROOT/"src"/src).read_bytes().replace(b"\r\n",b"\n"),0o100755)
    install_graphics(root,archive)
    compile_helpers(original[lib+"libc.so.6"],root.entries[lib+"libX11.so.6"][1])
    for name in ("start-key","sever-layout"):
        root.put("bin/"+name,(CACHE/name).read_bytes(),0o100755)
    for n in ("wall.png","start.png","files.png","terminal.png","settings.png","desks.png","bell.png"):
        root.put("share/"+n,(CACHE/n).read_bytes())
    root.put("share/licenses/DejaVu.txt",(ROOT/"assets/LICENSE_DEJAVU").read_bytes())
    root.put("etc/os-release",b'NAME="Sever OS"\nID=sever\nVERSION_ID=0.2\n')
    root.put("etc/passwd",b"root:x:0:0:Live session:/home/guest:/bin/bash\n")
    root.put("etc/group",b"root:x:0:\n")
    root.put("usr/bin/severctl",b"/etc/sever/severctl",0o120777)
    welcome=(ROOT/"src/home/Readme.txt").read_bytes()
    root.put("home/guest/Readme.txt",welcome)
    root.put("etc/sever/Readme.txt",welcome)
    iso=pycdlib.PyCdlib()
    iso.new(interchange_level=3,rock_ridge="1.09",vol_ident="SEVER_02")
    for name,data in [("isolinux.bin",(CACHE/"isolinux.bin").read_bytes()),("ldlinux.c32",(CACHE/"ldlinux.c32").read_bytes()),("linux",(CACHE/"linux").read_bytes()),("root.gz",root.pack()),("isolinux.cfg",b"DEFAULT sever\nPROMPT 0\nTIMEOUT 0\nLABEL sever\n KERNEL linux\n APPEND initrd=root.gz rdinit=/init vga=0x317 nomodeset quiet loglevel=3 console=ttyS0,115200 console=tty1\n")]:
        iso.add_fp(io.BytesIO(data),len(data),iso_path="/"+name.upper()+";1",rr_name=name)
    iso.add_eltorito("/ISOLINUX.BIN;1",bootcatfile="/BOOT.CAT;1",rr_bootcatname="boot.cat",boot_load_size=4,boot_info_table=True)
    dest=ROOT/"out"
    dest.mkdir(exist_ok=True)
    output=dest/"Sever-0.2-x86_64.iso"
    iso.write(str(output.with_suffix(".tmp")))
    iso.close()
    output.with_suffix(".tmp").replace(output)
    print(f"{output} ({output.stat().st_size:,} bytes), drivers: {sequence}")

if __name__=="__main__":
    build()
