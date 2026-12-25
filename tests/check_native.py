"""Regression checks for the independent x64 image. Run from the project root."""
import argparse
from contextlib import redirect_stdout
from itertools import count
import io
from pathlib import Path
import struct
import sys
import time
from statistics import median
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch
import uuid

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from build_native import BUILD, OUTPUT, compile_efi, compile_program, write_iso
from run_native import check_boot, check_usb, check_network, desktop_visible
import run_native
from PIL import Image, ImageChops
import pycdlib


def check_pointer(machine, serial, work, screenshot):
    """Drive VirtualBox's relative pointing device through the Windows host SDK."""
    import win32com.client as com
    with Image.open(screenshot) as frame:
        width, height = frame.size
    x, y = width//2, height//2
    vbox = com.Dispatch("{B1A7A4F2-47B9-4A1E-82B2-07CCD5323C3F}")
    session = com.Dispatch("{3C02F46D-C9D2-4F11-A384-53F0CF917214}")
    vbox.FindMachine(machine).LockMachine(session, 1)
    try:
        mouse = session.Console.Mouse
        keyboard = session.Console.Keyboard
        # Replay a burst of ignored desktop keys followed by Start. Measure from
        # submission to the guest consuming Start, including the host input path.
        def menu_latency(keys):
            elapsed = []
            for _ in range(5):
                offset = serial.stat().st_size
                start = time.perf_counter()
                keyboard.PutScancodes(tuple([0x2d, 0xad]*keys + [0x39, 0xb9]))
                deadline = start + 5
                while b"SEVER DESKTOP: START" not in serial.read_bytes()[offset:]:
                    if time.perf_counter() >= deadline:
                        raise AssertionError("Desktop failed to consume queued input")
                    time.sleep(.001)
                elapsed.append((time.perf_counter()-start)*1000)
                keyboard.PutScancodes((0x01, 0x81))
                time.sleep(.1)
            return median(elapsed)

        print(f"Desktop input to Start, median of 5: idle {menu_latency(0):.1f} ms, "
              f"after 6 unused keys {menu_latency(6):.1f} ms", flush=True)
        def move_to(tx, ty):
            nonlocal x, y
            while x != tx or y != ty:
                dx, dy = max(-75,min(75,tx-x)), max(-75,min(75,ty-y))
                mouse.PutMouseEvent(dx,dy,0,0,0)
                x, y = x+dx, y+dy
                time.sleep(.04)

        def click(tx, ty, expected, twice=False):
            move_to(tx, ty)
            offset = serial.stat().st_size
            for _ in range(2 if twice else 1):
                mouse.PutMouseEvent(0,0,0,0,1)
                time.sleep(.075)
                mouse.PutMouseEvent(0,0,0,0,0)
                time.sleep(.075)
            run_native.wait_for_guest(serial, expected, offset)

        def capture(name):
            path = work / name
            run_native.vbox("controlvm", machine, "screenshotpng", path)
            with Image.open(path) as frame:
                return frame.convert("RGB")

        # Compare the *entire* desktop, except the changing clock. Reconstruct
        # the clean background under the initial cursor from a second position.
        initial = capture("pointer-origin.png")
        cx, cy = x, y
        box = (cx,cy,cx+12,cy+17)
        move_to(cx+40, cy)
        clean = initial.copy()
        clean.paste(capture("pointer-away.png").crop(box), box)
        sprite = initial.crop(box)
        mask = ImageChops.difference(sprite, clean.crop(box)).convert("L").point(lambda p: 255 if p else 0)
        if not mask.getbbox():
            raise AssertionError("Missing cursor at the starting position")
        for tx, ty in [(cx+43,cy+2), (width-1,height-1), (0,0), (cx,cy)]:
            move_to(tx,ty)
            expected = clean.copy()
            expected.paste(sprite, (tx,ty), mask)
            frame = capture("pointer-moved.png")
            clock = (width-83,height-32,width-11,height-12)
            frame.paste(expected.crop(clock), clock)
            if ImageChops.difference(expected, frame).getbbox():
                raise AssertionError(f"Cursor left stale or misplaced pixels moving to {(tx, ty)}")
        print("PASS pointer pixels: overlapping positions, both screen corners and return", flush=True)
        click(width//2-48, height-25, rb"SEVER DESKTOP: START")
        run_native.vbox("controlvm", machine, "screenshotpng", work / "start-menu.png")
        click(width//2-82, height-130, rb"SEVER DESKTOP: FILES")
        explorer_frame = capture("explorer.png")
        bounds = ((width-536)//2,(height-48-342)//2)
        x0,y0 = bounds
        panel = (x0,y0,x0+536,y0+342)
        keyboard.PutScancodes((0xe0, 0x50, 0xe0, 0xd0))
        time.sleep(.1)
        change = ImageChops.difference(explorer_frame.crop(panel), capture("selection.png").crop(panel)).getbbox()
        if not change or change[0] < 172 or change[1] < 102 or change[2] > 521 or change[3] > 154:
            raise AssertionError(f"Unexpected selection damage inside Explorer: {change}")
        keyboard.PutScancodes((0xe0, 0x48, 0xe0, 0xc8))
        time.sleep(.1)
        if ImageChops.difference(explorer_frame.crop(panel), capture("selection-restored.png").crop(panel)).getbbox():
            raise AssertionError("Moving the selection back left stale explorer pixels")
        click((width-536)//2+84, (height-48-342)//2+165, rb"SEVER DESKTOP: HOME")
        click(x0+452,y0+76,rb"SEVER EDITOR: OPEN note\.txt")
        run_native.vbox("controlvm", machine, "keyboardputstring", "red")
        keyboard.PutScancodes((0x1c,0x9c))
        run_native.vbox("controlvm", machine, "keyboardputstring", "bue")
        keyboard.PutScancodes((0xe0,0x4b,0xe0,0xcb,0xe0,0x4b,0xe0,0xcb))
        run_native.vbox("controlvm", machine, "keyboardputstring", "l")
        keyboard.PutScancodes((0x1d,0x1f,0x9f,0x9d))
        click(x0+512,y0+22,rb"SEVER EDITOR: CLOSE")
        click(x0+226,y0+114,rb"SEVER EDITOR: OPEN note\.txt",twice=True)
        keyboard.PutScancodes((0xe0,0x48,0xe0,0xc8,0xe0,0x47,0xe0,0xc7))
        run_native.vbox("controlvm", machine, "keyboardputstring", "Big ")
        keyboard.PutScancodes((0xe0,0x50,0xe0,0xd0,0xe0,0x4f,0xe0,0xcf))
        move_to(x0+405,y0+20)
        mouse.PutMouseEvent(0,0,0,0,1)
        time.sleep(.08)
        mouse.PutMouseEvent(0,0,0,0,0)
        time.sleep(.1)
        capture("editor-saved.png")
        run_native.vbox("controlvm", machine, "keyboardputstring", "z")
        keyboard.PutScancodes((0x01,0x81))
        click(x0+460,y0+322,rb"SEVER EDITOR: CLOSE")
        click(width//2+48, height-24, rb"CONSOLE READY")
        offset = serial.stat().st_size
        run_native.vbox("controlvm", machine, "keyboardputstring", "run note.app note2.txt existing")
        keyboard.PutScancodes((0x1c,0x9c))
        run_native.wait_for_guest(serial, rb"APP RETURN status=0x0+ root=restored", offset)
        click(width-26, 21, rb"DESKTOP READY")
        # Home was already open before the terminal created note2.txt.
        click(x0+452,y0+76,rb"SEVER EDITOR: OPEN note3\.txt")
        offset = serial.stat().st_size
        keyboard.PutScancodes((0x1d,0x01,0x81,0x9d))
        run_native.wait_for_guest(serial, rb"APP RETURN status=0xfffffffffffffeff root=restored", offset)
        run_native.wait_for_guest(serial, rb"SEVER EDITOR: CLOSE", offset)
        click(63, 134, rb"CONSOLE READY", twice=True)
        click(width-26, 21, rb"DESKTOP READY")
    finally:
        session.UnlockMachine()
    print("PASS PS/2 mouse: taskbar, Start pin, folder, shortcut double-click and close")
    return ("note.txt", b"Big red\nblue")


class ImageTests(unittest.TestCase):
    def test_published_program_headers(self):
        iso = pycdlib.PyCdlib()
        iso.open(str(OUTPUT))
        try:
            for name in ("HELLO.APP", "NOTE.APP", "EDIT.APP", "CLOCK.APP"):
                with self.subTest(program=name):
                    stream = io.BytesIO()
                    iso.get_file_from_iso_fp(stream, iso_path="/" + name + ";1")
                    data = stream.getvalue()
                    self.assertEqual(struct.unpack_from("<8sII", data), (b"SEVERAPP", 1, len(data)-80))
                    self.assertTrue(0 < len(data)-80 <= 4096)
        finally:
            iso.close()

    def test_published_fat_metadata(self):
        iso = pycdlib.PyCdlib()
        iso.open(str(OUTPUT))
        try:
            data = io.BytesIO()
            iso.get_file_from_iso_fp(data, iso_path="/ESP.IMG;1")
        finally:
            iso.close()
        esp = data.getvalue()
        root = esp[19*512:33*512]
        labels = [root[i:i+11] for i in range(0, len(root), 32) if root[i+11] == 8]
        self.assertEqual(labels, [esp[43:54]])
        for sector, index in [(19, 0), (33, 0), (33, 1), (33, 2), (35, 0), (35, 1), (35, 2)]:
            stamp, = struct.unpack_from("<H", esp, 512*sector + 32*index + 24)
            self.assertIn((stamp >> 5) & 15, range(1, 13))
            self.assertIn(stamp & 31, range(1, 32))

    def test_missing_incomplete_and_blank_screens(self):
        with TemporaryDirectory() as directory:
            path = Path(directory) / "screen.png"
            self.assertFalse(desktop_visible(path))
            path.write_bytes(b"\x89PNG\r\n")
            self.assertFalse(desktop_visible(path))
            Image.new("RGB", (1024, 768)).save(path)
            self.assertFalse(desktop_visible(path))

    def test_good_serial_without_new_screenshot_fails(self):
        report = (b"SEVER NATIVE: boot services exited\r\n"
                  b"map entries=0x64 page1=0x100000 page2=0x101000\r\n"
                  b"SEVER NATIVE: MEM total=0x7f00 used=0x0 free=0x7f00\r\n"
                  b"SEVER NATIVE: CPU vendor=GenuineIntel cpus=0x1 features=0x1\r\n"
                  b"SEVER NATIVE: PCI devices=0x1\r\n"
                  b"SEVER NATIVE: ACPI rsdp=0xed7e000 rev=0x0 tables=0x3 pm1a=0xb004 s5=0x5 cpus=0x1\r\n"
                  b"SEVER NATIVE: SMBIOS innotek GmbH VirtualBox\r\n"
                  b"SEVER NATIVE: GPU VMSVGA id=0x90000002 max=0x1000x0x1000 vram=0x1000000 fb=0xe0000000 bpp=0x20 caps=0x1\r\n"
                  b"SEVER NATIVE: PAGE OK\r\nSEVER NATIVE: SCREEN READY\r\n")
        with TemporaryDirectory() as directory:
            logs = Path(directory)
            (logs / "native-screen.png").write_bytes(b"stale screenshot")
            def fake_vbox(command, *args):
                if command == "startvm":
                    serial, = logs.glob("check-*/native-serial.log")
                    serial.write_bytes(report)
                return ""
            with (patch.object(run_native, "LOGS", logs),
                  patch.object(run_native, "vbox", side_effect=fake_vbox) as calls,
                  patch.object(run_native, "machine_info", return_value={"VMState": "running"}),
                  patch.object(run_native.time, "monotonic", side_effect=count()),
                  patch.object(run_native.time, "sleep"), redirect_stdout(io.StringIO())):
                with self.assertRaisesRegex(RuntimeError, "missing from the new screenshot"):
                    check_boot(128)
                self.assertEqual(calls.call_args.args[0], "unregistervm")
                self.assertFalse(any("Sever Native" in c.args for c in calls.call_args_list))


def check_tampered_kernel(payload, work):
    """A modified kernel image must be rejected before any of it runs."""
    tampered = bytearray(payload)
    pe = struct.unpack_from("<I", tampered, 0x3c)[0]
    nsec = struct.unpack_from("<H", tampered, pe + 6)[0]
    optsize = struct.unpack_from("<H", tampered, pe + 20)[0]
    sec = pe + 24 + optsize
    for _ in range(nsec):
        if bytes(tampered[sec:sec+8]).rstrip(b"\0") == b".text":
            rptr = struct.unpack_from("<I", tampered, sec + 20)[0]
            tampered[rptr + 0x100] ^= 1
            break
        sec += 40
    else:
        raise RuntimeError("Missing .text section in kernel image")
    iso = work / "tampered.iso"
    write_iso(bytes(tampered), iso, programs={})
    machine = str(uuid.uuid4())
    folder = BUILD / ("tamper-" + machine)
    folder.mkdir(parents=True)
    serial = folder / "native-serial.log"
    run_native.vbox("createvm", "--name", "Sever tamper " + machine, "--uuid", machine,
                    "--ostype", "Other_64", "--basefolder", folder, "--register")
    try:
        run_native.start(machine, run_native.machine_info(machine), 128, iso, serial, "headless")
        deadline = time.monotonic() + 60
        while time.monotonic() < deadline:
            log = serial.read_bytes()
            if b"SEVER NATIVE: KERNEL SIGNATURE INVALID" in log:
                break
            if b"SEVER NATIVE: SCREEN READY" in log:
                raise RuntimeError("Tampered kernel was accepted")
            time.sleep(0.25)
        else:
            raise TimeoutError(f"No signature rejection. See {serial}")
        if b"SEVER NATIVE: SCREEN READY" in serial.read_bytes():
            raise RuntimeError("Tampered kernel was accepted")
        print("PASS signature: tampered kernel rejected before boot")
    finally:
        if run_native.machine_info(machine)["VMState"] in {"running", "paused", "stuck", "gurumeditation"}:
            run_native.vbox("controlvm", machine, "poweroff")
        run_native.vbox("unregistervm", machine)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--firmware", action="store_true", help="also run the UEFI fixture in VirtualBox")
    parser.add_argument("--mouse", action="store_true", help="check desktop mouse input on Windows (pywin32)")
    parser.add_argument("--network", action="store_true", help="check e1000, DHCP, ping and DNS in VirtualBox")
    parser.add_argument("--iso", type=Path, default=OUTPUT, help="test a staged image before updating a running desktop")
    args = parser.parse_args()
    OUTPUT = args.iso.resolve()
    if not unittest.TextTestRunner(verbosity=2).run(
            unittest.defaultTestLoader.loadTestsFromTestCase(ImageTests)).wasSuccessful():
        sys.exit(1)
    if args.mouse:
        check_boot(128, OUTPUT, interactive=True, pointer_check=check_pointer)
        check_usb(128, OUTPUT)
    if args.network:
        check_network(128, OUTPUT)
    if args.firmware:
        with TemporaryDirectory(dir=BUILD) as directory:
            work = Path(directory)
            image = work / "firmware-test.iso"
            payload = compile_efi(work, extra_source=ROOT / "tests" / "firmware.c", entry="test_boot")
            readme = work / "README.TXT"
            readme.write_bytes(b"".join(f"line\t{n:04d}\r\n".encode() for n in range(512))
                               + b"Sever reads across sector boundaries.\n")
            alt = compile_program(work, ROOT / "tests/process.S", defines=("-DFULL_PAGE_APP",))
            cases = {"HELLO.APP": alt, "NOTE.APP": compile_program(work, ROOT / "native/apps/note.S"),
                     "EDIT.APP": compile_program(work, ROOT / "native/apps/edit.c"),
                     "CLOCK.APP": compile_program(work, ROOT / "native/apps/clock.c"),
                     "BAD.APP": b"not a program", "SHORT.APP": alt[:-1],
                     "LARGE.APP": bytes(4113),
                     "FAULT.APP": compile_program(work, ROOT / "tests/process.S"),
                     "WAIT.APP": compile_program(work, ROOT / "tests/process.S", defines=("-DWAIT_FOR_ESCAPE",))}
            for name, define in (("EVILWR.APP", "EVIL_WRITE_CODE"), ("EVILSTK.APP", "EVIL_EXEC_STACK"),
                                 ("EVILRD.APP", "EVIL_KERNEL_READ"), ("EVILIO.APP", "EVIL_PORT"),
                                 ("EVILCLI.APP", "EVIL_CLI"), ("EVILSC.APP", "EVIL_SYSCALL"),
                                 ("EVILPTR.APP", "EVIL_BADPTR"), ("EVILLEN.APP", "EVIL_BADLEN"),
                                 ("EVILARGS.APP", "EVIL_BADARGS"), ("EVILOP.APP", "EVIL_SYSOP")):
                cases[name] = compile_program(work, ROOT / "tests/evil.S", defines=("-D" + define,))
            bad_signature = bytearray(compile_program(work, ROOT / "native/apps/hello.S"))
            bad_signature[20] ^= 1
            cases["EVILSIG.APP"] = bytes(bad_signature)
            write_iso(payload, image, readme=readme, programs=cases)
            check_boot(128, image, interactive=True, process_fixture=True)
            check_tampered_kernel(payload, work)
