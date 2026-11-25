#!/usr/bin/env python3
"""Capture secondary screens (detail/list pages) at one UI scale.

Complements exp/ui_scale_shots.py: that script covers the top-level surfaces,
this one pushes into the pages behind CONFIRM so the coordinate contract is
checked on detail layouts too.

  ~/.platformio/penv/bin/python exp/extended_ui_shots.py --scale 125
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from ui_scale_shots import Dev  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RAW_ROOT = os.path.join(ROOT, "artifacts", "ui-scale")

STEPS = [
    ("26_jjwxc_cache", ["CMD:HOME", "CMD:JJCACHEUI"]),
    ("27_dict", ["CMD:HOME", "CMD:DICT"]),
    ("28_browser_menu", ["CMD:HOME", "CMD:BFIXTURE", "CMD:BMENU"]),
    ("29_browser_bookmarks", ["CMD:HOME", "CMD:BFIXTURE", "CMD:BBOOKMARKS"]),
    ("30_stats_detail", ["CMD:HOME", "CMD:STATS", "CMD:CONFIRM"]),
    ("31_plugins_detail", ["CMD:HOME", "CMD:PLUGINS", "CMD:CONFIRM"]),
    ("32_appvis_detail", ["CMD:HOME", "CMD:APPVIS", "CMD:CONFIRM"]),
]


def main():
    scale = 125
    if "--scale" in sys.argv:
        scale = int(sys.argv[sys.argv.index("--scale") + 1])
    d = Dev()
    try:
        d.send("CMD:NOSLEEP 1", 0.8)
        d.send(f"CMD:UISCALE {scale}", 1.5)
        outdir = os.path.join(RAW_ROOT, str(scale))
        os.makedirs(outdir, exist_ok=True)
        for name, commands in STEPS:
            print(f"-- {name}")
            for cmd in commands[:-1]:
                d.push(cmd)
            d.push(commands[-1], timeout=20.0)
            d.send("", 2.0)
            d.shot(os.path.join(outdir, name + ".bin"))
        d.send("CMD:HOME", 1.0)
    finally:
        d.send("CMD:UISCALE 100", 1.0)
        d.send("CMD:NOSLEEP 0", 0.5)
        d.ser.close()


if __name__ == "__main__":
    main()
