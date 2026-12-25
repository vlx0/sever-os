"""Build the independent x86-64 UEFI ISO using only sources under native/."""
import io
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / ".build" / "native"
OUTPUT = ROOT / "out" / "Sever-native-desktop-x86_64.iso"
sys.path.insert(0, str(ROOT / ".build" / "python"))
import pycdlib


def compiler():
    unity = Path("C:/Program Files/Unity/Hub/Editor")
    candidates = sorted(unity.glob(
        "*/Editor/Data/PlaybackEngines/WebGLSupport/BuildTools/Emscripten/llvm/clang.exe"))
    return os.getenv("CLANG") or shutil.which("clang") or (candidates[-1] if candidates else "clang")


def compile_efi(work, *, extra_source=None, entry="efi_main"):
    from native_art import build_art
    clang = compiler()
    sibling = Path(clang).with_name("lld.exe")
    linker = os.getenv("LLD") or (sibling if sibling.is_file() else "lld-link")
    command = [linker]
    if Path(linker).stem.lower() == "lld":
        command.extend(["-flavor", "link"])
    objects = []
    sources = [ROOT / "native" / name for name in
               ("uefi.c", "kernel.c", "entry.S", "interrupts.c", "keyboard.c", "console.c",
                "cdrom.c", "tasks.c", "process.c", "home.c", "install.c", "memory.c",
                "cpu.c", "pci.c", "gpu.c", "usb.c", "acpi.c", "smbios.c", "battery.c", "net.c", "security.c", "desktop.c",
                "ed25519.c", "signing.c", "accounts.c", "iommu.c", "tcp.c", "tls.c")]
    sources.append(build_art(work))
    if extra_source:
        sources.append(extra_source)
    for source in sources:
        obj = work / (source.stem + ".obj")
        subprocess.run([
            clang, "--target=x86_64-pc-windows-msvc", "-ffreestanding",
            "-fstack-protector-strong", "-ftrivial-auto-var-init=zero",
            "-mno-red-zone", "-mno-stack-arg-probe",
            "-mgeneral-regs-only", "-O2", "-Wall", "-Wextra", "-Werror",
            "-I", work, "-c", source, "-o", obj,
        ], check=True)
        objects.append(obj)
    efi = work / "BOOTX64.EFI"
    subprocess.run([*command, "/subsystem:efi_application", "/entry:" + entry,
                    "/nodefaultlib", "/machine:x64", "/fixed:no", "/timestamp:0",
                    "/out:" + str(efi), *objects], check=True)
    return sign_kernel(efi.read_bytes())


