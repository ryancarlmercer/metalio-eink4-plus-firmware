"""Diff the stock-firmware register dump against the custom-app dump.

usage: python compare.py stock.log app.log

Both logs contain lines like:  DUMP 0x2c000000 0000000f 00000000 ...
Register names come from the ESP-IDF v6.1.1 headers for the ESP32-S31.
"""
import os, re, sys

IDF = os.path.expanduser(r"E:/Claude/tools/esp/esp-idf-v6.1.1/components/soc/esp32s31/register/soc")
BASES = {"DR_REG_CACHE_BASE": 0x2C000000, "DR_REG_FLASH_SPI0_BASE": 0x20500000,
         "DR_REG_HP_SYS_CLKRST_BASE": 0x20587000}
HEADERS = ["cache_reg.h", "spi_mem_c_reg.h", "hp_sys_clkrst_reg.h"]


def load_names():
    names = {}
    pat = re.compile(r"#define (\w+_REG) \((DR_REG_\w+_BASE) \+ (0x[0-9a-fA-F]+)\)")
    for h in HEADERS:
        try:
            for m in pat.finditer(open(os.path.join(IDF, h), encoding="utf-8", errors="replace").read()):
                if m.group(2) in BASES:
                    names[BASES[m.group(2)] + int(m.group(3), 16)] = m.group(1)
        except FileNotFoundError:
            pass
    return names


def load_dump(path):
    regs = {}
    for line in open(path, encoding="utf-8", errors="replace"):
        m = re.search(r"DUMP (0x[0-9a-fA-F]{8})((?: [0-9a-fA-F]{8})+)", line)
        if m:
            a = int(m.group(1), 16)
            for i, v in enumerate(m.group(2).split()):
                regs[a + 4 * i] = int(v, 16)
    return regs


def block(a):
    for name, base in BASES.items():
        if base <= a < base + 0x400:
            return name.replace("DR_REG_", "").replace("_BASE", "")
    return "?"


def main():
    stock, app = load_dump(sys.argv[1]), load_dump(sys.argv[2])
    names = load_names()
    common = sorted(set(stock) & set(app))
    if not common:
        sys.exit("no overlapping DUMP lines found; check both logs")
    diffs = [a for a in common if stock[a] != app[a]]
    print(f"{len(common)} registers compared, {len(diffs)} differ\n")
    print(f"{'block':16} {'address':10} {'register':44} {'stock':>10} {'app':>10}  changed bits")
    for a in diffs:
        x = stock[a] ^ app[a]
        bits = ",".join(str(b) for b in range(32) if x >> b & 1)
        print(f"{block(a):16} 0x{a:08x} {names.get(a, '?'):44} {stock[a]:08x}   {app[a]:08x}  {bits}")


if __name__ == "__main__":
    main()
