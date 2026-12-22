"""Decode and compare the CPU memory-attribute tables (PMA + PMP) of two firmwares.

usage: python pma_compare.py stock-pma.log app.log

Both logs contain lines:
  PMA <i> cfg=0x........ addr=0x........
  PMPCFG <i> 0x........
  PMPADDR <i> 0x........
If a log has the table twice, the last copy wins.

PMA cfg bits (ESP-IDF riscv/csr.h): EN=0, X=2, W=3, R=4, NONCACHEABLE=27, L(lock)=29,
mode=bits 31:30 (0 off, 1 TOR, 2 NA4, 3 NAPOT). Addresses are stored >>2, like PMP.
The lowest-numbered matching enabled entry decides.
"""
import re, sys

PROBES = [
    (0x40000020, "flash code (app IROM start)"),
    (0x40390020, "flash rodata (stock DROM start)"),
    (0x40000020 + 0x380000, "flash, deep in stock IROM"),
    (0x2F000000, "internal RAM (IRAM)"),
    (0x2F800000, "ROM"),
    (0xA0000020, "flash, uncached alias"),
    (0x50000000, "PSRAM"),
]
MODES = {0: "OFF", 1: "TOR", 2: "NA4", 3: "NAPOT"}


def load(path):
    pma, pcfg, paddr = {}, {}, {}
    for line in open(path, encoding="utf-8", errors="replace"):
        m = re.search(r"PMA (\d+) cfg=(0x[0-9a-fA-F]+|ERR) addr=(0x[0-9a-fA-F]+|ERR)", line)
        if m:
            pma[int(m.group(1))] = (int(m.group(2), 16) if m.group(2) != "ERR" else None,
                                    int(m.group(3), 16) if m.group(3) != "ERR" else None)
        m = re.search(r"PMPCFG (\d+) (0x[0-9a-fA-F]+)", line)
        if m: pcfg[int(m.group(1))] = int(m.group(2), 16)
        m = re.search(r"PMPADDR (\d+) (0x[0-9a-fA-F]+)", line)
        if m: paddr[int(m.group(1))] = int(m.group(2), 16)
    return pma, pcfg, paddr


def napot(a):
    ones = 0
    while a >> ones & 1: ones += 1
    size = 1 << (ones + 3)
    base = (a & ~((1 << ones) - 1)) << 2
    return base, base + size


def pma_ranges(pma):
    out, prev = [], 0
    for i in range(16):
        cfg, a = pma.get(i, (None, None))
        if cfg is None or a is None:
            out.append((i, None, None, None, "missing")); continue
        mode = cfg >> 30 & 3
        top = (a << 2) & 0xFFFFFFFF
        if mode == 1:   lo, hi = prev, top
        elif mode == 2: lo, hi = top, top + 4
        elif mode == 3: lo, hi = napot(a)
        else:           lo, hi = None, None
        prev = top
        out.append((i, cfg, lo, hi, MODES[mode]))
    return out


def attrs(cfg):
    if cfg is None: return "?"
    s = ("R" if cfg >> 4 & 1 else "-") + ("W" if cfg >> 3 & 1 else "-") + ("X" if cfg >> 2 & 1 else "-")
    s += "  " + ("UNCACHED" if cfg >> 27 & 1 else "cacheable")
    s += "  " + ("LOCKED" if cfg >> 29 & 1 else "unlocked")
    s += "  " + ("en" if cfg & 1 else "DISABLED")
    return s


def match(ranges, addr):
    for i, cfg, lo, hi, mode in ranges:
        if cfg is not None and cfg & 1 and lo is not None and lo <= addr < hi:
            return i, cfg, lo, hi
    return None


def show_table(name, ranges):
    print(f"--- {name}: PMA entries")
    for i, cfg, lo, hi, mode in ranges:
        if cfg is None:
            print(f"  {i:2}  (not read)"); continue
        rng = f"0x{lo:08x}-0x{hi:08x}" if lo is not None else "-" * 21
        print(f"  {i:2}  cfg=0x{cfg:08x} {mode:5} {rng}  {attrs(cfg)}")


def main():
    data = {n: load(p) for n, p in (("stock", sys.argv[1]), ("app", sys.argv[2]))}
    ranges = {n: pma_ranges(d[0]) for n, d in data.items()}
    for n in ("stock", "app"):
        show_table(n, ranges[n])
    print("\n--- which PMA entry wins, per address (lowest matching entry decides)")
    print(f"  {'address':10}  {'what':30}  {'stock':42}  app")
    for addr, what in PROBES:
        cells = []
        for n in ("stock", "app"):
            m = match(ranges[n], addr)
            cells.append(f"#{m[0]} {attrs(m[1])}" if m else "no entry (default)")
        flag = "   <-- differs" if cells[0] != cells[1] else ""
        print(f"  0x{addr:08x}  {what:30}  {cells[0]:42}  {cells[1]}{flag}")
    print("\n--- PMP registers that differ")
    any_diff = False
    for kind, idx in (("pmpcfg", 1), ("pmpaddr", 2)):
        s, a = data["stock"][idx], data["app"][idx]
        for i in sorted(set(s) | set(a)):
            if s.get(i) != a.get(i):
                any_diff = True
                fs = f"0x{s[i]:08x}" if i in s else "-"
                fa = f"0x{a[i]:08x}" if i in a else "-"
                print(f"  {kind}{i:<3} stock={fs}  app={fa}")
    if not any_diff:
        print("  none")


if __name__ == "__main__":
    main()
