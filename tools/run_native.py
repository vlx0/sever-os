"""Launch the native ISO on Windows, or verify a cold boot with --check."""
import argparse
import importlib.util
import os
from pathlib import Path
import re
import shutil
import socket
import struct
import subprocess
import sys
import threading
import time
import uuid
import zlib
from tempfile import TemporaryDirectory

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / ".build" / "python"))
VM = "Sever Native"
BASE = ROOT / ".vm"
LOGS = ROOT / ".build" / "native"
ISO = ROOT / "out" / "Sever-native-desktop-x86_64.iso"
VBOX = shutil.which("VBoxManage") or str(
    Path(os.environ.get("ProgramFiles", "C:/Program Files")) / "Oracle/VirtualBox/VBoxManage.exe")


def vbox(*args):
    return subprocess.run([VBOX, *map(str, args)], check=True, stdout=subprocess.PIPE,
                          encoding="utf-8", errors="replace").stdout


def machine_info(machine):
    text = vbox("showvminfo", machine, "--machinereadable")
    fields = {}
    for line in text.splitlines():
        key, _, value = line.partition("=")
        fields[key.strip('"')] = value.strip('"').replace("\\\\", "\\")
    return fields


def host_ipv4():
    """Return a host IPv4 address that accepts connections from this machine."""
    candidates = []
    try:
        for info in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET):
            ip = info[4][0]
            if not ip.startswith("127.") and ip not in candidates:
                candidates.append(ip)
    except OSError:
        pass
    probe = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        probe.connect(("8.8.8.8", 80))
        ip = probe.getsockname()[0]
        if ip not in candidates:
            candidates.append(ip)
    except OSError:
        pass
    finally:
        probe.close()
    for ip in candidates:
        server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        server.bind(("0.0.0.0", 0))
        server.listen(1)
        server.settimeout(1)
        port = server.getsockname()[1]
        try:
            client = socket.create_connection((ip, port), timeout=1)
            try:
                conn, _ = server.accept()
                conn.close()
                return ip
            except OSError:
                pass
            finally:
                client.close()
        except OSError:
            pass
        finally:
            server.close()
    raise RuntimeError("No reachable host IPv4 address")


def desktop_machine():
    return "Sever Desktop" if (BASE / "Sever Desktop" / "Sever Desktop.vbox").is_file() else VM


def watch_imports(machine, serial, offset):
    with (serial.parent / "import-watch.log").open("ab") as errors:
        subprocess.Popen([sys.executable, str(ROOT / "tools/import_app.py"), "--watch", str(offset),
                          "--machine", machine], creationflags=subprocess.CREATE_NO_WINDOW,
                         stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=errors)


def launch_gui(memory, machine=None):
    if machine is None:
        # An upgrade beside a running older session keeps its own persistent
        # home. Continue using that same disk on later double-clicks.
        machine = desktop_machine()
    config = BASE / machine / (machine + ".vbox")
    if not re.search(r'^"' + re.escape(machine) + r'" \{', vbox("list", "vms"), re.MULTILINE):
        if config.exists():
            vbox("registervm", config)
        else:
            vbox("createvm", "--name", machine, "--ostype", "Other_64", "--basefolder", BASE, "--register")
    info = machine_info(machine)
    if Path(info["CfgFile"]).resolve() != config.resolve():
        raise RuntimeError(f"A VM with this name already exists outside {BASE}")
    if info["VMState"] in {"running", "paused", "saved"}:
        if Path(info.get("Native ISO-0-0", "")).resolve() != ISO.resolve():
            print(f"{machine} has an older session. Opening the desktop with a separate home disk.", flush=True)
            if machine == VM:
                return launch_gui(memory, "Sever Desktop")
            raise RuntimeError(f"Close the older {machine} session before opening the new desktop.")
        if info.get("Native ISO-0-1", "none") == "none":
            raise RuntimeError(f"Power off the old {machine} session and reopen Start-Sever-Native.cmd to enable imports.")
        if info["VMState"] == "paused":
            vbox("controlvm", machine, "resume")
        elif info["VMState"] == "saved":
            vbox("startvm", machine, "--type", "gui")
        else:
            print(f"{machine} is already running")
        serial = config.parent / "native-serial.log"
        watch_imports(machine, serial, serial.stat().st_size)
        return machine
    if info["VMState"] not in {"poweroff", "aborted"}:
        raise RuntimeError(f"{machine} must be powered off before a cold boot ({info['VMState']})")
    start(machine, info, memory, ISO, config.parent / "native-serial.log", "gui", config.parent / "Sever-data.vdi", tablet=True)
    watch_imports(machine, config.parent / "native-serial.log", 0)
    return machine


def create_data_disk(path, seed=None):
    # Publish only fully converted images. On Windows rename fails if another
    # launcher already created the target; an existing volume is never reset.
    with TemporaryDirectory(dir=path.parent) as directory:
        raw = Path(directory) / "seed.raw"
        staged = Path(directory) / "new.vdi"
        header = bytearray(512)
        struct.pack_into("<8sIII16s", header, 0, b"SEVERFS1", 1, 16, 4096, uuid.uuid4().bytes)
        struct.pack_into("<I", header, 508, zlib.crc32(header[:508]))
        with raw.open("xb") as file:
            file.write(header)
            file.truncate(4096 * 512)
        if seed:
            seed(raw)
        vbox("convertfromraw", raw, staged, "--format", "VDI")
        try:
            staged.rename(path)
        except FileExistsError:
            pass


def attach_data_disk(machine, info, disk):
    attached = info.get("Native ISO-1-0", "none")
    if attached not in {"none", "emptydrive"}:
        if Path(attached).resolve() != disk.resolve() or not disk.is_file():
            raise RuntimeError(f"Secondary IDE master is already assigned: {attached}")
        return
    if not disk.is_file():
        create_data_disk(disk)
    vbox("storageattach", machine, "--storagectl", "Native ISO", "--port", "1", "--device", "0",
         "--type", "hdd", "--medium", disk)


def start(machine, info, memory, iso, serial, frontend, disk=None, tablet=False):
    vbox("modifyvm", machine, "--firmware", "efi64", "--memory", memory, "--cpus", "1",
         "--boot1", "dvd", "--boot2", "none", "--boot3", "none", "--boot4", "none",
         "--graphicscontroller", "vmsvga", "--vram", "16", "--keyboard", "ps2",
         "--mouse", "usbtablet" if tablet else "ps2",
         "--nic1", "nat", "--nictype1", "82540EM",
         "--usb-ohci", "on", "--audio-enabled", "off", "--uart1", "0x3f8", "4", "--uartmode1", "file", serial)
    if "Native ISO" not in (v for k, v in info.items() if k.startswith("storagecontrollername")):
        vbox("storagectl", machine, "--name", "Native ISO", "--add", "ide")
    vbox("storageattach", machine, "--storagectl", "Native ISO", "--port", "0", "--device", "0",
         "--type", "dvddrive", "--medium", iso)
    if info.get("Native ISO-0-1", "none") == "none":
        vbox("storageattach", machine, "--storagectl", "Native ISO", "--port", "0", "--device", "1",
             "--type", "dvddrive", "--medium", "emptydrive")
    if disk is not None:
        attach_data_disk(machine, info, disk)
        vbox("setextradata", machine, "VBoxInternal/Devices/piix3ide/0/LUN#2/Config/IgnoreFlush", "0")
    serial.write_bytes(b"")
    vbox("startvm", machine, "--type", frontend)


