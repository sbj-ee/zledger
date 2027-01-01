#!/usr/bin/env python3
"""Build the lining/tabular money variant of EB Garamond (vertex's fonts-ebgaramond).

Remaps the digits 0-9 in every cmap subtable to the font's own *.tablining
glyphs (lining, tabular figures), then renames the family. EB Garamond is
under the SIL OFL 1.1; the bold face declares the Reserved Font Name
"EB Garamond", so the modified version uses a new family name.
"""
import sys
from fontTools.ttLib import TTFont

DIGITS = dict(zip(map(ord, "0123456789"),
                  ["zero", "one", "two", "three", "four", "five", "six", "seven", "eight", "nine"]))
FAMILY = "zledger Figures"

def set_name(name, nid, value):
    for pid, eid, lid in ((3, 1, 0x409), (1, 0, 0)):
        name.setName(value, nid, pid, eid, lid)

def build(src, dst, style):
    f = TTFont(src)
    order = set(f.getGlyphOrder())
    targets = {}
    for cp, base in DIGITS.items():
        t = base + ".tablining"
        if t not in order:
            sys.exit(f"{src}: missing {t}")
        targets[cp] = t
    for table in f["cmap"].tables:
        if table.isUnicode():
            for cp, t in targets.items():
                if cp in table.cmap:
                    table.cmap[cp] = t
    ps = FAMILY.replace(" ", "") + "-" + style
    full = FAMILY if style == "Regular" else f"{FAMILY} {style}"
    name = f["name"]
    set_name(name, 1, FAMILY)
    set_name(name, 2, style)
    set_name(name, 3, f"zledger: {ps}; lining tabular figures from EB Garamond")
    set_name(name, 4, full)
    set_name(name, 6, ps)
    set_name(name, 16, FAMILY)
    set_name(name, 17, style)
    f.save(dst)
    print("wrote", dst)

if __name__ == "__main__":
    build(sys.argv[1], sys.argv[2], sys.argv[3])
