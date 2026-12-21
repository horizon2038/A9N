"""Boot the x86_64 TLS and IPC test in place of Init, without a root filesystem."""

import argparse
import os
from pathlib import Path
import re
import selectors
import statistics
import subprocess
import tempfile
import time


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kernel", type=Path)
    parser.add_argument("loader", type=Path)
    parser.add_argument("firmware", type=Path, help="QEMU edk2 firmware directory")
    parser.add_argument("--no-fpu", action="store_true")
    parser.add_argument("--icount", action="store_true")
    parser.add_argument("--cpus", type=int, choices=(1, 2), default=2)
    args = parser.parse_args()

    with tempfile.TemporaryDirectory() as tmp:
        disk = build_disk(args, Path(tmp))
        command = [
            "qemu-system-x86_64", "-cpu", "max", "-machine", "q35",
            "-accel", "tcg,thread=single", "-smp", str(args.cpus), "-m", "512M",
            "-display", "none", "-monitor", "none", "-serial", "stdio", "-net", "none",
            "-no-reboot",
            "-drive", f"if=pflash,format=raw,readonly=on,file={args.firmware}/edk2-x86_64-code.fd",
            "-drive", f"if=pflash,format=raw,snapshot=on,file={args.firmware}/edk2-i386-vars.fd",
            "-drive", f"format=raw,snapshot=on,file={disk}",
        ]
        if args.icount:
            command.extend(["-icount", "shift=0,align=off,sleep=off"])
        output = boot(command)

    samples = [int(n, 16) / 10000 for n in re.findall(rb"IPC ticks/10000: ([a-f0-9]{16})", output)]
    if samples:
        print(f"TSC ticks/round trip: {statistics.median(samples):.3f} (median of {len(samples)} batches)")
    if len(samples) != 9 or b"TLS PASS" not in output:
        raise SystemExit(output[-1200:].decode(errors="replace"))
    if args.cpus == 2 and b"Remote TLS OK" not in output:
        raise SystemExit("SMP check did not run; use --cpus 1 for a UP kernel")
    print(f"TLS PASS ({args.cpus} CPU(s))")


def build_disk(args, tmp):
    guest = Path(__file__).resolve().parent
    script = guest.parents[1] / "doc/a9n-manual/examples/x86_64-hello/link.ld"
    obj, init, disk = tmp / "tls.o", tmp / "init.elf", tmp / "esp.img"
    subprocess.run(["nasm", "-f", "elf64", "-D", f"USE_FPU={int(not args.no_fpu)}",
                    guest / "x86_64-tls.asm", "-o", obj], check=True)
    subprocess.run(["ld.lld", "-static", "-T", script, "-o", init, obj], check=True)
    subprocess.run(["mformat", "-C", "-i", disk, "-T", "65536", "::"], check=True)
    subprocess.run(["mmd", "-i", disk, "::/EFI", "::/EFI/BOOT", "::/kernel"], check=True)
    for src, dest in [(args.loader, "EFI/BOOT/BOOTX64.EFI"), (args.kernel, "kernel/kernel.elf"),
                      (init, "kernel/init.elf")]:
        subprocess.run(["mcopy", "-i", disk, src, "::/" + dest], check=True)
    return disk


def boot(command):
    output = bytearray()
    with selectors.DefaultSelector() as selector, subprocess.Popen(
        command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT
    ) as vm:
        try:
            selector.register(vm.stdout, selectors.EVENT_READ)
            deadline = time.monotonic() + 60
            while time.monotonic() < deadline:
                if not selector.select(0.5):
                    continue
                data = os.read(vm.stdout.fileno(), 65536)
                if not data:
                    break
                output.extend(data)
                if any(marker in output for marker in (b"TLS PASS", b"TLS FAIL", b"FATAL FAULT")):
                    break
        finally:
            vm.terminate()
    return output


if __name__ == "__main__":
    main()