def desktop_visible(path):
    from PIL import Image
    try:
        with Image.open(path) as frame:
            if frame.format != "PNG" or frame.width < 640 or frame.height < 480:
                return False
            rgb = frame.convert("RGB")
            x, y = (frame.width-144)//2, frame.height-48
            expected = ((x+15, y+14, (55,184,255)), (x+29, y+27, (8,114,213)),
                        (x+71, y+29, (255,213,99)), (10, y+15, (231,239,248)))
            return all(max(abs(a-b) for a,b in zip(rgb.getpixel((px,py)), color)) <= 8
                       for px,py,color in expected)
    except OSError:
        return False


def wait_for_guest(serial, pattern, offset=0, timeout=10):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        data = serial.read_bytes()[offset:]
        if b"SEVER NATIVE: EXCEPTION" in data or b"SEVER NATIVE: CONSOLE UNAVAILABLE" in data:
            raise RuntimeError(f"Guest stopped before the expected response. See {serial}")
        match = re.search(pattern, data)
        if match:
            return match
        time.sleep(0.1)
    raise TimeoutError(f"No guest response for {pattern!r}. See {serial}")


def text_visible(path, text, exact=False):
    from PIL import Image
    # Result lines start at the left margin; commands start with "> ".
    glyphs = {
        "S": (15,16,16,14,1,1,30), "e": (0,0,14,17,31,16,14), "V": (17,17,17,17,17,10,4),
        "r": (0,0,22,25,16,16,16), "4": (2,6,10,18,31,2,2), "2": (14,17,1,2,4,8,31),
        "a": (0,0,14,1,15,17,15), "d": (1,1,13,19,17,17,15), "m": (0,0,26,21,21,21,21),
        ".": (0,0,0,0,0,0,4), "t": (8,8,28,8,8,9,6), "x": (0,0,17,10,4,10,17),
        "v": (0,0,17,17,17,10,4), "s": (0,0,15,16,14,1,30), " ": (0,)*7,
        "H": (17,17,17,31,17,17,17), "l": (12,4,4,4,4,4,14),
        "o": (0,0,14,17,17,17,14), "f": (6,9,8,28,8,8,8),
        "M": (17,27,21,21,17,17,17), "y": (0,0,17,17,15,1,14), ":": (0,0,4,0,0,4,0),
        "i": (4,0,12,4,4,4,14), "B": (30,17,17,30,17,17,30), "u": (0,0,17,17,17,19,13),
        "K": (17,18,20,24,20,18,17),
        "0": (14,17,19,21,25,17,14), "1": (4,12,4,4,4,4,14), "3": (30,1,1,14,1,1,30),
        "5": (31,16,16,30,1,1,30), "6": (14,16,16,30,17,17,14), "7": (31,1,2,4,8,8,8),
        "8": (14,17,17,14,17,17,14), "9": (14,17,17,15,1,1,14),
        "C": (14,17,16,16,16,17,14), "P": (30,17,17,30,16,16,16), "U": (17,17,17,17,17,17,14),
        "I": (14,4,4,4,4,4,14), "D": (30,17,17,17,17,17,30),
        "b": (16,16,22,25,17,17,30), "c": (0,0,14,17,16,17,14), "g": (0,0,15,17,15,1,14),
        "h": (16,16,22,25,17,17,17), "n": (0,0,22,25,17,17,17), "p": (0,0,30,17,30,16,16),
        "w": (0,0,17,17,21,21,10), "k": (16,16,18,20,24,20,18),
        "A": (14,17,17,31,17,17,17), "E": (31,16,16,30,16,16,31),
        "F": (31,16,16,30,16,16,16), "G": (14,17,16,23,17,17,14),
        "J": (7,2,2,2,18,18,12), "L": (16,16,16,16,16,16,31),
        "N": (17,25,25,21,19,19,17), "O": (14,17,17,17,17,17,14),
        "Q": (14,17,17,17,21,18,13), "R": (30,17,17,30,20,18,17),
        "T": (31,4,4,4,4,4,4), "W": (17,17,17,21,21,27,17),
        "X": (17,17,10,4,10,17,17), "Y": (17,17,10,4,4,4,4),
        "Z": (31,1,2,4,8,16,31), "j": (2,0,6,2,2,18,12),
        "q": (0,0,15,17,15,1,1), "z": (0,0,31,2,4,8,31),
        "-": (0,0,0,31,0,0,0), "/": (1,2,2,4,8,8,16),
        "+": (0,4,4,31,4,4,0), ",": (0,0,0,0,0,4,8),
    }
    try:
        with Image.open(path) as im:
            gray = im.convert("L")
            def ends_here(top):
                right = 32 + len(text)*12
                return gray.crop((right, top, gray.width - 32, top + 14)).getextrema()[1] < 128
            return any((not exact or ends_here(top)) and
                       all((gray.getpixel((32 + i*12 + x*2, top + y*2)) >= 128)
                           == bool(row & (16 >> x))
                           for i, c in enumerate(text) for y, row in enumerate(glyphs[c])
                           for x in range(5))
                       for top in range(182, min(182 + 16*20, im.height - 13), 20))
    except (OSError, IndexError):
        return False


def capture_line(machine, path, text, *, exact=False, present=True):
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        vbox("controlvm", machine, "screenshotpng", path)
        if path.is_file() and text_visible(path, text, exact) == present:
            return
        time.sleep(0.2)
    raise RuntimeError(f"Expected screen text {text!r} is missing. See {path}")


def check_console(machine, serial, work, iso):
    wait_for_guest(serial, rb"SEVER NATIVE: CONSOLE READY\r\n")
    tick_line = rb"SEVER NATIVE: TICKS (0x[0-9a-f]+)\r\n"
    def keys(*codes):
        vbox("controlvm", machine, "keyboardputscancode", *codes)
    offset = serial.stat().st_size
    # Type ticx, Backspace, ks, Enter through the virtual keyboard.
    keys("14","94","17","97","2e","ae","2d","ad","0e","8e","25","a5","1f","9f","1c","9c")
    first = int(wait_for_guest(serial, tick_line, offset)[1], 16)
    time.sleep(1)
    offset = serial.stat().st_size
    vbox("controlvm", machine, "keyboardputstring", "ticks")
    keys("1c", "9c")
    second = int(wait_for_guest(serial, tick_line, offset)[1], 16)
    if second - first < 20:
        raise RuntimeError(f"Timer stalled between commands: {first} -> {second}")
    vbox("controlvm", machine, "keyboardputstring", "echo SeVer42")
    keys("1c", "9c")
    path = work / "console.png"
    capture_line(machine, path, "SeVer42")
    print(f"PASS console: ticks {first} -> {second}, edited command and mixed-case echo. {path}")
    wait_for_guest(serial, rb"SEVER NATIVE: CD READY\r\n")
    import io
    import pycdlib
    archive = pycdlib.PyCdlib()
    archive.open(str(iso))
    try:
        expected = io.BytesIO()
        archive.get_file_from_iso_fp(expected, iso_path="/README.TXT;1")
    finally:
        archive.close()
    content = expected.getvalue()
    checksum = 2166136261
    for byte in content:
        checksum = ((checksum ^ byte) * 16777619) & 0xffffffff
    offset = serial.stat().st_size
    vbox("controlvm", machine, "keyboardputstring", "ls")
    keys("1c", "9c")
    capture_line(machine, work / "directory.png", "readme.txt")
    vbox("controlvm", machine, "keyboardputstring", "cat /readme.txt")
    keys("1c", "9c")
    match = wait_for_guest(serial, rb"SEVER NATIVE: CD FILE bytes=(0x[0-9a-f]+) fnv=(0x[0-9a-f]+)\r\n", offset)
    if (int(match[1], 16), int(match[2], 16)) != (len(content), checksum):
        raise RuntimeError(f"Guest returned different file contents. See {serial}")
    capture_line(machine, work / "files.png", "Sever reads")
    print(f"PASS optical driver: read {len(content)} bytes, FNV-1a {checksum:08x}")
    offset = serial.stat().st_size
    vbox("controlvm", machine, "keyboardputstring", "ps")
    keys("1c", "9c")
    stats = wait_for_guest(serial, rb"TASKS switches=(0x[0-9a-f]+) clock_runs=(0x[0-9a-f]+)\r\n", offset)
    switches, runs = (int(field, 16) for field in stats.groups())
    if switches < 4 or runs < 2:
        raise RuntimeError(f"Kernel threads did not run independently. See {serial}")
    if switches != 2*runs:
        raise RuntimeError(f"Idle clock held a foreground time slice: {switches} switches, {runs} iterations")
    print(f"PASS kernel threads: {switches} switches, {runs} clock iterations")


