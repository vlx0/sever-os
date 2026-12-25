"""Deliver one user-selected native app to the removable DVD of a Sever VM."""
import argparse
import hashlib
import io
import re
import struct
import subprocess
import time
from pathlib import Path
from tempfile import TemporaryDirectory
from urllib.parse import unquote, urlsplit
from urllib.request import HTTPRedirectHandler, build_opener

import run_native as vm
from build_native import verify_app
import pycdlib

LIMIT = 4176
NAME = re.compile(r"[A-Za-z0-9_-]{1,26}\.app", re.ASCII | re.IGNORECASE)


def require_https(url):
    parsed = urlsplit(url)
    if parsed.scheme.lower() != "https" or not parsed.hostname or parsed.username is not None:
        raise ValueError("Введите прямую ссылку HTTPS на программу «Севера».")
    return url


class HTTPSRedirect(HTTPRedirectHandler):
    def redirect_request(self, request, fp, code, message, headers, newurl):
        return super().redirect_request(request, fp, code, message, headers, require_https(newurl))


def read_app(source, *, url=False, opener=None):
    if url:
        opener = opener or build_opener(HTTPSRedirect())
        with opener.open(require_https(source), timeout=15) as response:
            name = response.headers.get_filename() or unquote(urlsplit(response.geturl()).path.rsplit("/", 1)[-1])
            data = response.read(LIMIT+1)
    else:
        path = Path(source)
        name = path.name
        with path.open("rb") as f:
            data = f.read(LIMIT+1)
    if not NAME.fullmatch(name):
        raise ValueError("Имя файла должно содержать от 1 до 26 латинских букв, цифр, дефисов или подчёркиваний и расширение .app.")
    if not 80 < len(data) <= LIMIT or not verify_app(data):
        raise ValueError("Файл не является подписанной программой «Севера» для ABI 1.")
    return name.lower(), data


def medium(directory, name, data):
    directory.mkdir(parents=True, exist_ok=True)
    key = hashlib.sha256(name.encode("ascii") + b"\0" + data).hexdigest()
    target = directory / (key + ".iso")
    if target.is_file():
        return target
    with TemporaryDirectory(dir=directory) as staging:
        tmp = Path(staging) / "import.iso"
        iso = pycdlib.PyCdlib()
        iso.new(interchange_level=4, vol_ident="SEVER_IMPORT")
        try:
            iso.add_fp(io.BytesIO(data), len(data), iso_path=f"/{name.upper()};1")
            iso.write(str(tmp))
        finally:
            iso.close()
        try:
            target.hardlink_to(tmp)
        except FileExistsError:
            pass
    return target


def mount(machine, path):
    info = vm.machine_info(machine)
    member = info.get("Native ISO-0-1", "none")
    if member == "none":
        raise ValueError("Запустите обновлённый «Север» через Start-Sever-Native.cmd.")
    if info.get("Native ISO-IsEjected-0-1") == "off" and Path(member).resolve() == path.resolve():
        return
    vm.vbox("storageattach", machine, "--storagectl", "Native ISO", "--port", "0", "--device", "1",
            "--type", "dvddrive", "--medium", path)


def select(machine, directory, kind, source=None, *, standalone=False):
    import tkinter as tk
    from tkinter import filedialog, messagebox, simpledialog
    root = tk.Tk()
    root.withdraw()
    root.attributes("-topmost", True)
    title = "Установка в Север"
    try:
        if kind is None and not source:
            answer = messagebox.askyesnocancel(title, "Открыть файл с компьютера или флешки?\n\n"
                                               "Да — выбрать файл.\nНет — ввести ссылку HTTPS.", parent=root)
            if answer is None:
                return
            kind = "FILE" if answer else "URL"
        if not source:
            if kind == "URL":
                source = simpledialog.askstring(title, "Прямая ссылка HTTPS на файл .app", parent=root)
            else:
                source = filedialog.askopenfilename(title=title, filetypes=[("Программы Севера", "*.app")], parent=root)
        if not source:
            return
        name, data = read_app(source, url=kind == "URL")
        mount(machine, medium(directory / "imports", name, data))
        if standalone:
            messagebox.showinfo(title, "В «Севере» откройте «Пуск → Установить программу» и нажмите «Установить».", parent=root)
    except (OSError, ValueError, subprocess.SubprocessError, pycdlib.pycdlibexception.PyCdlibException) as error:
        messagebox.showerror(title, str(error), parent=root)
    finally:
        root.destroy()


def watch(machine, directory, offset):
    import msvcrt
    # Double-clicking the normal launcher again must not create a second picker.
    with (directory / "import-watch.lock").open("a+b") as lock:
        lock.seek(0)
        try:
            msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
        except OSError:
            return
        log = directory / "native-serial.log"
        heartbeat = time.monotonic()+10
        with log.open("rb") as serial:
            serial.seek(offset)
            while True:
                if log.stat().st_size < serial.tell():
                    serial.seek(0)
                start = serial.tell()
                line = serial.readline(512)
                if line.endswith(b"\n"):
                    if line in (b"SEVER IMPORT: FILE\r\n", b"SEVER IMPORT: URL\r\n"):
                        select(machine, directory, line.split()[-1].decode("ascii"))
                    continue
                if line and len(line) < 512:
                    serial.seek(start)
                if time.monotonic() >= heartbeat:
                    if vm.machine_info(machine)["VMState"] not in {"running", "paused", "starting", "restoring"}:
                        return
                    heartbeat = time.monotonic()+10
                time.sleep(.4)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", nargs="?")
    parser.add_argument("--watch", type=int, metavar="OFFSET")
    parser.add_argument("--machine")
    args = parser.parse_args()
    machine = args.machine or vm.desktop_machine()
    if args.watch is None:
        machine = vm.launch_gui(128, machine)
    directory = Path(vm.machine_info(machine)["CfgFile"]).resolve().parent
    if directory != (vm.BASE / machine).resolve():
        parser.exit(1, "Unexpected VM location.\n")
    if args.watch is None:
        select(machine, directory, "URL" if args.source and args.source.startswith("https://") else None,
               args.source, standalone=True)
    else:
        watch(machine, directory, args.watch)
