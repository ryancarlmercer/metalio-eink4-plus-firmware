#!/usr/bin/env python3
"""Make custom/dictionary.txt for the reader from Open English WordNet's JSON release.

    python tools/mkdict.py english-wordnet-2026-json.zip dictionary.txt

Get the zip from https://github.com/globalwordnet/english-wordnet/releases and copy dictionary.txt to the "custom"
folder of the SD card. Open English WordNet is under CC BY 4.0 and derived from
Princeton WordNet; the notice both ask for is at the top of the file, so leave it there if you pass the file on.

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
CREDIT = """\
Made from Open English WordNet (https://github.com/globalwordnet/english-wordnet), CC BY 4.0
(https://creativecommons.org/licenses/by/4.0/), which is derived from Princeton WordNet
(https://wordnet.princeton.edu). Changed: shortened and rearranged for the Metalio E-Ink4 Plus custom firmware.
Its licence:

This software and database is being provided to you, the LICENSEE, by
the Open English Wordnet team under the Creative Commons Attribution 4.0
International License (CC-BY 4.0).

Open English Wordnet 2026 Copyright 2026 by the Open English Wordnet team.

Permission to use, copy, modify and distribute this software and
database and its documentation for any purpose and without fee or
royalty is hereby granted, provided that you agree to comply with
the following copyright notice and statements, including the disclaimer,
and that the same appear on ALL copies of the software, database and
documentation, including modifications that you make for internal
use or for distribution.

WordNet 3.1 Copyright 2011 by Princeton University.  All rights reserved.

THIS SOFTWARE AND DATABASE IS PROVIDED "AS IS" AND PRINCETON
UNIVERSITY MAKES NO REPRESENTATIONS OR WARRANTIES, EXPRESS OR
IMPLIED.  BY WAY OF EXAMPLE, BUT NOT LIMITATION, PRINCETON
UNIVERSITY MAKES NO REPRESENTATIONS OR WARRANTIES OF MERCHANT-
ABILITY OR FITNESS FOR ANY PARTICULAR PURPOSE OR THAT THE USE
OF THE LICENSED SOFTWARE, DATABASE OR DOCUMENTATION WILL NOT
INFRINGE ANY THIRD PARTY PATENTS, COPYRIGHTS, TRADEMARKS OR
OTHER RIGHTS.

The name of Princeton University or Princeton may not be used in
advertising or publicity pertaining to distribution of the software
and/or database.  Title to copyright in this software, database and
any associated documentation shall at all times remain with
Princeton University and LICENSEE agrees to preserve same.
"""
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
    lines = [("# " + l).rstrip() for l in CREDIT.splitlines()]      # "#" sorts before every word: they start with a letter or digit
    notes = len(lines)
    for k in sorted(set(words) | set(bases)):
        got = words.get(k, {})
        items = [f"{p}:{t}" for p in ORDER for t in got.get(p, [])]
        head = f"{k}\t{','.join(bases.get(k, [])[:3])}\t"
        while items and len((head + "|".join(items)).encode()) > MAX_LINE:
            items.pop()
        lines.append(head + "|".join(items))
    return lines, notes


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    lines, notes = build(*load(sys.argv[1]))
    data = ("\n".join(lines) + "\n").encode()
    with open(sys.argv[2], "wb") as f:
        f.write(data)
    print(f"{len(lines) - notes} words, {len(data)} bytes, longest line {max(len(l.encode()) for l in lines)}")


if __name__ == "__main__":
    main()