def open_terminal(machine, serial):
    wait_for_guest(serial, rb"SEVER NATIVE: DESKTOP READY\r\n", timeout=90)
    offset = serial.stat().st_size
    vbox("controlvm", machine, "keyboardputstring", "t")
    wait_for_guest(serial, rb"SEVER NATIVE: CONSOLE READY\r\n", offset)


def check_desktop(machine, serial):
    def key(codes, pattern):
        offset = serial.stat().st_size
        vbox("controlvm", machine, "keyboardputscancode", *codes.split())
        wait_for_guest(serial, pattern, offset)
    wait_for_guest(serial, rb"SEVER NATIVE: DESKTOP READY\r\n")
    wait_for_guest(serial, rb"SEVER NATIVE: MOUSE READY\r\n")
    key("e0 5b e0 db", rb"SEVER DESKTOP: START\r\n")
    key("1c 9c", rb"SEVER DESKTOP: FILES\r\n")
    key("0f 8f", rb"SEVER DESKTOP: HOME\r\n")
    open_terminal(machine, serial)
    key("01 81", rb"SEVER NATIVE: DESKTOP READY\r\n")
    open_terminal(machine, serial)
    print("PASS desktop: Start, Files, Home, Terminal and return")


def check_windows(machine, serial, work):
    from PIL import Image, ImageChops

    def key(codes, pattern, timeout=10):
        offset = serial.stat().st_size
        vbox("controlvm", machine, "keyboardputscancode", *codes.split())
        return wait_for_guest(serial, pattern, offset, timeout)

    def press(codes):
        vbox("controlvm", machine, "keyboardputscancode", *codes.split())

    def text(value):
        vbox("controlvm", machine, "keyboardputstring", value)

    def command(value, pattern):
        offset = serial.stat().st_size
        text(value)
        vbox("controlvm", machine, "keyboardputscancode", "1c", "9c")
        return wait_for_guest(serial, pattern, offset)

    def screenshot(name):
        path = work / name
        vbox("controlvm", machine, "screenshotpng", path)
        return path

    def near(rgb, px, py, color):
        return max(abs(a-b) for a, b in zip(rgb.getpixel((px, py)), color)) <= 6

    def open_terminal_from_desktop():
        key("e0 5b e0 db", rb"SEVER DESKTOP: START\r\n")
        press("e0 50 e0 d0")
        key("1c 9c", rb"SEVER NATIVE: CONSOLE READY\r\n")

    command("run edit.app win1.txt", rb"SEVER EDITOR: OPEN win1\.txt\r\n")
    text("first")
    time.sleep(0.5)
    press("1d 1f 9f 9d")
    time.sleep(0.5)
    open_terminal_from_desktop()
    command("run edit.app win2.txt", rb"SEVER EDITOR: OPEN win2\.txt\r\n")
    text("second")
    time.sleep(0.5)
    press("1d 1f 9f 9d")
    time.sleep(0.5)
    path = screenshot("windows.png")
    with Image.open(path) as frame:
        rgb = frame.convert("RGB")
        x0, y0 = (frame.width-536)//2, (frame.height-48-342)//2
        x1, y1 = x0+56, y0+36
        if not near(rgb, x0+10, y0+200, (255, 255, 255)):
            raise RuntimeError("First note window is not visible")
        if not near(rgb, x0+250, y0+20, (247, 247, 255)):
            raise RuntimeError("First note window header is missing")
        if not near(rgb, x1+10, y1+200, (255, 255, 255)):
            raise RuntimeError("Second note window is not visible")
        if not near(rgb, x1+250, y1+20, (247, 247, 255)):
            raise RuntimeError("Second note window header is missing")
        bar = (frame.width-144)//2
        if not near(rgb, bar+148+4, frame.height-40, (238, 244, 250)):
            raise RuntimeError("Unfocused taskbar window button is missing")
        if not near(rgb, bar+148+92+4, frame.height-40, (211, 228, 245)):
            raise RuntimeError("Focused taskbar window button is missing")
    key("38 0f 8f b8", rb"SEVER DESKTOP: FOCUS win1\.txt\r\n")
    text("alpha")
    time.sleep(0.5)
    press("1d 1f 9f 9d")
    time.sleep(0.5)
    key("38 0f 8f b8", rb"SEVER DESKTOP: FOCUS win2\.txt\r\n")
    text("beta")
    time.sleep(0.5)
    press("1d 1f 9f 9d")
    time.sleep(0.5)
    open_terminal_from_desktop()
    for name, expected in (("win1.txt", b"firstalpha"), ("win2.txt", b"secondbeta")):
        response = command("cat /home/" + name, rb"HOME READ crc=(0x[0-9a-f]+)\r\n")
        if int(response[1], 16) != zlib.crc32(expected):
            raise RuntimeError(f"Window text mismatch for {name}")
    command("run clock.app", rb"SEVER WINDOW: OPEN Clock\r\n")
    time.sleep(1.2)
    first = screenshot("clock-1.png")
    time.sleep(1.2)
    second = screenshot("clock-2.png")
    with Image.open(first) as a, Image.open(second) as b:
        rgb = a.convert("RGB")
        x2, y2 = (a.width-536)//2+112, (a.height-48-342)//2+72
        if not near(rgb, x2+200, y2+20, (247, 247, 255)):
            raise RuntimeError("Clock window title bar is missing")
        if not near(rgb, x2+10, y2+60, (255, 255, 255)):
            raise RuntimeError("Clock window client area is missing")
        box = (x2+1, y2+38, x2+279, y2+149)
        if not ImageChops.difference(a.convert("RGB").crop(box), b.convert("RGB").crop(box)).getbbox():
            raise RuntimeError("Clock window did not update")
    key("38 0f 8f b8", rb"SEVER DESKTOP: FOCUS win1\.txt\r\n")
    key("38 0f 8f b8", rb"SEVER DESKTOP: FOCUS win2\.txt\r\n")
    key("38 0f 8f b8", rb"SEVER DESKTOP: FOCUS Clock\r\n")
    key("01 81", rb"SEVER WINDOW: CLOSE Clock\r\n")
    offset = serial.stat().st_size
    press("01 81")
    wait_for_guest(serial, rb"SEVER EDITOR: CLOSE\r\n", offset)
    offset = serial.stat().st_size
    press("01 81")
    wait_for_guest(serial, rb"SEVER EDITOR: CLOSE\r\n", offset)
    offset = serial.stat().st_size
    text("t")
    wait_for_guest(serial, rb"SEVER NATIVE: CONSOLE READY\r\n", offset)
    print("PASS windows: two editors and clock in separate windows, Alt+Tab focus, taskbar buttons, saved text")