def sign_kernel(data):
    """Sign the loaded image (sections at their virtual addresses) with Ed25519."""
    from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
    data = bytearray(data)
    pe = struct.unpack_from("<I", data, 0x3c)[0]
    nsec = struct.unpack_from("<H", data, pe + 6)[0]
    optsize = struct.unpack_from("<H", data, pe + 20)[0]
    opt = pe + 24
    size_of_image = struct.unpack_from("<I", data, opt + 56)[0]
    size_of_headers = struct.unpack_from("<I", data, opt + 60)[0]
    sections = []
    sig_va = sig_raw = None
    sec = opt + optsize
    for _ in range(nsec):
        name = bytes(data[sec:sec+8]).rstrip(b"\0")
        vsize, va, rsize, rptr = struct.unpack_from("<IIII", data, sec + 8)
        sections.append((vsize, va, rsize, rptr))
        if name == b".sig":
            sig_va, sig_raw = va, rptr
        sec += 40
    if sig_va is None:
        raise RuntimeError("Missing .sig section in kernel image")
    image = bytearray(size_of_image)
    image[:size_of_headers] = data[:size_of_headers]
    for vsize, va, rsize, rptr in sections:
        size = min(vsize, rsize)
        image[va:va+size] = data[rptr:rptr+size]
    if bytes(image[sig_va:sig_va+16]) != b"SEVERKERNELSIG\0\0":
        raise RuntimeError("Bad kernel signature marker")
    reloc_rva, reloc_size = struct.unpack_from("<II", data, opt + 112 + 5 * 8)
    p = reloc_rva
    end = reloc_rva + reloc_size
    while p + 8 <= end:
        page_rva, block = struct.unpack_from("<II", image, p)
        if block < 8 or p + block > end:
            break
        for i in range((block - 8) // 2):
            entry = struct.unpack_from("<H", image, p + 8 + i * 2)[0]
            if entry >> 12 == 10:
                off = page_rva + (entry & 0xfff)
                image[off:off+8] = bytes(8)
        p += block
    image[sig_va+16:sig_va+80] = bytes(64)
    image_base_off = pe + 24 + 24
    image[image_base_off:image_base_off+8] = bytes(8)
    message = bytearray(image[:size_of_headers])
    for vsize, va, rsize, rptr in sections:
        message += image[va:va+min(vsize, rsize)]
    signature = Ed25519PrivateKey.from_private_bytes(signing_key()).sign(bytes(message))
    data[sig_raw+16:sig_raw+80] = signature
    return bytes(data)


def esp_image(payload):
    # Standard 2.88 MiB FAT12 volume, 1024-byte clusters (two 512-byte sectors).
    sector = 512
    total = 5760
    cluster_sectors = 2
    fat_sectors = 9
    root_sector = 19
    data_sector = 33
    cluster_bytes = sector * cluster_sectors
    image = bytearray(total * sector)
    count = (len(payload) + cluster_bytes - 1) // cluster_bytes
    if not 0 < count <= (total - data_sector) // cluster_sectors - 2:
        raise ValueError("EFI executable does not fit the FAT volume")
    image[:11] = b"\xeb\x3c\x90SEVER   "
    struct.pack_into("<HBHBHHBHHHII", image, 11,
                     sector, cluster_sectors, 1, 2, 224, total, 0xf0, fat_sectors, 18, 2, 0, 0)
    struct.pack_into("<BBBI11s8s", image, 36, 0, 0, 0x29, 0x53455652,
                     b"SEVER ESP  ", b"FAT12   ")
    image[510:512] = b"\x55\xaa"

    fat = bytearray(fat_sectors * sector)
    fat[:3] = b"\xf0\xff\xff"
    for cluster in range(2, 4 + count):
        link = 0xfff if cluster in (2, 3, 3 + count) else cluster + 1
        offset = (cluster * 3) // 2
        pair = struct.unpack_from("<H", fat, offset)[0]
        if cluster % 2:
            pair = (pair & 0x000f) | (link << 4)
        else:
            pair = (pair & 0xf000) | link
        struct.pack_into("<H", fat, offset, pair)
    image[sector:(1 + fat_sectors) * sector] = fat
    image[(1 + fat_sectors) * sector:(1 + 2 * fat_sectors) * sector] = fat

    def entry(lba, slot, name, cluster, size=0, attr=0x10):
        # Use a valid, deterministic FAT write date (1980-01-01).
        struct.pack_into("<11sB12xHHI", image, lba * sector + slot * 32,
                         name.ljust(11, b" "), attr, 0x21, cluster, size)

    entry(root_sector, 0, b"EFI", 2)
    entry(root_sector, 1, image[43:54], 0, attr=0x08)
    for lba, cluster, parent in ((data_sector, 2, 0), (data_sector + cluster_sectors, 3, 2)):
        entry(lba, 0, b".", cluster)
        entry(lba, 1, b"..", parent)
    entry(data_sector, 2, b"BOOT", 3)
    entry(data_sector + cluster_sectors, 2, b"BOOTX64 EFI", 4, len(payload), attr=0x20)
    start = (data_sector + 2 * cluster_sectors) * sector
    image[start:start + len(payload)] = payload
    return bytes(image)


def signing_key():
    path = ROOT / "tools" / "sever-signing.key"
    if not path.is_file():
        raise RuntimeError("Missing tools/sever-signing.key for application signing")
    return bytes.fromhex(path.read_text(encoding="ascii").strip())


def sign_app(message):
    from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
    return Ed25519PrivateKey.from_private_bytes(signing_key()).sign(message)


def app_public_key():
    text = (ROOT / "native" / "signing.c").read_text(encoding="ascii")
    body = text[text.index("sever_app_key"):]
    body = body[body.index("{") + 1:body.index("}")]
    return bytes(int(token, 16) for token in body.replace("\n", " ").split(",") if token.strip())


def verify_app(data):
    from cryptography.exceptions import InvalidSignature
    from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PublicKey
    if len(data) <= 80 or len(data) > 80 + 4096:
        return False
    if struct.unpack_from("<8sII", data) != (b"SEVERAPP", 1, len(data) - 80):
        return False
    try:
        Ed25519PublicKey.from_public_bytes(app_public_key()).verify(data[16:80], data[:16] + data[80:])
    except InvalidSignature:
        return False
    return True


def compile_program(work, source, *, defines=()):
    clang = compiler()
    sibling = Path(clang).with_name("lld.exe")
    linker = os.getenv("LD_LLD") or (sibling if sibling.is_file() else "ld.lld")
    command = [linker]
    if Path(linker).stem.lower() == "lld":
        command.extend(["-flavor", "gnu"])
    obj = work / (source.stem + ".o")
    binary = work / (source.stem + ".bin")
    options = []
    if source.suffix == ".c":
        options = ["-Os", "-ffreestanding", "-fPIC", "-mno-red-zone", "-mgeneral-regs-only",
                   "-fno-stack-protector", "-fno-jump-tables", "-fno-asynchronous-unwind-tables",
                   "-Wall", "-Wextra", "-Werror"]
    subprocess.run([clang, "--target=x86_64-unknown-none-elf", *options, *defines, "-c", source, "-o", obj], check=True)
    subprocess.run([*command, "-m", "elf_x86_64", "--oformat=binary", "--image-base=0",
                    "-T", ROOT / "native/apps/app.ld", obj, "-o", binary], check=True)
    body = binary.read_bytes()
    if not 0 < len(body) <= 4096:
        raise ValueError("ABI 1 program must fit one page")
    header = struct.pack("<8sII", b"SEVERAPP", 1, len(body))
    return header + sign_app(header + body) + body


def write_iso(payload, path, *, readme=ROOT / "native" / "README.TXT", programs=None):
    if programs is None:
        with TemporaryDirectory(dir=path.parent) as directory:
            sources = [ROOT / "native/apps" / file for file in ("hello.S", "note.S", "edit.c", "clock.c")]
            programs = {source.stem.upper() + ".APP": compile_program(Path(directory), source) for source in sources}
    esp = io.BytesIO(esp_image(payload))
    iso = pycdlib.PyCdlib()
    iso.new(interchange_level=1, vol_ident="SEVER_NATIVE")
    try:
        for name, program in programs.items():
            stream = io.BytesIO(program)
            iso.add_fp(stream, len(program), iso_path=f"/{name};1")
        iso.add_file(str(readme), iso_path="/README.TXT;1")
        iso.add_fp(esp, esp.getbuffer().nbytes, iso_path="/ESP.IMG;1")
        iso.add_eltorito("/ESP.IMG;1", platform_id=0xef, efi=True, media_name="noemul")
        iso.write(str(path))
    finally:
        iso.close()
    return programs


def build():
    BUILD.mkdir(parents=True, exist_ok=True)
    OUTPUT.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(dir=BUILD) as directory:
        work = Path(directory)
        firmware_app = compile_efi(work)
        tmp = work / OUTPUT.name
        programs = write_iso(firmware_app, tmp)
        sample = work / "hello.app"
        sample.write_bytes(programs["HELLO.APP"])
        sample.replace(OUTPUT.parent / sample.name)
        tmp.replace(OUTPUT)
    print(f"{OUTPUT} ({OUTPUT.stat().st_size} bytes), EFI executable {len(firmware_app)} bytes")


if __name__ == "__main__":
    build()
