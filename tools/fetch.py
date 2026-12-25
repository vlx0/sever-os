"""Fetch pinned build inputs from Debian and verify every cached file."""
import hashlib
import json
from pathlib import Path
from urllib.request import urlopen

ROOT = Path(__file__).resolve().parents[1]
CACHE = ROOT / ".build"
MIRROR = "https://deb.debian.org/debian/"
INPUTS = {
    "x11-dev.deb": ("pool/main/libx/libx11/libx11-dev_1.8.4-2+deb12u2_amd64.deb", "8493220d4309af1907a1f2f6eeb204c8103dafcc368394fbc4a0858c28612ff9"),
    "x11proto-dev.deb": ("pool/main/x/xorgproto/x11proto-dev_2022.1-1_all.deb", "3cab66a6591774188a568f9b54c4e7956f18da76e0e0fc4a779db5f6bcc3f148"),
    "tzdata.deb": ("pool/main/t/tzdata/tzdata_2026b-0+deb12u1_all.deb", "0edb49f4dffe0d5608069f7e4ba4d69544d3b9e86fc314dd8b75e9958d8e5e98"),
    "gtk.gz": ("dists/bookworm/main/installer-amd64/20230607+deb12u15/images/netboot/gtk/debian-installer/amd64/initrd.gz", "8f26d5d5969df3fc87956ab51e2e10de926b5fa32cc6995bcbc0c8f79aa09558"),
    "mini.iso": ("dists/bookworm/main/installer-amd64/20230607+deb12u15/images/netboot/mini.iso", "c9a88f81bfe7c20e62bcb3d1347e723e45ad5e35254af9f77f2686a52aee880d"),
    "bash.deb": ("pool/main/b/bash/bash-static_5.2.15-2+b13_amd64.deb", "f62e37fc6c2c14417f270323066b4c621db5dc151a26f7a1f58e3fc24111d1c8"),
    "busybox.deb": ("pool/main/b/busybox/busybox-static_1.35.0-4+deb12u1+b1_amd64.deb", "3d3fdbe91d4660c873e14b092c213fe81c1da6362daa236eb25d0171eb108744"),
    "libc-dev.deb": ("pool/main/g/glibc/libc6-dev_2.36-9+deb12u14_amd64.deb", "0218fc2befcd784c1b0c6292c0a137ce89fad054efaa579ad083bee0f2c01aae"),
    "linux-dev.deb": ("pool/main/l/linux/linux-libc-dev_6.1.176-1_amd64.deb", "8bb258735b9dffbb111da778ebdd024750878e435ffd9dfcadcb6762ede6b4cf"),
    "mouse.udeb": ("pool/main/l/linux-signed-amd64/mouse-modules-6.1.0-50-amd64-di_6.1.176-1_amd64.udeb", "91d9221cfd944927ab316205c223f4a7881a1460136605ca0331ef6f67557ee4"),
    "ata.udeb": ("pool/main/l/linux-signed-amd64/ata-modules-6.1.0-50-amd64-di_6.1.176-1_amd64.udeb", "6e58f24a117f0314df798a2ba3c2fb211ee4f3b06f181350f37de663072487bc"),
    "sata.udeb": ("pool/main/l/linux-signed-amd64/sata-modules-6.1.0-50-amd64-di_6.1.176-1_amd64.udeb", "3ccf38305b3f93feeac528998a44b51597f34dcf00c2c1be0da9239a74152325"),
    "ext4.udeb": ("pool/main/l/linux-signed-amd64/ext4-modules-6.1.0-50-amd64-di_6.1.176-1_amd64.udeb", "10ca2112abb75b82c5fdfbff34ec999a85e302e036ad528612e000cedf0f0714"),
}
INPUTS.update(json.loads((ROOT/"tools/desktop-packages.json").read_text(encoding="utf8")))

def fetch():
    CACHE.mkdir(exist_ok=True)
    for name, (location, digest) in INPUTS.items():
        path = CACHE / name
        if path.exists() and hashlib.sha256(path.read_bytes()).hexdigest() == digest:
            continue
        with urlopen(MIRROR + location, timeout=90) as response:
            data = response.read()
        if hashlib.sha256(data).hexdigest() != digest:
            raise ValueError(f"Checksum mismatch for {name}")
        path.write_bytes(data)

if __name__ == "__main__":
    fetch()