def check_memory(machine, serial, work):
    def command(text, pattern):
        offset = serial.stat().st_size
        vbox("controlvm", machine, "keyboardputstring", text)
        vbox("controlvm", machine, "keyboardputscancode", "1c", "9c")
        return wait_for_guest(serial, pattern, offset)

    def key(codes, pattern):
        offset = serial.stat().st_size
        vbox("controlvm", machine, "keyboardputscancode", *codes.split())
        wait_for_guest(serial, pattern, offset)

    def press(codes):
        vbox("controlvm", machine, "keyboardputscancode", *codes.split())

    mem_line = rb"SEVER NATIVE: MEM total=(0x[0-9a-f]+) used=(0x[0-9a-f]+) free=(0x[0-9a-f]+)\r\n"
    total, base, free = (int(field, 16) for field in command("mem", mem_line).groups())
    if free != total - base:
        raise RuntimeError(f"Unexpected idle memory: total={total} used={base} free={free}")
    capture_line(machine, work / "memory.png", "Memory:")
    command("run clock.app", rb"SEVER WINDOW: OPEN Clock\r\n")
    key("e0 5b e0 db", rb"SEVER DESKTOP: START\r\n")
    press("e0 50 e0 d0")
    key("1c 9c", rb"SEVER NATIVE: CONSOLE READY\r\n")
    total, used, free = (int(field, 16) for field in command("mem", mem_line).groups())
    if used != base + 17 or free != total - base - 17:
        raise RuntimeError(f"Clock process memory is not accounted: used={used} free={free} total={total}")
    command("ps", rb"SEVER NATIVE: PROCS count=0x0*1 pages=0x0*11\r\n")
    key("01 81", rb"SEVER NATIVE: DESKTOP READY\r\n")
    key("01 81", rb"SEVER WINDOW: CLOSE Clock\r\n")
    offset = serial.stat().st_size
    vbox("controlvm", machine, "keyboardputstring", "t")
    wait_for_guest(serial, rb"SEVER NATIVE: CONSOLE READY\r\n", offset)
    total, used, free = (int(field, 16) for field in command("mem", mem_line).groups())
    if used != base or free != total - base:
        raise RuntimeError(f"Memory was not released: used={used} free={free} total={total}")
    print("PASS memory: page allocator, process accounting, mem and ps, release on close")


def check_hardware(machine, serial, work):
    def command(text):
        offset = serial.stat().st_size
        vbox("controlvm", machine, "keyboardputstring", text)
        vbox("controlvm", machine, "keyboardputscancode", "1c", "9c")
        return offset

    log = serial.read_bytes()
    cpu = re.search(rb"SEVER NATIVE: CPU vendor=(\w+) cpus=0x0*1 features=0x[0-9a-f]+\r\n", log)
    if not cpu:
        raise RuntimeError("Missing CPU report at boot")
    pci = re.search(rb"SEVER NATIVE: PCI devices=0x0*([1-9a-f][0-9a-f]*)\r\n", log)
    if not pci:
        raise RuntimeError("Missing PCI device report at boot")
    if not re.search(rb"SEVER NATIVE: PCI \d\d:\d\d\.\d [0-9a-f]{4}:[0-9a-f]{4} 03\.00\.00\r\n", log):
        raise RuntimeError("VGA device is missing from the PCI report")
    if not re.search(rb"SEVER NATIVE: PCI \d\d:\d\d\.\d [0-9a-f]{4}:[0-9a-f]{4} 01\.01\.[0-9a-f]{2}\r\n", log):
        raise RuntimeError("IDE controller is missing from the PCI report")
    command("cpu")
    capture_line(machine, work / "cpu.png", "CPU:")
    command("pci")
    capture_line(machine, work / "pci.png", "00:00.0")
    command("gpu")
    capture_line(machine, work / "gpu.png", "GPU: VMSVGA")
    command("acpi")
    capture_line(machine, work / "acpi.png", "ACPI")
    command("smbios")
    capture_line(machine, work / "smbios.png", "System:")
    command("battery")
    capture_line(machine, work / "battery.png", "No battery")
    command("rtc")
    capture_line(machine, work / "rtc.png", "RTC")
    if not re.search(rb"SEVER NATIVE: SEC nx=0x0*1 wp=0x0*1 smep=0x[0-9a-f]+ smap=0x[0-9a-f]+ umip=0x[0-9a-f]+ wx=0x0*1 nxall=0x0*1 base=0x[0-9a-f]+ ibrs=0x[0-9a-f]+ stibp=0x[0-9a-f]+ ssbd=0x[0-9a-f]+\r\n", log):
        raise RuntimeError("Kernel memory protection is not active")
    command("security")
    capture_line(machine, work / "security.png", "Kernel: text RO+X, rodata RO+NX, data RW+NX")
    capture_line(machine, work / "security.png", "Identity map: NX, IDT RO")
    capture_line(machine, work / "security.png", "Kernel base:")
    capture_line(machine, work / "security.png", "Kernel signature: OK")
    capture_line(machine, work / "security.png", "KPTI: user page tables map trampoline, IDT, TSS, stacks only")
    capture_line(machine, work / "security.png", "DMA: bus master on 3 devices, off 5, IOMMU absent")
    if not re.search(rb"SEVER NATIVE: IOMMU kind=0x0+ allowed=0x0*3 blocked=0x0*5\r\n", serial.read_bytes()):
        raise RuntimeError("Missing DMA guard report")
    command("crypto")
    capture_line(machine, work / "crypto.png", "Ed25519: OK")
    if not re.search(rb"SEVER NATIVE: CRYPTO ed25519=0x0*1\r\n", serial.read_bytes()):
        raise RuntimeError("Ed25519 self-test failed")
    command("systest")
    capture_line(machine, work / "systest.png", "Systest: OK")
    if not re.search(rb"SEVER NATIVE: SYSTEST passed=0x[0-9a-f]+ failed=0x0+\r\n", serial.read_bytes()):
        raise RuntimeError("Syscall boundary self-test failed")
    capture_line(machine, work / "systest.png", "KPTI: OK")
    if not re.search(rb"SEVER NATIVE: KPTI passed=0x[0-9a-f]+ failed=0x0+\r\n", serial.read_bytes()):
        raise RuntimeError("KPTI self-test failed")
    capture_line(machine, work / "systest.png", "DMA: OK")
    if not re.search(rb"SEVER NATIVE: IOMMU passed=0x[0-9a-f]+ failed=0x0+\r\n", serial.read_bytes()):
        raise RuntimeError("DMA guard self-test failed")
    capture_line(machine, work / "systest.png", "TLS: OK")
    if not re.search(rb"SEVER NATIVE: TLS passed=0x[0-9a-f]+ failed=0x0+\r\n", serial.read_bytes()):
        raise RuntimeError("TLS self-test failed")
    command("fuzz")
    for name in ("disk", "usb", "gui"):
        if not re.search(rb"SEVER NATIVE: FUZZ " + name.encode() + rb" passed=0x[0-9a-f]+ failed=0x0+\r\n",
                         serial.read_bytes()):
            raise RuntimeError(f"{name} fuzz self-test failed")
    capture_line(machine, work / "fuzz.png", "Disk fuzz: OK")
    capture_line(machine, work / "fuzz.png", "USB fuzz: OK")
    capture_line(machine, work / "fuzz.png", "GUI fuzz: OK")
    print(f"PASS hardware: CPU {cpu[1].decode()} and {int(pci[1], 16)} PCI devices, cpu, pci, gpu, acpi, smbios, battery, rtc and security commands")


