#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Write recipes for firmwares built the Felucca way: firmware/{hal,src,gen}, and a tools/build.py that compiles
one unity file ("-c", FW / "src" / "NAME.c") and the units of its O2_UNITS list, and makes its generated headers
in generate().

    discover.py REPO_DIR... [--out recipes/auto]

A repo it cannot read is reported and skipped. The recipe's prepare step runs the firmware's own generate().
"""
import argparse
import json
import re
import sys
from pathlib import Path

UNIT = re.compile(r'"-c",\s*(?:FW|SRC|ROOT)\s*/\s*"src"\s*/\s*"([\w.]+\.c)"')
O2_UNITS = re.compile(r'^O2_UNITS\s*=\s*\[([^\]]*)\]', re.M)   # more units, at -O2, under firmware/src
INCLUDE = re.compile(r'"-I(firmware/[\w/.-]+)"')
GENERATE = ("import runpy, sys; sys.argv = ['tools/build.py']; sys.path.insert(0, 'tools'); "
            "runpy.run_path('tools/build.py', run_name='enaga_fm1')['generate']()")


def folder_name(repo, taken):
    """8 characters, upper case, unique: the app's folder on the card"""
    base = re.sub(r'[^A-Z0-9]', '', repo.split('_', 1)[-1].upper()) or "FW"
    name, n = base[:8], 2
    while name in taken:
        name = f"{base[:8 - len(str(n))]}{n}"
        n += 1
    taken.add(name)
    return name


def recipe(repo, taken):
    build = repo / "tools" / "build.py"
    if not build.exists():
        return None, "no tools/build.py"
    text = build.read_text(errors="replace")
    units = list(dict.fromkeys(u for u in UNIT.findall(text) if "loader" not in u))
    if len(units) != 1:
        return None, f"{len(units)} units"
    if not (repo / "firmware" / "hal" / "fm1_isr.S").exists():
        return None, "no firmware/hal/fm1_isr.S"
    include = list(dict.fromkeys(["firmware/hal", "firmware/src", *INCLUDE.findall(text), "firmware/gen",
                                  "build/gen"]))
    extra = [u for m in O2_UNITS.findall(text) for u in re.findall(r'"([\w/.-]+\.c)"', m)]
    r = {"name": repo.name.split("_", 1)[-1][:23], "folder": folder_name(repo.name, taken),
         "source": repo.name, "units": [f"firmware/src/{u}" for u in [units[0], *extra]], "include": include,
         "defines": {"FELUCCA_ID": '"FM-1_990"', "APP_VER": '"0.0"'},
         "entry": "fm1_cstart", "isr_files": ["firmware/hal/fm1_isr.S"]}
    if re.search(r'^def generate\(\)', text, re.M):
        r["prepare"] = [["python3", "-c", GENERATE]]
    return r, None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("repos", nargs="+")
    ap.add_argument("--out", default=str(Path(__file__).resolve().parent.parent / "recipes" / "auto"))
    args = ap.parse_args()
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    taken, made = set(), 0
    for d in map(Path, args.repos):
        r, why = recipe(d, taken)
        if not r:
            print(f"skip {d.name}: {why}")
            continue
        (out / f"{d.name}.json").write_text(json.dumps(r, indent=2) + "\n")
        made += 1
    print(f"{made} recipes in {out}")


if __name__ == "__main__":
    sys.exit(main())
