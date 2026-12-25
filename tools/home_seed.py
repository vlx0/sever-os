"""Build the compressed, empty user volume shipped alongside the boot ISO."""
import argparse
import gzip
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

from fetch import CACHE, ROOT


def build_seed(mke2fs):
    tool = Path(mke2fs).resolve() if Path(mke2fs).is_file() else mke2fs
    env = os.environ.copy()
    config = Path(tool).with_name("mke2fs.conf")
    if config.is_file():
        env["MKE2FS_CONFIG"] = str(config.resolve())
    CACHE.mkdir(exist_ok=True)
    dest = ROOT / "out" / "Sever-home.ext4.gz"
    dest.parent.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(dir=CACHE) as folder:
        work = Path(folder)
        raw = work / "home.raw"
        with raw.open("xb") as output:
            output.truncate(512 * 1024 * 1024)
        subprocess.run([
            tool, "-q", "-t", "ext4", "-b", "4096", "-m", "0",
            "-U", "2fc224b0-24ab-487a-9bdb-24c2fdb18f91", "-L", "SEVER_HOME",
            "-E", "lazy_itable_init=0,lazy_journal_init=0", raw,
        ], env=env, check=True)
        packed = work / "home.gz"
        with raw.open("rb") as source, gzip.open(packed, "wb", compresslevel=6) as output:
            shutil.copyfileobj(source, output)
        packed.replace(dest)
    print(dest)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mke2fs", nargs="?", default="mke2fs")
    build_seed(parser.parse_args().mke2fs)
