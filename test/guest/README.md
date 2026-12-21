# x86_64 TLS and IPC test

From the A9N root, with NASM, LLD, mtools, Python 3 and QEMU on PATH:

```sh
python3 test/guest/run-x86_64-tls.py /path/to/kernel.elf \
    ../out/x86_64-pc99-release/a9nloader/a9nloader-rs.efi /opt/homebrew/share/qemu
```

The firmware directory must contain `edk2-x86_64-code.fd` and `edk2-i386-vars.fd`.
Use `--cpus 1` for a UP kernel. The default requires both the local test and
the remote PCB check on CPU 1. The runner creates a temporary ESP and uses
snapshot drives; it does not boot or modify a Nanami disk.

The client and server share an address space on CPU 0. After 1,000 warm-up
round trips, each of nine batches times 10,000 blocking, empty CALL and
REPLY_RECEIVE pairs. No debug output or TLS probing runs in the timed loop.
Use `--no-fpu` to disable the FPU on both participants. Compare identical
options and alternate kernel order. `--icount` gives an instruction-based
virtual clock; neither mode measures real x86 hardware cycles.

The correctness phase checks user-written FS/GS on both sides, non-switching
syscalls, self and remote PCB access, GS-only configuration and the invalid
kernel call fault message. A failing kernel can still report timing data;
the test exits unsuccessfully if the checks fail or time out.
