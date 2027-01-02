#!/usr/bin/env python3
"""
Unified artist & map asset pipeline CLI for rts_engine.
Subcommands:
  cook-model     <input.fbx> [out_name]
  cook-map       <out_name> [cook_map.py flags...]
  cook-icon      <input.svg> [out_name] [--size N] [--px-range R]
  cook-all       Cook all raw models and icons under content/
  validate       Verify content folder structure and trimsheet completeness
"""

import argparse
import os
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CONTENT = os.path.join(ROOT, "content")
TOOLS = os.path.join(ROOT, "tools")


def find_bin(name):
    exe_names = (name + ".exe", name) if os.name == "nt" else (name,)
    dirs = (
        os.path.join(ROOT, "build", "release"),
        os.path.join(ROOT, "build", "release", "Release"),
        os.path.join(ROOT, "build", "debug"),
        os.path.join(ROOT, "build", "debug", "Debug"),
    )
    for d in dirs:
        for exe in exe_names:
            p = os.path.join(d, exe)
            if os.path.isfile(p) and os.access(p, os.X_OK):
                return p
    found = shutil.which(name)
    if found:
        return found
    sys.stderr.write(f"error: binary '{name}' not found; build with `cmake --build --preset release`\n")
    sys.exit(1)


def run(cmd):
    print("+", " ".join(cmd))
    res = subprocess.run(cmd)
    if res.returncode != 0:
        sys.exit(res.returncode)


def cmd_cook_model(args):
    src = args.input if os.path.exists(args.input) else os.path.join(CONTENT, "models", "raw", args.input)
    name = args.out or os.path.splitext(os.path.basename(src))[0]
    if not name.endswith(".mesh"):
        name += ".mesh"
    dst = name if os.path.isabs(name) else os.path.join(CONTENT, "models", "cooked", name)
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    run([find_bin("cook_mesh"), src, dst])


def cmd_cook_map(args):
    name = args.out[:-5] if args.out.endswith(".hmap") else args.out
    dst = name if os.path.isabs(name) else os.path.join(CONTENT, "maps", "cooked", name)
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    run([sys.executable, os.path.join(TOOLS, "cook_map.py"), "--out", dst] + args.extra)


def cmd_cook_icon(args):
    src = args.input if os.path.exists(args.input) else os.path.join(CONTENT, "icons", "raw", args.input)
    name = args.out or os.path.splitext(os.path.basename(src))[0]
    if not name.endswith(".png"):
        name += ".png"
    dst = name if os.path.isabs(name) else os.path.join(CONTENT, "icons", "cooked", name)
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    run([find_bin("cook_msdf"), src, dst, str(args.size), str(args.px_range)])


def cmd_cook_all(_args):
    raw_models = os.path.join(CONTENT, "models", "raw")
    for fn in sorted(os.listdir(raw_models)) if os.path.isdir(raw_models) else []:
        if fn.lower().endswith(".fbx"):
            dst = os.path.join(CONTENT, "models", "cooked", os.path.splitext(fn)[0] + ".mesh")
            run([find_bin("cook_mesh"), os.path.join(raw_models, fn), dst])

    raw_icons = os.path.join(CONTENT, "icons", "raw")
    for fn in sorted(os.listdir(raw_icons)) if os.path.isdir(raw_icons) else []:
        if fn.lower().endswith(".svg"):
            dst = os.path.join(CONTENT, "icons", "cooked", os.path.splitext(fn)[0] + ".png")
            run([find_bin("cook_msdf"), os.path.join(raw_icons, fn), dst, "64", "8"])


def cmd_validate(_args):
    required = [
        "config", "ui", "ui/fonts",
        "maps/raw", "maps/cooked",
        "models/raw", "models/cooked",
        "materials/trimsheets",
        "icons/raw", "icons/cooked",
    ]
    ok = True
    for rel in required:
        p = os.path.join(CONTENT, rel)
        if not os.path.isdir(p):
            print(f"MISSING DIR: content/{rel}")
            ok = False

    ts_root = os.path.join(CONTENT, "materials", "trimsheets")
    if os.path.isdir(ts_root):
        for name in sorted(os.listdir(ts_root)):
            d = os.path.join(ts_root, name)
            if not os.path.isdir(d):
                continue
            files = set(os.listdir(d))
            has_diff = any(k in files for k in ("Diffuse.png", "Trimsheet1Diffuse.png", "albedo.png"))
            has_nrm = any(k in files for k in ("Normal.png", "Trimsheet1Normal.png", "normal.png"))
            has_rgh = any(k in files for k in ("Roughness.png", "Trimsheet1Roughness.png", "roughness.png"))
            status = "OK" if (has_diff and has_nrm and has_rgh) else "INCOMPLETE (fallback textures will be used)"
            print(f"trimsheet/{name}: {status}")

    print("validate:", "OK" if ok else "WARNINGS")
    sys.exit(0 if ok else 1)


def main():
    ap = argparse.ArgumentParser(prog="art_pipeline.py")
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("cook-model")
    p.add_argument("input")
    p.add_argument("out", nargs="?", default=None)
    p.set_defaults(fn=cmd_cook_model)

    p = sub.add_parser("cook-map")
    p.add_argument("out")
    p.add_argument("extra", nargs=argparse.REMAINDER)
    p.set_defaults(fn=cmd_cook_map)

    p = sub.add_parser("cook-icon")
    p.add_argument("input")
    p.add_argument("out", nargs="?", default=None)
    p.add_argument("--size", type=int, default=64)
    p.add_argument("--px-range", type=float, default=8.0)
    p.set_defaults(fn=cmd_cook_icon)

    p = sub.add_parser("cook-all")
    p.set_defaults(fn=cmd_cook_all)

    p = sub.add_parser("validate")
    p.set_defaults(fn=cmd_validate)

    args = ap.parse_args()
    args.fn(args)


if __name__ == "__main__":
    main()
