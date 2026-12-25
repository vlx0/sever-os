"""Exercise both import sources, the guest installer and cold-boot persistence."""
import argparse
import contextlib
from datetime import datetime, timedelta, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import ssl
import struct
import sys
from threading import Thread
import time
from unittest.mock import patch
from urllib.request import HTTPSHandler, build_opener
import uuid
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import import_app as delivery
import run_native as vm
from build_native import ROOT, compile_program


@contextlib.contextmanager
def https_source(work, data):
    from cryptography import x509
    from cryptography.hazmat.primitives import hashes, serialization
    from cryptography.hazmat.primitives.asymmetric import rsa
    key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
    identity = x509.Name([x509.NameAttribute(x509.NameOID.COMMON_NAME, "localhost")])
    now = datetime.now(timezone.utc)
    certificate = (x509.CertificateBuilder().subject_name(identity).issuer_name(identity)
                   .public_key(key.public_key()).serial_number(x509.random_serial_number())
                   .not_valid_before(now-timedelta(minutes=1)).not_valid_after(now+timedelta(hours=1))
                   .add_extension(x509.SubjectAlternativeName([x509.DNSName("localhost")]), critical=False)
                   .sign(key,hashes.SHA256()))
    pem = certificate.public_bytes(serialization.Encoding.PEM)
    (work/"test-cert.pem").write_bytes(pem)
    (work/"test-key.pem").write_bytes(key.private_bytes(serialization.Encoding.PEM,
                                      serialization.PrivateFormat.PKCS8, serialization.NoEncryption()))

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            if self.path == "/redirect":
                self.send_response(302)
                self.send_header("Location","http://localhost/unsafe.app")
                self.end_headers()
            else:
                self.send_response(200)
                self.end_headers()
                self.wfile.write(data)

        def log_message(self, *args):
            pass

    with ThreadingHTTPServer(("127.0.0.1",0), Handler) as server:
        server_context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        server_context.load_cert_chain(work/"test-cert.pem", work/"test-key.pem")
        server.socket = server_context.wrap_socket(server.socket,server_side=True)
        opener = build_opener(delivery.HTTPSRedirect(), HTTPSHandler(context=ssl.create_default_context(cadata=pem.decode())))
        thread = Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield f"https://localhost:{server.server_port}", opener
        finally:
            server.shutdown()
            thread.join()
            (work/"test-key.pem").unlink()


