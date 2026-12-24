#!/usr/bin/env python3
"""Make custom/dictionary.txt for the reader from Open English WordNet's JSON release.

    python tools/mkdict.py english-wordnet-2026-json.zip dictionary.txt

Get the zip from https://github.com/globalwordnet/english-wordnet/releases and copy dictionary.txt to the "custom"
folder of the SD card. Open English WordNet is under CC BY 4.0 and derived from
Princeton WordNet; the credit both ask for is the first line of the file, so leave it there if you pass the file on.

One line per word, sorted by bytes so the reader can find it with a binary search (main/textfind.h):

    word<TAB>base,base<TAB>n:meaning|v:meaning

"base" is what an irregular form comes from (went -> go). Regular endings are worked out on the reader.
"""
import json
import sys
import unicodedata
import zipfile

MAX_KEY = 44        # DC_WORD - 4
MAX_LINE = 2000     # DC_LINE is 2048
PER_POS = 4         # meanings kept for each part of speech
ORDER = "nvar"
CREDIT = ("# From Open English WordNet (https://github.com/globalwordnet/english-wordnet), CC BY 4.0, "
          "derived from Princeton WordNet (https://wordnet.princeton.edu). Shortened for this reader.")
PLAIN = {0x2018: "'", 0x2019: "'", 0x2010: "-", 0x2011: "-", 0x2013: "-", 0x2014: "-",
         0xE6: "ae", 0xC6: "ae", 0x153: "oe", 0x152: "oe", 0xDF: "ss", 0xF8: "o", 0xD8: "o", 0x142: "l", 0x141: "l"}


def key(word):
    """The same spelling dc_key() makes from a word on the page."""
    s = unicodedata.normalize("NFKD", word.translate(PLAIN)).lower()
    s = "".join(c for c in s if c.isascii() and (c.isalnum() or c in "'-. "))
    while s and not s[0].isalnum():
        s = s[1:]
    while s and not s[-1].isalnum():
        s = s[:-1]
    return s[:-2] if len(s) > 2 and s.endswith("'s") else s


def clean(text):
    return " ".join(text.replace("|", "/").split())


def load(path):
    entries, synsets = [], {}
    with zipfile.ZipFile(path) as z:
        for name in sorted(z.namelist()):
            base = name.rsplit("/", 1)[-1]
            if not base.endswith(".json") or base == "frames.json":
                continue
            data = json.loads(z.read(name).decode("utf-8"))
            (entries.append if base.startswith("entries") else synsets.update)(data)
    return entries, synsets


def build(entries, synsets):
    words, bases = {}, {}
    todo = [(w, e) for d in entries for w, e in d.items()]
    todo.sort(key=lambda t: (t[0] != t[0].lower(), t[0]))      # "time" before "Time", so its meanings come first
    for word, entry in todo:
        k = key(word)
        if not k or len(k) > MAX_KEY:
            continue
        for pos, part in entry.items():
            p = "a" if pos[0] == "s" else pos[0]
            if p not in ORDER:
                raise ValueError(f"unknown part of speech {pos!r} in {word!r}")
            have = words.setdefault(k, {}).setdefault(p, [])
            for sense in part.get("sense", []):
                text = clean(synsets[sense["synset"]]["definition"][0])
                if text not in have and len(have) < PER_POS:
                    have.append(text)
            for form in part.get("form", []):
                f = key(form)
                if f and f != k and len(f) <= MAX_KEY and k not in bases.setdefault(f, []):
                    bases[f].append(k)
    for k in [k for k in words if k.endswith("man") and "n" in words[k]]:       # women, gentlemen: not in the data
        if k[:-3] + "men" not in words:
            bases.setdefault(k[:-3] + "men", [k])
    lines = [CREDIT]                    # "#" sorts before every word, which all start with a letter or digit
    for k in sorted(set(words) | set(bases)):
        got = words.get(k, {})
        items = [f"{p}:{t}" for p in ORDER for t in got.get(p, [])]
        head = f"{k}\t{','.join(bases.get(k, [])[:3])}\t"
        while items and len((head + "|".join(items)).encode()) > MAX_LINE:
            items.pop()
        lines.append(head + "|".join(items))
    return lines


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    lines = build(*load(sys.argv[1]))
    data = ("\n".join(lines) + "\n").encode()
    with open(sys.argv[2], "wb") as f:
        f.write(data)
    print(f"{len(lines) - 1} words, {len(data)} bytes, longest line {max(len(l.encode()) for l in lines)}")


if __name__ == "__main__":
    main()
