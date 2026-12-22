"""Build an otadata sector that selects a boot slot, from a dump of the current otadata.

    python -m esptool --port COM13 --after no-reset read-flash 0xd000 0x2000 otad.bin
    python otasel.py otad.bin otanew.bin [--slot 1]
    python -m esptool --port COM13 --after no-reset write-flash <address printed> otanew.bin

ESP-IDF picks the boot slot from the valid otadata entry with the highest sequence number:
slot = (seq - 1) % 2. An entry is valid when crc == zlib.crc32(seq as 4 LE bytes, 0xffffffff).
The new entry overwrites the OLDER of the two sectors, so the current one stays as a fallback.
The state field is left 0xffffffff (UNDEFINED), which a bootloader without rollback ignores.
"""
import argparse, struct, zlib

ap = argparse.ArgumentParser()
ap.add_argument("current"); ap.add_argument("out")
ap.add_argument("--slot", type=int, default=1, choices=(0, 1))
a = ap.parse_args()
d = open(a.current, "rb").read()

def entry(o):
    seq, = struct.unpack_from("<I", d, o); crc, = struct.unpack_from("<I", d, o + 28)
    ok = seq != 0xffffffff and crc == zlib.crc32(struct.pack("<I", seq), 0xffffffff)
    return seq if ok else 0

s0, s1 = entry(0), entry(0x1000)
cur = max(s0, s1)
new = cur + 1
while (new - 1) % 2 != a.slot:
    new += 1
sector = 0 if s0 <= s1 else 1
e = struct.pack("<I", new) + b"\xff" * 20 + struct.pack("<I", 0xffffffff) + struct.pack("<I", zlib.crc32(struct.pack("<I", new), 0xffffffff))
open(a.out, "wb").write(e + b"\xff" * (0x1000 - len(e)))
print(f"otadata seq {s0}/{s1} -> write seq {new} (slot {(new - 1) % 2}) at sector {sector}")
print(hex(0xd000 + sector * 0x1000))