def check(iso):
    machine = str(uuid.uuid4())
    work = vm.LOGS / ("install-"+machine)
    work.mkdir(parents=True)
    print("Installer check:", work, flush=True)
    disk, serial = work/"data.vdi", work/"native-serial.log"
    name = "field-tool.app"
    source = work/name
    source.write_bytes(compile_program(work,ROOT/"native/apps/hello.S"))
    revision = compile_program(work,ROOT/"tests/process.S",defines=("-DFULL_PAGE_APP",))
    def seed(raw):
        # The last free slot crosses LBA 255. Exercise the high address byte
        # and a full directory using a volume created by the normal launcher.
        data = source.read_bytes()
        with raw.open("r+b") as f:
            for i in range(15):
                header = bytearray(512)
                struct.pack_into("<4I32s",header,0,0x31504153,1,len(data),zlib.crc32(data),f"old{i}.app".encode())
                struct.pack_into("<I",header,508,zlib.crc32(header[:508]))
                f.seek((33+i*20)*512)
                f.write(header)
                f.write(data)
    vm.create_data_disk(disk,seed)
    vm.vbox("createvm","--name","Sever install "+machine,"--uuid",machine,"--ostype","Other_64",
            "--basefolder",work,"--register")

    def key(codes, pattern):
        offset = serial.stat().st_size
        vm.vbox("controlvm",machine,"keyboardputscancode",*codes.split())
        vm.wait_for_guest(serial,pattern,offset)

    def command(text, pattern):
        offset = serial.stat().st_size
        vm.vbox("controlvm",machine,"keyboardputstring",text)
        vm.vbox("controlvm",machine,"keyboardputscancode","1c","9c")
        return vm.wait_for_guest(serial,pattern,offset)

    def enter_import():
        key("39 b9", rb"DESKTOP: START")
        key("e0 48 e0 c8 1c 9c", rb"DESKTOP: IMPORT")

    try:
        vm.start(machine,vm.machine_info(machine),128,iso,serial,"headless",disk)
        vm.open_terminal(machine,serial)
        command("run note.app keep.txt persistent",rb"APP RETURN status=0x0+ root=restored")
        command("install readme.txt",rb"Choose a Sever .app file")
        key("01 81",rb"DESKTOP READY")
        for kind in ("FILE","URL"):
            enter_import()
            with https_source(work,revision) as (base,opener):
                if kind == "URL":
                    for invalid in ("http://localhost/test.app",base+"/redirect"):
                        try:
                            delivery.read_app(invalid,url=True,opener=opener)
                        except ValueError:
                            pass
                        else:
                            raise AssertionError("Accepted a plaintext source")
                # Substitute only the interactive source picker; requests travel
                # from the guest via the normal serial watcher to a live DVD.
                class Delivered(Exception):
                    pass
                def pick(target, directory, requested):
                    assert requested == kind
                    n, data = (delivery.read_app(source) if requested=="FILE" else
                               delivery.read_app(base+"/"+name,url=True,opener=opener))
                    delivery.mount(target,delivery.medium(directory/"imports",n,data))
                    raise Delivered
                start = serial.stat().st_size
                key("18 98" if kind=="FILE" else "16 96", ("SEVER IMPORT: "+kind).encode())
                with patch.object(delivery,"select",side_effect=pick):
                    try:
                        delivery.watch(machine,work,start)
                    except Delivered:
                        pass
            # The guest checks removable media on the clock tick.
            deadline = time.monotonic()+10
            start = serial.stat().st_size
            while b"SEVER INSTALL: SAVED field-tool.app" not in serial.read_bytes()[start:]:
                if time.monotonic() >= deadline:
                    raise AssertionError("Installer did not commit the selected program")
                vm.vbox("controlvm",machine,"keyboardputscancode","1c","9c")
                time.sleep(.45)
            vm.wait_for_guest(serial,rb"SEVER DESKTOP: APPS",start)
            key("1c 9c",rb"APP RETURN status=0x0*"+(b"0" if kind=="FILE" else b"7")+rb" root=restored")
            vm.capture_line(machine,work/(kind+".png"),"Hello from Sever" if kind=="FILE" else "Sever starts",exact=True)
            key("01 81",rb"DESKTOP READY")
            print("PASS",kind,"guest request, transfer, install and launch", flush=True)

        # Malformed data supplied on an independent disc must not replace the installed copy.
        delivery.mount(machine, delivery.medium(work/"imports",name,b"invalid"))
        vm.open_terminal(machine,serial)
        command("install /media/"+name,rb"Invalid Sever application")
        vm.vbox("storageattach",machine,"--storagectl","Native ISO","--port","0","--device","1",
                "--type","dvddrive","--medium","emptydrive")
        vm.vbox("controlvm",machine,"poweroff")
        serial = work/"reboot.log"
        vm.start(machine,vm.machine_info(machine),128,iso,serial,"headless",disk)
        vm.open_terminal(machine,serial)
        command("run /apps/"+name,rb"APP RETURN status=0x0*7 root=restored")
        vm.capture_line(machine, work/"reboot.png","Sever starts",exact=True)
        command("install hello.app",rb"Program disk is full")
        command("run /apps/old14.app",rb"APP RETURN status=0x0+ root=restored")
        crc = command("cat /home/keep.txt",rb"HOME READ crc=(0x[0-9a-f]+)")
        assert int(crc[1],16)==zlib.crc32(b"persistent")
        print("PASS cold boot without source, 4176-byte update, full disk, intact note and prior programs")
    finally:
        if vm.machine_info(machine)["VMState"] in {"running","paused","stuck","gurumeditation"}:
            vm.vbox("controlvm",machine,"poweroff")
        vm.vbox("unregistervm",machine)


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--iso", type=Path, default=vm.ISO)
    check(p.parse_args().iso.resolve())
