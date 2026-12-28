#!/usr/bin/env python3
"""Boot the kernel in QEMU and collect its trace from the second serial port.

usage: run_kernel.py kernel.elf kernel64.elf trace.json
"""
import json
import re
import shutil
import subprocess
import sys


def symbols(elf):
    """Sorted (address, name) pairs of the kernel's functions."""
    out = subprocess.run(["nm", "-n", elf], capture_output=True, text=True, check=True)
    return [(int(a, 16), n) for a, t, n in
            (line.split() for line in out.stdout.splitlines() if len(line.split()) == 3)
            if t in "tT"]


def main():
    image, debug_elf, out = sys.argv[1:4]
    qemu = shutil.which("qemu-system-x86_64")
    if not qemu:
        sys.exit("qemu-system-x86_64 not found (apt install qemu-system-x86)")

    run = subprocess.run(
        [qemu, "-kernel", image, "-m", "64M", "-display", "none", "-no-reboot",
         "-serial", "stdio", "-serial", f"file:{out}",
         "-device", "isa-debug-exit,iobase=0xf4,iosize=0x04"],
        timeout=120)
    if run.returncode != 1:          # 1 = the kernel powered off cleanly
        sys.exit(f"kernel failed (qemu exit {run.returncode})")

    with open(out) as f:
        data = json.load(f)

    table = symbols(debug_elf)

    def resolve(match):
        rip = int(match[1], 16)
        base, name = max((s for s in table if s[0] <= rip), default=(rip, "?"))
        return f"in {name}+{rip - base:#x}"

    for event in data["events"]:
        if "detail" in event:
            event["detail"] = re.sub(r"rip=0x([0-9a-f]+)", resolve, event["detail"])
    with open(out, "w") as f:
        json.dump(data, f, indent=1)


if __name__ == "__main__":
    main()