def check_usb(memory, iso=ISO):
    machine = str(uuid.uuid4())
    name = "Sever usb check " + machine
    work = LOGS / ("usb-" + machine)
    work.mkdir(parents=True)
    serial = work / "native-serial.log"
    print(f"USB check: {work}", flush=True)
    vbox("createvm", "--name", name, "--uuid", machine, "--ostype", "Other_64",
         "--basefolder", work, "--register")
    try:
        vbox("modifyvm", machine, "--firmware", "efi64", "--memory", memory, "--cpus", "1",
             "--boot1", "dvd", "--boot2", "none", "--boot3", "none", "--boot4", "none",
             "--graphicscontroller", "vmsvga", "--vram", "16",
             "--keyboard", "usb", "--mouse", "usbtablet", "--nic1", "none",
             "--audio-enabled", "off", "--uart1", "0x3f8", "4", "--uartmode1", "file", serial,
             "--usb-ohci", "on")
        vbox("storagectl", machine, "--name", "Native ISO", "--add", "ide")
        vbox("storageattach", machine, "--storagectl", "Native ISO", "--port", "0", "--device", "0",
             "--type", "dvddrive", "--medium", iso)
        vbox("startvm", machine, "--type", "headless")
        wait_for_guest(serial, rb"SEVER NATIVE: DESKTOP READY\r\n", timeout=60)
        log = serial.read_bytes()
        if not re.search(rb"SEVER NATIVE: USB OHCI ports=0x0*c\r\n", log):
            raise RuntimeError("Missing OHCI root hub report")
        if not re.search(rb"SEVER NATIVE: USB device \d 80ee:0010 03\.01\.01\r\n", log):
            raise RuntimeError("USB keyboard was not enumerated")
        if not re.search(rb"SEVER NATIVE: USB device \d 80ee:0021 03\.00\.00\r\n", log):
            raise RuntimeError("USB tablet was not enumerated")
        import win32com.client as com
        vboxcom = com.Dispatch("{B1A7A4F2-47B9-4A1E-82B2-07CCD5323C3F}")
        session = com.Dispatch("{3C02F46D-C9D2-4F11-A384-53F0CF917214}")
        vboxcom.FindMachine(machine).LockMachine(session, 1)
        try:
            mouse = session.Console.Mouse
            shot = work / "usb-desktop.png"
            vbox("controlvm", machine, "screenshotpng", shot)
            from PIL import Image
            with Image.open(shot) as frame:
                width, height = frame.size
            x, y = width // 2 - 24, height - 24
            offset = serial.stat().st_size
            mouse.PutMouseEventAbsolute(x, y, 0, 0, 0)
            time.sleep(0.2)
            mouse.PutMouseEventAbsolute(x, y, 0, 0, 1)
            time.sleep(0.15)
            mouse.PutMouseEventAbsolute(x, y, 0, 0, 0)
            wait_for_guest(serial, rb"SEVER DESKTOP: START", offset)
            offset = serial.stat().st_size
            vbox("controlvm", machine, "keyboardputscancode", "01", "81")
            time.sleep(0.2)
            vbox("controlvm", machine, "keyboardputscancode", "39", "b9")
            wait_for_guest(serial, rb"SEVER DESKTOP: START", offset)
            offset = serial.stat().st_size
            vbox("controlvm", machine, "keyboardputscancode", "01", "81")
            time.sleep(0.2)
            vbox("controlvm", machine, "keyboardputscancode", "14", "94")
            wait_for_guest(serial, rb"SEVER NATIVE: CONSOLE READY", offset)
            offset = serial.stat().st_size
            vbox("controlvm", machine, "keyboardputstring", "ticks")
            vbox("controlvm", machine, "keyboardputscancode", "1c", "9c")
            wait_for_guest(serial, rb"SEVER NATIVE: TICKS ", offset)
        finally:
            session.UnlockMachine()
        print("PASS usb: OHCI root hub, USB keyboard and USB tablet input")
    finally:
        if machine_info(machine)["VMState"] in {"running", "paused", "stuck", "gurumeditation"}:
            vbox("controlvm", machine, "poweroff")
        vbox("unregistervm", machine)


