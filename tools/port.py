#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Build an FM-1 firmware into an Enaga app that runs it on the virtual FM-1.

    port.py RECIPE FIRMWARE_DIR [--enaga ENAGA_DIR] [--out OUT_DIR]

RECIPE (recipes/*.json) says how the firmware builds: its compile units, include folders and defines, its start
function, and the assembly files holding its interrupt wrappers. Each unit is preprocessed with Enaga's GCC, its
hardware accesses rewritten (rewrite.py), and the result built by Enaga's own app builder with the runtime
(runtime/). Symbols the firmware's linker script would have given (section bounds, stack ends) become empty arrays.
"""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
sys.path.insert(0, str(HERE))
import rewrite  # noqa: E402

# The C library's names, renamed in the firmware: its own libc.c would clash with Enaga's runtime. A firmware that
# has none gets Enaga's through the weak fallbacks in runtime/vfm1_libc.c.
LIBC = ["memcpy", "memset", "memcmp", "memmove", "strlen", "strcmp", "strncmp", "strcpy", "strncpy", "strchr",
        "strrchr", "strcat", "strncat", "strstr", "abs", "labs", "atoi", "qsort", "rand", "srand", "puts",
        "snprintf", "sprintf", "vsnprintf", "printf"]
FW_FLAGS = ["-std=gnu11", "-w", "-Wno-error", "-fno-strict-aliasing"]


def preprocess(gcc, fw, unit, recipe):
    cmd = [str(gcc), "-E", "-P", "-march=c674x", "-mlittle-endian", "-ffreestanding", "-std=gnu11",
           f"-I{ROOT / 'runtime'}", *[f"-I{fw / d}" for d in recipe.get("include", [])],
           *[f"-D{k}={v}" if v is not None else f"-D{k}" for k, v in recipe.get("defines", {}).items()],
           *[f"-D{n}=fw_{n}" for n in LIBC],
           str(fw / unit)]
    return subprocess.run(cmd, check=True, capture_output=True, text=True, cwd=fw).stdout


def isr_stubs(fw, recipe):
    """C stand-ins for the firmware's assembly interrupt wrappers: FM1_ISR name, handler."""
    lines = ["/* made by tools/port.py: the firmware's interrupt wrappers, as plain calls (FM1_ISR_F: with a frame of",
             " * the interrupted registers, r0-r3, reti, rets, psr, all zero here) */", "#include <stdint.h>"]
    for f in recipe.get("isr_files", []):
        for macro, name, handler in re.findall(r'^\s*(FM1_ISR\w*)\s+(\w+)\s*,\s*(\w+)', (fw / f).read_text(), re.M):
            if macro.endswith("_F"):
                lines.append(f"extern void {handler}(uint32_t *frame);\n"
                             f"void {name}(void) {{ uint32_t frame[8] = {{0}}; {handler}(frame); }}")
            else:
                lines.append(f"extern void {handler}(void);\nvoid {name}(void) {{ {handler}(); }}")
    return "\n".join(lines) + "\n"


def link_symbols(names):
    lines = ["/* made by tools/port.py: what the firmware's linker script defined, as empty arrays */",
             "#include <stdint.h>", "uint32_t vfm1_link_empty[4] __attribute__((aligned(8)));"]
    for n in sorted(names):
        lines.append(f'extern uint32_t {n}[] __attribute__((alias("vfm1_link_empty")));')
    return "\n".join(lines) + "\n"


def build(enaga, app):
    r = subprocess.run([sys.executable, str(enaga / "tools" / "build_app.py"), str(app),
                        "-o", str(app / "build" / (app.name + ".ENA"))],
                       capture_output=True, text=True, cwd=enaga)
    return r.returncode, r.stdout + r.stderr


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("recipe")
    ap.add_argument("firmware")
    ap.add_argument("--enaga", default=os.environ.get("ENAGA", str(Path.home() / "workspace" / "enaga")))
    ap.add_argument("--out", default=str(ROOT / "build"))
    args = ap.parse_args()
    recipe = json.loads(Path(args.recipe).read_text())
    fw, enaga = Path(args.firmware).resolve(), Path(args.enaga).resolve()
    gcc = enaga / "tools" / "tic6x" / "bin" / "tic6x-elf-gcc"
    app = Path(args.out).resolve() / recipe["folder"]
    if app.exists():
        shutil.rmtree(app)
    app.mkdir(parents=True)

    for command in recipe.get("prepare", []):          # the firmware's own generators (fonts, tables), in its folder
        r = subprocess.run([sys.executable if a == "python3" else a for a in command], cwd=fw,
                           capture_output=True, text=True)
        if r.returncode:
            print(r.stdout + r.stderr)
            raise SystemExit(f"prepare failed: {' '.join(command)}")
    report = []
    units = []
    for i, unit in enumerate(recipe["units"]):
        text = preprocess(gcc, fw, unit, recipe)
        for pattern, replacement in recipe.get("replace", []):   # what the rewrite cannot see: checks on FM-1 addresses
            text, n = re.subn(pattern, replacement, text)
            if not n:
                raise SystemExit(f"{unit}: replace matched nothing: {pattern}")
        text, n1 = rewrite.rewrite_casts(text, rewrite.CAST)
        text, n2 = rewrite.rewrite_casts(text, rewrite.LITERAL_CAST)
        text = rewrite.rewrite_asm(text, report, unit)
        text = rewrite.strip_sections(text)
        name = f"fw_{i}_{Path(unit).stem}.c"
        (app / name).write_text('#include "vfm1_io.h"\n' + text)
        units.append(name)
        print(f"{unit}: {n1 + n2} hardware accesses rewritten")
    for line in report:
        print("not rewritten:", line)
    (app / "fw_isr.c").write_text(isr_stubs(fw, recipe))
    (app / "fw_entry.c").write_text(f"/* made by tools/port.py */\nextern void {recipe['entry']}(void);\n"
                                    f"void vfm1_firmware_entry(void) {{ {recipe['entry']}(); }}\n")
    for f in (ROOT / "runtime").iterdir():
        if f.suffix in (".c", ".cpp", ".h"):
            shutil.copyfile(f, app / f.name)
    manifest = {"enaga": "0.6.0", "apps": [{
        "folder": recipe["folder"], "name": recipe["name"], "kind": "instrument",
        "summary": f"{recipe['name']}, an FM-1 firmware, on the virtual FM-1.",
        "description": "Built from the firmware's own source by enaga-fm1.",
        "build": {"gcc": {**{u: FW_FLAGS for u in units}, "fw_isr.c": FW_FLAGS, "fw_links.c": FW_FLAGS}}}]}

    links = set()
    for attempt in range(3):
        (app / "fw_links.c").write_text(link_symbols(links))
        (app / "enaga-app.json").write_text(json.dumps(manifest, indent=2))
        code, out = build(enaga, app)
        if code == 0:
            print(out.strip().splitlines()[-1] if out.strip() else "built")
            print(f"app: {app / 'build' / (app.name + '.ENA')}")
            return 0
        missing = set(re.findall(r"undefined reference to `([^']+)'", out))
        texts = "".join((app / u).read_text() for u in units)
        new = {m for m in missing if m not in links and
               (m.startswith("_") or re.search(r"\b" + re.escape(m) + r"\s*\[\s*\]", texts))}
        if not new:
            print(out[-6000:])
            if missing:
                print("missing:", ", ".join(sorted(missing)))
            return 1
        links |= new
        print("linker symbols given as empty arrays:", ", ".join(sorted(new)))
    print(out[-6000:])
    return 1


if __name__ == "__main__":
    sys.exit(main())
