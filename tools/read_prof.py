#!/usr/bin/env python3
# Reads the profiling build's apexp.bin off the calculator (RAM over dfu-util, read only) and prints it.
# Usage: tools/read_prof.py [ram_dump.bin]   (no argument: dumps 72 KB of RAM (stay inside the 220 KB SRAM region: a bigger read errored and the calculator then had wiped RAM) from 0x24000000 first)
import struct, subprocess, sys, tempfile, os
NAMES = ["phys", "scene", "sort", "fill", "push", "hud", "track", "car"]
if len(sys.argv) > 1:
    ram = open(sys.argv[1], "rb").read()
else:
    f = os.path.join(tempfile.mkdtemp(), "ram.bin")
    subprocess.run(["dfu-util", "-a", "1", "-s", "0x24000000:0x12000", "-U", f], check=True, capture_output=True)
    ram = open(f, "rb").read()
i = ram.find(struct.pack("<I", 0xEE0BDDBA))
assert i >= 0, "storage not found"
p = i + 4
while True:
    sz = struct.unpack_from("<H", ram, p)[0]
    if sz == 0: sys.exit("apexp.bin not found: run the profiling build first")
    name = ram[p + 2:ram.index(b"\0", p + 2)].decode()
    if name == "apexp.bin":
        body = ram[p + 2 + len(name) + 1:p + sz]
        break
    p += sz
magic, nxt, clock = struct.unpack_from("<III", body)
assert magic == 0x46525041
print(f"clock check: {clock} ms for 100M adds" + (f" -> ~{100000/clock:.0f} MHz" if clock else " (not run)"))
print("  #  key fps polys  " + " ".join(f"{n:>6}" for n in NAMES) + "   (ms a frame; scene = scene+track+car)")
n = min(nxt, 64)
for k in range(nxt - n, nxt):
    mode, fps, polys, *v = struct.unpack_from("<BBH8H", body, 12 + (k % 64) * 20)
    if mode == 255: print("---- app started"); continue
    if mode >= 5: print(f"{k:3d}  {mode:3d}  memory test: {v[5]} ms  (stack at 0x{v[0]:04x}{v[1]:04x})"); continue
    v[1] += v[6] + v[7]
    print(f"{k:3d}  {mode:3d} {fps:3d} {polys:5d}  " + " ".join(f"{x/10:6.1f}" for x in v))