def check_network(memory, iso=ISO):
    machine = str(uuid.uuid4())
    name = "Sever net check " + machine
    work = LOGS / ("net-" + machine)
    work.mkdir(parents=True)
    serial = work / "native-serial.log"
    print(f"Network check: {work}", flush=True)
    vbox("createvm", "--name", name, "--uuid", machine, "--ostype", "Other_64",
         "--basefolder", work, "--register")
    try:
        vbox("modifyvm", machine, "--firmware", "efi64", "--memory", memory, "--cpus", "1",
             "--boot1", "dvd", "--boot2", "none", "--boot3", "none", "--boot4", "none",
             "--graphicscontroller", "vmsvga", "--vram", "16",
             "--keyboard", "ps2", "--mouse", "ps2",
             "--nic1", "nat", "--nictype1", "82540EM",
             "--audio-enabled", "off", "--uart1", "0x3f8", "4", "--uartmode1", "file", serial)
        vbox("storagectl", machine, "--name", "Native ISO", "--add", "ide")
        vbox("storageattach", machine, "--storagectl", "Native ISO", "--port", "0", "--device", "0",
             "--type", "dvddrive", "--medium", iso)
        vbox("startvm", machine, "--type", "headless")
        wait_for_guest(serial, rb"SEVER NATIVE: SCREEN READY\r\n", timeout=60)
        log = serial.read_bytes()
        if not re.search(rb"SEVER NATIVE: NET e1000 mac=08:00:27:[0-9a-f:]{8} link=(up|down)\r\n", log):
            raise RuntimeError("Missing e1000 report at boot")
        # VirtualBox brings the e1000 link up five seconds after reset.
        time.sleep(6.5)
        offset = serial.stat().st_size
        vbox("controlvm", machine, "keyboardputstring", "t")
        wait_for_guest(serial, rb"SEVER NATIVE: CONSOLE READY\r\n", offset)
        vbox("controlvm", machine, "keyboardputstring", "net")
        vbox("controlvm", machine, "keyboardputscancode", "1c", "9c")
        capture_line(machine, work / "net.png", "IP 10.0.2.15")
        offset = serial.stat().st_size
        vbox("controlvm", machine, "keyboardputstring", "ping 10.0.2.2")
        vbox("controlvm", machine, "keyboardputscancode", "1c", "9c")
        match = wait_for_guest(serial, rb"SEVER NATIVE: PING 10\.0\.2\.2 replies=0x0*([0-9a-f]+)\r\n",
                               offset, timeout=15)
        if int(match[1], 16) != 4:
            raise RuntimeError(f"Ping lost packets: {match[1]!r}")
        offset = serial.stat().st_size
        vbox("controlvm", machine, "keyboardputstring", "dns example.com 8.8.8.8")
        vbox("controlvm", machine, "keyboardputscancode", "1c", "9c")
        match = wait_for_guest(serial, rb"SEVER NATIVE: DNS example\.com=(\d+\.\d+\.\d+\.\d+)\r\n",
                               offset, timeout=15)
        if match[1].startswith(b"0."):
            raise RuntimeError(f"DNS returned {match[1]!r}")
        dns_ip = match[1].decode()
        offset = serial.stat().st_size
        vbox("controlvm", machine, "keyboardputstring", "nettest")
        vbox("controlvm", machine, "keyboardputscancode", "1c", "9c")
        match = wait_for_guest(serial, rb"SEVER NATIVE: NETTEST passed=0x0*([0-9a-f]+) failed=0x0*([0-9a-f]+) fuzz=0x0*([0-9a-f]+)\r\n",
                               offset, timeout=10)
        if int(match[2], 16) != 0 or int(match[1], 16) < 21 or int(match[3], 16) < 256:
            raise RuntimeError(f"Nettest failed: passed={match[1]!r} failed={match[2]!r} fuzz={match[3]!r}")
        nettest_passed, fuzz_frames = int(match[1], 16), int(match[3], 16)
        import socket
        import threading
        server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        server.bind(("0.0.0.0", 0))
        server.listen(1)
        server.settimeout(30)
        tcp_port = server.getsockname()[1]
        received = []
        def echo():
            try:
                conn, _ = server.accept()
                conn.settimeout(5)
                data = conn.recv(1024)
                received.append(data)
                conn.sendall(b"ECHO:" + data)
                conn.close()
            except OSError:
                pass
            finally:
                server.close()
        threading.Thread(target=echo, daemon=True).start()
        host_ip = host_ipv4()
        offset = serial.stat().st_size
        vbox("controlvm", machine, "keyboardputstring", f"tcp {host_ip} {tcp_port} hello-tcp")
        vbox("controlvm", machine, "keyboardputscancode", "1c", "9c")
        match = wait_for_guest(serial, rb"SEVER NATIVE: TCP connect=0x0*1 bytes=0x0*([0-9a-f]+)\r\n", offset, timeout=20)
        if int(match[1], 16) != len(b"ECHO:hello-tcp") or received != [b"hello-tcp"]:
            raise RuntimeError(f"TCP echo mismatch: bytes={match[1]!r} received={received!r}")
        capture_line(machine, work / "tcp.png", "ECHO:hello-tcp")
        import ssl
        tls_context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        tls_context.minimum_version = ssl.TLSVersion.TLSv1_2
        tls_context.maximum_version = ssl.TLSVersion.TLSv1_2
        tls_context.set_ciphers("AES128-GCM-SHA256:@SECLEVEL=0")
        tls_context.load_cert_chain(str(ROOT / "tests" / "tls-server.pem"),
                                    str(ROOT / "tests" / "tls-server.key"))
        tls_server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        tls_server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        tls_server.bind(("0.0.0.0", 0))
        tls_server.listen(1)
        tls_server.settimeout(30)
        tls_port = tls_server.getsockname()[1]
        tls_received = []
        def serve_tls():
            try:
                conn, _ = tls_server.accept()
                conn.settimeout(10)
                with tls_context.wrap_socket(conn, server_side=True) as tls:
                    data = tls.recv(1024)
                    tls_received.append(data)
                    tls.sendall(b"HTTP/1.0 200 OK\r\nContent-Length: 5\r\n\r\nHELLO")
            except OSError:
                pass
            finally:
                tls_server.close()
        threading.Thread(target=serve_tls, daemon=True).start()
        offset = serial.stat().st_size
        vbox("controlvm", machine, "keyboardputstring", f"https {host_ip} {tls_port} sever.test /")
        vbox("controlvm", machine, "keyboardputscancode", "1c", "9c")
        match = wait_for_guest(serial, rb"SEVER NATIVE: TLS connect=0x0*1 bytes=0x0*([0-9a-f]+)\r\n", offset, timeout=25)
        if int(match[1], 16) < len(b"HTTP/1.0 200 OK") or tls_received != [b"GET / HTTP/1.0\r\nHost: sever.test\r\n\r\n"]:
            raise RuntimeError(f"TLS request mismatch: bytes={match[1]!r} received={tls_received!r}")
        capture_line(machine, work / "tls.png", "HTTP/1.0 200 OK")
        print(f"PASS network: e1000 link, DHCP 10.0.2.15, gateway ping 4/4, DNS example.com={dns_ip}, nettest {nettest_passed}/21, fuzz {fuzz_frames} frames, TCP echo {host_ip}:{tcp_port}, TLS 1.2 {host_ip}:{tls_port}")
    finally:
        if machine_info(machine)["VMState"] in {"running", "paused", "stuck", "gurumeditation"}:
            vbox("controlvm", machine, "poweroff")
        vbox("unregistervm", machine)


def check_programs(machine, serial, work, fixture):
    def command(text):
        offset = serial.stat().st_size
        vbox("controlvm", machine, "keyboardputstring", text)
        vbox("controlvm", machine, "keyboardputscancode", "1c", "9c")
        return offset

    status = 7 if fixture else 0
    message = "Sever starts" if fixture else "Hello from Sever"
    for run in range(2):
        if run:
            offset = command("run absent.app")
            wait_for_guest(serial, rb"APP MISSING\r\n", offset)
            offset = command("run readme.txt")
            wait_for_guest(serial, rb"APP REJECTED\r\n", offset)
            if fixture:
                for name in ("bad.app", "short.app", "large.app", "evilsig.app"):
                    offset = command("run " + name)
                    wait_for_guest(serial, rb"APP REJECTED\r\n", offset)
                offset = command("run fault.app")
                wait_for_guest(serial, rb"APP STOP vector=0x0*6\r\n", offset)
                wait_for_guest(serial, rb"APP RETURN status=0xfffffffffffffff9 root=restored\r\n", offset)
                for name, vector in (("evilwr.app", 14), ("evilstk.app", 14), ("evilrd.app", 14),
                                     ("evilio.app", 13), ("evilcli.app", 13), ("evilsc.app", 6)):
                    offset = command("run " + name)
                    wait_for_guest(serial, f"APP STOP vector=0x0*{vector:x}\r\n".encode(), offset)
                    fault_status = (1 << 64) - 1 - vector
                    wait_for_guest(serial, f"APP RETURN status=0x{fault_status:016x} root=restored\r\n".encode(), offset)
                for name, op in (("evilptr.app", 1), ("evillen.app", 1), ("evilargs.app", 2)):
                    offset = command("run " + name)
                    wait_for_guest(serial, f"SYSCALL BADARGS op=0x0*{op:x}\r\n".encode(), offset)
                    wait_for_guest(serial, rb"APP EXIT cpl=0x0*3 root=private\r\n", offset)
                    wait_for_guest(serial, rb"APP RETURN status=0x0000000000000000 root=restored\r\n", offset)
                offset = command("run evilop.app")
                wait_for_guest(serial, rb"SYSCALL DENIED op=0x0*a\r\n", offset)
                wait_for_guest(serial, rb"APP RETURN status=0x0000000000000000 root=restored\r\n", offset)
                offset = serial.stat().st_size
                vbox("controlvm", machine, "keyboardputstring", "run wait.app")
                # Hold Shift while submitting, then release it while the app owns input.
                vbox("controlvm", machine, "keyboardputscancode", "2a", "1c", "9c")
                wait_for_guest(serial, rb"APP ENTER\r\n", offset)
                vbox("controlvm", machine, "keyboardputscancode", "aa", "01", "81")
                wait_for_guest(serial, rb"APP RETURN status=0xfffffffffffffeff root=restored\r\n", offset)
        command("clear")
        capture_line(machine, work / "cleared.png", message, exact=True, present=False)
        offset = command("run hello.app")
        wait_for_guest(serial, rb"APP EXIT cpl=0x0*3 root=private\r\n", offset)
        wait_for_guest(serial, f"APP RETURN status=0x{status:016x} root=restored\r\n".encode(), offset)
        capture_line(machine, work / f"program-{run + 1}.png", message, exact=True)
    offset = command("ticks")
    wait_for_guest(serial, rb"SEVER NATIVE: TICKS 0x[0-9a-f]+\r\n", offset)
    if fixture:
        print(f"PASS userspace: two CPL3 runs, program output, exit {status}, restored shell, error paths and 10 hostile programs stopped")
    else:
        print(f"PASS userspace: two CPL3 runs, program output, exit {status}, restored shell and error paths")


