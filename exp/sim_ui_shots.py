#!/usr/bin/env python3
"""Capture simulator UI screens at several UI scales (headless).

Builds nothing: run `pio run -e simulator_readpico` first. Each target is a
separate process because CPYOS_SIM_START_AT is read once at setup.

    python3 exp/sim_ui_shots.py --scales 100,125 \
        --out artifacts/sim-ui-scale

The simulator writes BMP frames via CROSSPOINT_SIM_SCREENSHOTS; this script
renames them to PNG when Pillow is available (system python3 has it, the PIO
python does not).
"""
import argparse
import json
import os
import subprocess
import sys
import time

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
PROGRAM = os.path.join(ROOT, ".pio", "build", "simulator_readpico", "program")

TARGETS = [
    ("home", None),
    ("my_records", "my"),
    ("my_tools", "my"),
    ("my_settings", "my"),
    ("settings", "settings"),
    ("library", "library"),
    ("stats", "stats"),
    ("keyboard", "keyboard"),
]


def prepare_sd(sd, scale):
    settings = os.path.join(sd, ".crosspoint", "settings.json")
    os.makedirs(os.path.dirname(settings), exist_ok=True)
    data = {}
    if os.path.isfile(settings):
        with open(settings, encoding="utf-8") as f:
            data = json.load(f)
    data["uiScalePercent"] = scale
    data.setdefault("language", "EN")
    with open(settings, "w", encoding="utf-8") as f:
        json.dump(data, f)


def capture(sd, scale, target, start_at, out_path, settle=2.5):
    env = dict(os.environ)
    env["CPYOS_SIM_HEADLESS"] = "1"
    env["SDL_VIDEODRIVER"] = "dummy"
    env["CROSSPOINT_SIM_SD"] = sd
    env["CROSSPOINT_SIM_SCREENSHOTS"] = f"{int(settle * 1000)}:{out_path}"
    if start_at:
        env["CPYOS_SIM_START_AT"] = start_at
    if start_at == "my":
        env["CPYOS_SIM_MY_TAB"] = "2" if target.endswith("settings") else "1" if target.endswith("tools") else "0"
    proc = subprocess.Popen([PROGRAM], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    time.sleep(settle / 1000.0 + 2.0)
    proc.terminate()
    try:
        proc.wait(timeout=5)
    except subprocess.TimeoutExpired:
        proc.kill()


def to_png(path):
    try:
        from PIL import Image
    except ImportError:
        print("Pillow missing; leaving", path)
        return
    Image.open(path).convert("RGB").save(os.path.splitext(path)[0] + ".png")
    os.remove(path)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--scales", default="100,125")
    ap.add_argument("--sd", default="/tmp/cpyos_sim_sd")
    ap.add_argument("--out", default=os.path.join(ROOT, "artifacts", "sim-ui-scale"))
    args = ap.parse_args()
    if not os.path.isfile(PROGRAM):
        sys.exit("build simulator_readpico first: " + PROGRAM)
    os.makedirs(args.sd, exist_ok=True)
    for scale in [int(s) for s in args.scales.split(",")]:
        outdir = os.path.join(args.out, str(scale))
        os.makedirs(outdir, exist_ok=True)
        prepare_sd(args.sd, scale)
        for name, start_at in TARGETS:
            path = os.path.join(outdir, name + ".bmp")
            print(f"== {scale}% {name}")
            capture(args.sd, scale, name, start_at, path)
            to_png(path)


if __name__ == "__main__":
    main()
