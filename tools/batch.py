#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Port many firmwares and try each on Enaga's emulator; a table of what happened.

    ENAGA_EMULATOR=... batch.py RECIPES_DIR REPOS_DIR [-j 8] [--no-test] [--only NAME...] [--out build/batch]

Each recipe RECIPES_DIR/REPO.json is built from REPOS_DIR/REPO. Results: OUT/results.json and OUT/results.md;
each app's port log in build/FOLDER/port.log, its screen in build/FOLDER/build/frame.png.
"""
import argparse
import json
import os
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def last_error(log):
    lines = [l for l in log.splitlines() if re.search(r'error|Error|failed|Traceback|No such', l)]
    return (lines[-1] if lines else log.strip().splitlines()[-1] if log.strip() else "")[:160]


def port(recipe, repo):
    r = json.loads(recipe.read_text())
    app = ROOT / "build" / r["folder"]
    p = subprocess.run([sys.executable, "-B", str(ROOT / "tools" / "port.py"), str(recipe), str(repo)],
                       capture_output=True, text=True, timeout=1800)
    app.mkdir(parents=True, exist_ok=True)
    log = p.stdout + p.stderr
    (app / "port.log").write_text(log)
    stage = "built" if p.returncode == 0 and (app / "build" / f"{r['folder']}.ENA").exists() else (
        "prepare" if "prepare failed" in log else "preprocess" if "-E" in log and "CalledProcessError" in log
        else "link" if "undefined reference" in log else "compile")
    return r, app, stage, ("" if stage == "built" else last_error(log))


def smoke(app):
    out = app / "build" / "smoke.json"
    out.unlink(missing_ok=True)
    try:
        subprocess.run([sys.executable, "-B", str(ROOT / "tests" / "emulate_app.py"), str(app), "--boot-ms", "3000",
                        "--gap-ms", "300", "--json", str(out)], capture_output=True, text=True, timeout=2400)
    except subprocess.TimeoutExpired:
        return {"verdict": "timeout"}
    if not out.exists():
        return {"verdict": "test failed"}
    res = json.loads(out.read_text())
    px = [int(m) for l in res.get("log", []) for m in re.findall(r'px (\d+)', l)]
    held = [res.get("pad 1 held", [0, 0]), res.get("STEP 1 held", [0, 0])]
    if not res.get("app_running") or res.get("crash"):
        res["verdict"] = "crash"
    elif not px or max(px) == 0:
        res["verdict"] = "no screen"
    elif max(h[1] for h in held) < 0.001:
        res["verdict"] = "screen, silent"
    else:
        res["verdict"] = "screen and sound"
    return res


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("recipes")
    ap.add_argument("repos")
    ap.add_argument("-j", type=int, default=8)
    ap.add_argument("--no-test", action="store_true")
    ap.add_argument("--only", nargs="*")
    ap.add_argument("--out", default=str(ROOT / "build" / "batch"))
    args = ap.parse_args()
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    recipes = sorted(Path(args.recipes).glob("*.json"))
    if args.only:
        recipes = [r for r in recipes if r.stem in args.only]

    def one(recipe):
        try:
            r, app, stage, err = port(recipe, Path(args.repos) / recipe.stem)
        except subprocess.TimeoutExpired:
            return {"repo": recipe.stem, "stage": "timeout"}
        row = {"repo": recipe.stem, "folder": r["folder"], "stage": stage, "error": err}
        if stage == "built" and not args.no_test:
            row.update(smoke(app))
        print(f"{recipe.stem}: {row.get('verdict', stage)} {err}", flush=True)
        return row

    with ThreadPoolExecutor(args.j) as pool:
        rows = list(pool.map(one, recipes))
    (out / "results.json").write_text(json.dumps(rows, indent=1))
    md = ["| repo | app | result | pad 1 (Hz, peak) | STEP 1 (Hz, peak) | note |", "| --- | --- | --- | --- | --- | --- |"]
    for r in rows:
        md.append(f"| {r['repo']} | {r.get('folder', '')} | {r.get('verdict', r['stage'])} | {r.get('pad 1 held', '')} "
                  f"| {r.get('STEP 1 held', '')} | {r.get('error') or r.get('crash') or ''} |")
    counts = {}
    for r in rows:
        k = r.get("verdict", r["stage"])
        counts[k] = counts.get(k, 0) + 1
    md.append("")
    md += [f"- {k}: {v}" for k, v in sorted(counts.items(), key=lambda kv: -kv[1])]
    (out / "results.md").write_text("\n".join(md) + "\n")
    print("\n".join(md[-len(counts):]))


if __name__ == "__main__":
    sys.exit(main())