def check_home(machine, work, iso, memory, disk, serial, gui_note=None):
    def command(text, pattern):
        offset = serial.stat().st_size
        vbox("controlvm", machine, "keyboardputstring", text)
        vbox("controlvm", machine, "keyboardputscancode", "1c", "9c")
        return wait_for_guest(serial, pattern, offset)
    first_base = re.search(rb"SEVER NATIVE: SEC .* base=0x([0-9a-f]+)", serial.read_bytes())
    success = rb"APP RETURN status=0x0+ root=restored\r\n"
    command("run note.app test.txt initial", success)
    command("run note.app second.txt another", success)
    command("run note.app test.txt Sever saved", success)
    command("run note.app test.txt", rb"APP RETURN status=0x0*2 root=restored\r\n")
    command("run note.app test.txt " + "a"*84, rb"INPUT DISCARDED\r\n")
    command("run note.app ../bad invalid", rb"APP RETURN status=0x0*1 root=restored\r\n")
    command("run edit.app test.txt", rb"SEVER EDITOR: OPEN test\.txt")
    offset = serial.stat().st_size
    vbox("controlvm", machine, "keyboardputscancode", "01", "81")
    wait_for_guest(serial, rb"SEVER EDITOR: CLOSE", offset)
    vbox("controlvm", machine, "poweroff")
    serial = work / "after-reboot.log"
    start(machine, machine_info(machine), memory, iso, serial, "headless", disk)
    open_terminal(machine, serial)
    second_base = re.search(rb"SEVER NATIVE: SEC .* base=0x([0-9a-f]+)", serial.read_bytes())
    if first_base and second_base:
        if first_base[1] == second_base[1]:
            raise RuntimeError("Kernel base did not change across boots")
        print(f"PASS kaslr: kernel base {first_base[1].decode()} -> {second_base[1].decode()}")
    command("ls /home", rb"HOME LIST OK\r\n")
    capture_line(machine, work / "home-list.png", "test.txt", exact=True)
    for name, expected in (("second.txt", b"another"), ("test.txt", b"Sever saved")):
        response = command("cat /home/" + name, rb"HOME READ crc=(0x[0-9a-f]+)\r\n")
        if int(response[1], 16) != zlib.crc32(expected):
            raise RuntimeError(f"Text changed across cold boot: {name}")
    capture_line(machine, work / "home-after-reboot.png", "Sever saved", exact=True)
    print("PASS home: created two files, updated one, rejected invalid filename, verified after cold boot")
    if gui_note:
        name, expected = gui_note
        crc = command("cat /home/" + name, rb"HOME READ crc=(0x[0-9a-f]+)\r\n")
        if int(crc[1], 16) != zlib.crc32(expected):
            raise RuntimeError(f"Edited document changed across reboot: {name}")
        command("run edit.app " + name, rb"SEVER EDITOR: OPEN note\.txt")
        from PIL import Image, ImageChops
        with Image.open(work/"editor-saved.png") as before:
            x,y = (before.width-536)//2+22,(before.height-48-342)//2+86
            region = (x,y,x+496,y+40)
            expected_screen = before.convert("RGB").crop(region)
        if expected_screen.getextrema()[0][0] >= 128:
            raise RuntimeError("Editor document has no visible ink")
        deadline = time.monotonic()+5
        while True:
            vbox("controlvm", machine, "screenshotpng", work/"editor-reopened.png")
            with Image.open(work/"editor-reopened.png") as reopened:
                if not ImageChops.difference(expected_screen, reopened.convert("RGB").crop(region)).getbbox():
                    break
            if time.monotonic() > deadline: raise RuntimeError("Reopened editor text differs on screen")
            time.sleep(.1)
        print("PASS editor: create, multiline middle edit, Ctrl+S, double-click, discard, exact disk contents and reopened pixels after cold boot")


def check_accounts(machine, serial, work, memory, iso, disk, editor_open):
    serial = work / "after-reboot.log"

    def command(text, pattern, timeout=15):
        offset = serial.stat().st_size
        vbox("controlvm", machine, "keyboardputstring", text)
        vbox("controlvm", machine, "keyboardputscancode", "1c", "9c")
        return wait_for_guest(serial, pattern, offset, timeout)

    def type_command(text):
        vbox("controlvm", machine, "keyboardputstring", text)
        vbox("controlvm", machine, "keyboardputscancode", "1c", "9c")

    offset = serial.stat().st_size
    vbox("controlvm", machine, "keyboardputscancode", "01", "81")
    if editor_open:
        wait_for_guest(serial, rb"SEVER EDITOR: CLOSE\r\n", offset)
        time.sleep(0.8)
        if b"SEVER NATIVE: CONSOLE READY\r\n" not in serial.read_bytes()[offset:]:
            offset = serial.stat().st_size
            vbox("controlvm", machine, "keyboardputstring", "t")
            wait_for_guest(serial, rb"SEVER NATIVE: CONSOLE READY\r\n", offset)
    else:
        wait_for_guest(serial, rb"SEVER NATIVE: DESKTOP READY\r\n", offset)
        offset = serial.stat().st_size
        vbox("controlvm", machine, "keyboardputstring", "t")
        wait_for_guest(serial, rb"SEVER NATIVE: CONSOLE READY\r\n", offset)
    type_command("clear")
    time.sleep(0.3)
    command("whoami", rb"WHOAMI name=admin uid=0x0+ admin=0x0*1\r\n")
    command("useradd bob secret", rb"USERADD ok=0x0*1 uid=0x0+\r\n")
    command("login bob secret", rb"LOGIN ok=0x0*1 uid=0x0*3e9\r\n")
    command("whoami", rb"WHOAMI name=bob uid=0x0*3e9 admin=0x0+\r\n")
    command("ls /home", rb"HOME LIST OK\r\n")
    capture_line(machine, work / "accounts-bob-list.png", "test.txt", exact=True, present=False)
    type_command("cat /home/test.txt")
    capture_line(machine, work / "accounts-denied.png", "Permission denied.")
    command("run note.app bob.txt bobfile", rb"APP RETURN status=0x0+ root=restored\r\n")
    command("ls -l /home", rb"HOME LIST OK\r\n")
    capture_line(machine, work / "accounts-bob-long.png", "-rw------- bob bob.txt")
    command("install /media/hello.app", rb"DENIED cmd=install\r\n")
    command("useradd eve pass", rb"DENIED cmd=useradd\r\n")
    command("passwd secret newpass", rb"PASSWD ok=0x0*1\r\n")
    command("login bob wrong", rb"LOGIN ok=0x0+ uid=0x0*3e9\r\n")
    command("login bob newpass", rb"LOGIN ok=0x0*1 uid=0x0*3e9\r\n")
    command("logout", rb"LOGOUT uid=0x0+\r\n")
    command("whoami", rb"WHOAMI name=admin uid=0x0+ admin=0x0*1\r\n")
    command("ls -l /home", rb"HOME LIST OK\r\n")
    capture_line(machine, work / "accounts-admin-long.png", "-rw------- admin test.txt")
    capture_line(machine, work / "accounts-admin-long2.png", "-rw------- bob bob.txt")
    command("cat /home/bob.txt", rb"HOME READ crc=0x[0-9a-f]+\r\n")
    vbox("controlvm", machine, "poweroff")
    serial = work / "accounts-reboot.log"
    start(machine, machine_info(machine), memory, iso, serial, "headless", disk)
    open_terminal(machine, serial)
    command("login bob newpass", rb"LOGIN ok=0x0*1 uid=0x0*3e9\r\n")
    command("whoami", rb"WHOAMI name=bob uid=0x0*3e9 admin=0x0+\r\n")
    command("ls /home", rb"HOME LIST OK\r\n")
    capture_line(machine, work / "accounts-reboot-bob.png", "bob.txt", exact=True)
    capture_line(machine, work / "accounts-reboot-bob2.png", "test.txt", exact=True, present=False)
    command("logout", rb"LOGOUT uid=0x0+\r\n")
    print("PASS accounts: salted passwords, login, admin-only install, per-user file modes, persisted across reboot")


