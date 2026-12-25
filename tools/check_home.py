"""Cold-boot regression test in a new, isolated VirtualBox machine on Windows."""
import base64
import argparse
import gzip
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import time
import uuid

from fetch import ROOT


def wait_for(check, description, seconds=60):
    deadline = time.monotonic() + seconds
    while not check():
        if time.monotonic() >= deadline:
            raise TimeoutError(description)
        time.sleep(.5)


def check(desktop=False):
    run_id = str(uuid.uuid4())
    machine = "Sever test " + run_id
    test_root = (ROOT / ".build/check-home").resolve()
    work = test_root / run_id
    log = work / "serial-0.2.log"
    vbox = Path(os.environ["ProgramFiles"]) / "Oracle/VirtualBox/VBoxManage.exe"
    data = "Холодная загрузка\nSecond line\n".encode()
    sha = hashlib.sha256(data).hexdigest()

    def manage(*args):
        return subprocess.check_output([vbox, *args], text=True, errors="replace")

    def serial():
        return log.read_text(encoding="utf8", errors="replace") if log.exists() else ""

    def keys(*codes):
        manage("controlvm", machine, "keyboardputscancode", *codes)

    def powered_off():
        info = subprocess.run([vbox, "showvminfo", machine, "--machinereadable"],
                              text=True, errors="replace", capture_output=True)
        if info.returncode and "VBOX_E_INVALID_OBJECT_STATE" in info.stderr:
            return False  # VirtualBox is releasing the session during guest shutdown.
        info.check_returncode()
        return 'VMState="poweroff"' in info.stdout

    print(f"Test VM: {machine}", flush=True)
    stages = ("desktop", "damaged", "full") if desktop else ("create", "cold-1", "cold-2", "live")
    for stage in stages:
        if stage == "damaged":
            manage("modifyvm", machine, "--memory", "384")
        if stage == "live":
            manage("storageattach", machine, "--storagectl", "Home SATA", "--port", "0",
                   "--device", "0", "--type", "hdd", "--medium", "none")
            manage("startvm", machine, "--type", "headless")
        else:
            subprocess.run(["powershell.exe", "-NoProfile", "-ExecutionPolicy", "RemoteSigned",
                            "-File", ROOT / "Start-Sever.ps1", "-Headless", "-TestRun", run_id], check=True)
        wait_for(lambda: "SEVER desktop ready" in serial(), "desktop startup")
        if stage == "damaged" and "memory=384" not in manage("showvminfo", machine, "--machinereadable").splitlines():
            raise AssertionError("Launcher reset user memory setting")
        keys("e0", "5b", "14", "94", "e0", "db")
        time.sleep(1.3)
        script = "exec >/dev/ttyS0 2>&1\n"
        if stage == "create":
            content = base64.b64encode(data).decode()
            script += f"echo {content} | base64 -d >Documents/check.txt\n"
            script += ("xdotool mousemove 512 738 mousedown 1; sleep .2; "
                       "xdotool mousemove 557 738; sleep .2; xdotool mouseup 1; sleep .3\n")
        if desktop:
            info = manage("showvminfo", machine, "--machinereadable").splitlines()
            hardware = uuid.UUID(next(line.split('"')[1] for line in info if line.startswith('hardwareuuid=')))
            # VirtualBox BIOS versions expose either SMBIOS byte order.
            script += f"export SEVER_TEST_DMI='{hardware} {uuid.UUID(bytes_le=hardware.bytes)}'\n"
            if stage == "desktop":
                body = (ROOT/"tools"/"desktop-checks.sh").read_text(encoding="utf8")
                script += "cat >.sever-desktop-check.sh <<'CHECK_SCRIPT'\n" + body + "\nCHECK_SCRIPT\n"
            script += f"sh .sever-desktop-check.sh {stage}\necho CHECK_RESULT=$?\n"
        else:
            if stage != "live":
                script += "sha256sum Documents/check.txt; cat .config/sever/panel\n"
            else:
                script += "test ! -e Documents/check.txt && echo FRESH_HOME\n"
            script += "echo 'puts [send SeverDesktop {list $homeOnDisk $order}]; exit' | wish8.6\n"
        script += "severctl power; sleep .6; xdotool key Return\n"
        encoded = base64.b64encode(gzip.compress(script.encode())).decode()
        # Keep individual keyboard lines short, including in a canonical terminal.
        for i in range(0, len(encoded), 1500):
            redirect = ">" if i == 0 else ">>"
            manage("controlvm", machine, "keyboardputstring", f"echo {encoded[i:i+1500]} {redirect}/tmp/sever-check.b64")
            keys("1c","9c")
        manage("controlvm", machine, "keyboardputstring", "base64 -d /tmp/sever-check.b64 | gunzip | sh")
        keys("1c", "9c")
        if stage == "desktop":
            wait_for(lambda: "CHECK_ALT_SHIFT" in serial() or "CHECK_RESULT=" in serial(), "keyboard fixture")
            if "CHECK_ALT_SHIFT" in serial():
                keys("38", "2a", "aa", "b8")  # Physical left Alt + left Shift.
        wait_for(powered_off, "guest shutdown", seconds=100)
        lines = serial().splitlines()
        expected = ["SEVER storage shutdown ready"]
        if desktop:
            expected += ["CHECK_RESULT=0"]
        elif stage == "live":
            expected += ["FRESH_HOME", "0 {files terminal settings}"]
        else:
            expected += ["SEVER home disk /dev/sda", sha + "  Documents/check.txt",
                         "1 {terminal files settings}",
                         "pinned {files terminal} order {terminal files settings} layout us quiet 0"]
        for item in expected:
            if item not in lines:
                raise AssertionError(f"{stage}: missing {item!r} in {log}")
        print(f"{stage}: passed", flush=True)
        log.rename(work / (stage + ".log"))

    manage("unregistervm", machine)
    manage("closemedium", "disk", str(work / "Sever-home.vdi"))
    if work.resolve().parent == test_root and work.name == run_id:
        shutil.rmtree(work)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--desktop", action="store_true", help="exercise desktop and storage error handling")
    check(parser.parse_args().desktop)
