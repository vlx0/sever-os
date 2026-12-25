"""Cold-boot storage edge cases on isolated VirtualBox data disks."""
import hashlib
from pathlib import Path
import struct
import sys
import uuid
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import run_native as vm


def record(name, text, generation):
    name, text = name.encode(), text.encode()
    block = bytearray(512)
    struct.pack_into("<4sBBHQ32s", block, 0, b"SVF1", len(name), 0, len(text), generation, name)
    block[48:48+len(text)] = text
    struct.pack_into("<I", block, 508, zlib.crc32(block[:508]))
    return block


def check(case):
    machine = str(uuid.uuid4())
    work = vm.LOGS / ("home-" + case + "-" + machine)
    work.mkdir(parents=True)
    disk, serial = work / "data.vdi", work / "serial.log"
    initial_hash = None

    def seed(raw):
        nonlocal initial_hash
        with raw.open("r+b") as f:
            if case == "foreign":
                # A disk with unrelated contents must stay byte-identical.
                f.write(b"other filesystem")
            else:
                f.seek(512)
                for i in range(16):
                    name = f"f{i}.txt"
                    good = record(name, "Sever saved" if i == 0 else "another", 3)
                    newer = record(name, "x"*460 if i == 1 and case == "full" else "newer", 4)
                    if i == 0:
                        newer[48] ^= 1   # Torn write in the newest copy.
                    if case == "damaged" and i == 3:
                        newer[48] ^= 1
                        good[12] ^= 1    # Neither copy is usable in this slot.
                    f.write(good)
                    f.write(newer)
        initial_hash = hashlib.sha256(raw.read_bytes()).digest()

    def command(text, pattern):
        offset = serial.stat().st_size
        vm.vbox("controlvm", machine, "keyboardputstring", text)
        vm.vbox("controlvm", machine, "keyboardputscancode", "1c", "9c")
        return vm.wait_for_guest(serial, pattern, offset)

    def read_file(name, expected):
        match = command("cat /home/" + name, rb"HOME READ crc=(0x[0-9a-f]+)\r\n")
        if int(match[1], 16) != zlib.crc32(expected.encode()):
            raise RuntimeError(f"Incorrect contents of {name}. See {serial}")

    print(f"Storage check {case}: {work}", flush=True)
    vm.create_data_disk(disk, seed)
    vm.vbox("createvm", "--name", "Sever storage " + machine, "--uuid", machine,
            "--ostype", "Other_64", "--basefolder", work, "--register")
    try:
        vm.start(machine, vm.machine_info(machine), 128, vm.ISO, serial, "headless", disk)
        vm.open_terminal(machine, serial)
        if case == "foreign":
            command("install hello.app", rb"SEVER INSTALL: Program disk unavailable")
        command("run note.app overflow.txt first", rb"APP RETURN status=0x0*1 root=restored\r\n")
        if case == "full":
            def keys(*codes):
                vm.vbox("controlvm", machine, "keyboardputscancode", *codes)

            command("run edit.app f1.txt", rb"SEVER EDITOR: OPEN f1\.txt")
            vm.vbox("controlvm", machine, "keyboardputstring", "Z")
            keys("0e","8e")
            vm.vbox("controlvm", machine, "keyboardputstring", "Y")
            offset = serial.stat().st_size
            keys("1d","1f","9f","9d","01","81")
            vm.wait_for_guest(serial, rb"SEVER EDITOR: CLOSE", offset)
            read_file("f1.txt", "x"*459+"Y")
            command("run edit.app overflow.txt", rb"SEVER EDITOR: OPEN overflow\.txt")
            vm.vbox("controlvm", machine, "keyboardputstring", "unsaved")
            offset = serial.stat().st_size
            keys("1d","1f","9f","9d","01","81","20","a0")
            vm.wait_for_guest(serial, rb"SEVER EDITOR: CLOSE", offset)
        else:
            command("run edit.app overflow.txt", rb"APP RETURN status=0x0*1 root=restored\r\n")
        if case != "foreign":
            read_file("f0.txt", "Sever saved")
            read_file("f15.txt", "newer")
            command("run note.app f15.txt", rb"APP RETURN status=0x0*2 root=restored\r\n")
            read_file("f15.txt", "newer")
            command('run note.app f15.txt ""', rb"APP RETURN status=0x0+ root=restored\r\n")
            read_file("f15.txt", "")
            read_file("f0.txt", "Sever saved")
    finally:
        if vm.machine_info(machine)["VMState"] in {"running", "paused", "stuck", "gurumeditation"}:
            vm.vbox("controlvm", machine, "poweroff")
        vm.vbox("unregistervm", machine)
    if case == "foreign":
        after = work / "after.raw"
        vm.vbox("clonemedium", "disk", disk, after, "--format", "RAW")
        if hashlib.sha256(after.read_bytes()).digest() != initial_hash:
            raise RuntimeError("Foreign volume changed")
    print(f"PASS storage {case}")


if __name__ == "__main__":
    for case in ("full", "damaged", "foreign"):
        check(case)