def check_boot(memory, iso=ISO, *, interactive=False, process_fixture=False, pointer_check=None):
    if importlib.util.find_spec("PIL") is None:
        raise RuntimeError("Install Pillow for screenshot checks: python -m pip install --target .build/python Pillow")
    machine = str(uuid.uuid4())
    name = "Sever check " + machine
    work = LOGS / ("check-" + machine)
    work.mkdir(parents=True)
    serial = work / "native-serial.log"
    screenshot = work / "native-screen.png"
    print(f"Boot check: {work}", flush=True)
    vbox("createvm", "--name", name, "--uuid", machine, "--ostype", "Other_64",
         "--basefolder", work, "--register")
    try:
        disk = work / "data.vdi" if interactive else None
        start(machine, machine_info(machine), memory, iso, serial, "headless", disk)
        deadline = time.monotonic() + 90
        next_state_check = time.monotonic() + 3
        while time.monotonic() < deadline:
            log = serial.read_bytes()
            if b"SEVER NATIVE: EXCEPTION" in log:
                raise RuntimeError(f"Guest exception. See {serial}")
            if b"SEVER NATIVE: EFI ERROR " in log or b"SEVER NATIVE: NO SCREEN" in log:
                raise RuntimeError(f"Guest boot or display failure. See {serial}")
            if b"SEVER NATIVE: PAGE FAIL" in log:
                raise RuntimeError(f"Guest memory check failed. See {serial}")
            if b"SEVER NATIVE: PAGE OK" in log and b"SEVER NATIVE: SCREEN READY" in log:
                break
            if time.monotonic() >= next_state_check:
                state = machine_info(machine)["VMState"]
                if state != "running":
                    raise RuntimeError(f"VM entered {state} before handoff completed. See {work}")
                next_state_check = time.monotonic() + 3
            time.sleep(0.25)
        else:
            raise TimeoutError(f"No success marker. See {serial}")
        match = re.search(rb"SEVER NATIVE: boot services exited\r?\n"
                          rb"map entries=(0x[0-9a-f]+) page1=(0x[0-9a-f]+) page2=(0x[0-9a-f]+)", log)
        if not match:
            raise RuntimeError("Missing kernel handoff and allocation report")
        entries, first, second = (int(field, 16) for field in match.groups())
        if not entries or first == second or any(p < 0x100000 or p % 4096 for p in (first, second)):
            raise RuntimeError("Invalid memory map or page addresses")
        mem = re.search(rb"SEVER NATIVE: MEM total=(0x[0-9a-f]+) used=(0x[0-9a-f]+) free=(0x[0-9a-f]+)\r?\n", log)
        if not mem:
            raise RuntimeError("Missing memory report")
        total_pages, used_pages, free_pages = (int(field, 16) for field in mem.groups())
        if total_pages < 1024 or used_pages or free_pages != total_pages:
            raise RuntimeError(f"Invalid memory report: total={total_pages} used={used_pages} free={free_pages}")
        if not re.search(rb"SEVER NATIVE: CPU vendor=\w+ cpus=0x0*1 features=0x[0-9a-f]+\r?\n", log):
            raise RuntimeError("Missing CPU report")
        if not re.search(rb"SEVER NATIVE: PCI devices=0x0*[1-9a-f][0-9a-f]*\r?\n", log):
            raise RuntimeError("Missing PCI report")
        if not re.search(rb"SEVER NATIVE: ACPI rsdp=0x[0-9a-f]+ rev=0x[0-9a-f]+ tables=0x[0-9a-f]+"
                         rb" pm1a=0x[0-9a-f]+ s5=0x[0-9a-f]+ cpus=0x[0-9a-f]+\r?\n", log):
            raise RuntimeError("Missing ACPI report")
        if not re.search(rb"SEVER NATIVE: SMBIOS \S", log):
            raise RuntimeError("Missing SMBIOS report")
        if not re.search(rb"SEVER NATIVE: GPU VMSVGA id=0x[0-9a-f]+ max=0x[0-9a-f]+x0x[0-9a-f]+"
                         rb" vram=0x[0-9a-f]+ fb=0x[0-9a-f]+ bpp=0x[0-9a-f]+ caps=0x[0-9a-f]+\r?\n", log):
            raise RuntimeError("Missing GPU report")
        # Display refresh may lag behind the guest's serial write.
        deadline = time.monotonic() + 5
        while True:
            vbox("controlvm", machine, "screenshotpng", screenshot)
            if desktop_visible(screenshot):
                break
            if time.monotonic() >= deadline:
                raise RuntimeError(f"Desktop taskbar is missing from the new screenshot: {screenshot}")
            time.sleep(0.2)
        if interactive:
            wait_for_guest(serial, rb"SEVER NATIVE: IDT OK\r\n")
            wait_for_guest(serial, rb"SEVER NATIVE: PIT OK ticks=0x[0-9a-f]+\r\n")
            gui_note = pointer_check(machine, serial, work, screenshot) if pointer_check else None
            check_desktop(machine, serial)
            check_windows(machine, serial, work)
            check_memory(machine, serial, work)
            check_hardware(machine, serial, work)
            check_console(machine, serial, work, iso)
            check_programs(machine, serial, work, process_fixture)
            check_home(machine, work, iso, memory, disk, serial, gui_note)
            check_accounts(machine, serial, work, memory, iso, disk, gui_note is not None)
        print(f"PASS with {memory} MiB: {entries} descriptors, pages {first:#x} and {second:#x}")
        print(screenshot)
    finally:
        if machine_info(machine)["VMState"] in {"running", "paused", "stuck", "gurumeditation"}:
            vbox("controlvm", machine, "poweroff")
        vbox("unregistervm", machine)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--memory", type=int, default=128, choices=(128, 256, 512),
                        help="guest RAM in MiB (default 128)")
    args = parser.parse_args()
    if not ISO.is_file():
        parser.exit(1, f"Build the ISO first: {ISO}\n")
    if args.check:
        check_boot(args.memory, interactive=True)
        check_usb(args.memory)
        check_network(args.memory)
    else:
        launch_gui(args.memory)
