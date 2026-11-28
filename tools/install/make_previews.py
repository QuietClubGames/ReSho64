#!/usr/bin/env python3
"""
Make the Widescreen page's preview pictures on the player's PC: the step Setup runs after installing.

    python tools/install/make_previews.py --exe "D:/Games/ReSho 64/ReSho64.exe" --roms "D:/Games/ReSho 64/roms" --dest "D:/Games/ReSho 64/previews"

Runs five short fights without a window (both sides played by the computer, the same way every time) and, at
the moment of each kind of full-screen picture, has the game save a small 16:9 picture of it for every
widescreen choice (video.cpp, make_preview). They are made from the player's own ROMs, like the game itself,
and never shipped. If anything goes wrong the game still works; the Widescreen page just shows no pictures.
"""
import argparse
import concurrent.futures
import os
import shutil
import subprocess
import sys

NO_WINDOW = getattr(subprocess, "CREATE_NO_WINDOW", 0)

# (fighter 1, version 1, fighter 2, version 2, [(preview, frame)]): a two-player match, both sides the
# computer. Fighters by the game's number (0 Haohmaru, 1 Nakoruru, 3 Ukyo, 4 Galford, 5 Hanzo, 6 Kazuki,
# 9 Shiki, 2 Genjuro, 10 Rimururu); versions 0 Shura, 1 Rasetsu. The frames were picked by eye (2026-11-26).
FIGHTS = [
    (3, 1, 4, 1, [("sides", 2200), ("hud", 6116), ("other", 6152), ("super", 6290)]),   # Ukyo v Galford
    (0, 0, 1, 1, [("round", 6830), ("end", 6866)]),                                       # Haohmaru v Nakoruru
    (5, 1, 6, 0, [("clash", 3078)]),                                                       # Hanzo v Kazuki
    (9, 0, 2, 0, [("decided", 7492)]),                                                     # Shiki v Genjuro
    (10, 1, 2, 0, [("background", 8752)]),                                                 # Rimururu v Genjuro
]


def script(v1, v2):
    """The buttons pressed: coins and starts, the versions on the select screen, then A now and then."""
    ev = {1800: ["coin1"], 1820: ["coin2"], 1900: ["p1start"], 1930: ["p2start"]}
    for f in (2070, 2300, 2500, 2700):
        ev[f] = ["p1b1", "p2b1"]
    turn = (["p1right"] if v1 == 1 else []) + (["p2right"] if v2 == 0 else [])
    if turn:
        ev[2250] = turn
    f = 3000
    while f < 9000:
        ev[f] = ["p1start"]
        ev[f + 150] = ["p1b1"]
        f += 300
    steps = {}
    for f, n in ev.items():
        steps[f] = ",".join(n)
        steps.setdefault(f + 6, "")
    return ";".join("%d=%s" % (k, steps[k]) for k in sorted(steps))


def run(exe, roms, dest, fight, log):
    f1, v1, f2, v2, shots = fight
    tag = "fight_%d_%d" % (f1, f2)
    sp = os.path.join(dest, tag + ".txt")
    with open(sp, "w") as fh:
        fh.write(script(v1, v2))
    pokes = ["1700-999999:1F802011=03", "1700-999999:1F802047=01",
             "2030-2110:8006A863=%02X" % f1, "2030-2110:8006A867=%02X" % f2]
    env = dict(os.environ, SAMS64_POKE=";".join(pokes))
    last = max(fr for _, fr in shots) + 4
    args = [exe, "--headless", "--no-sound", "--bios", "brom1.bin", "--roms", roms, "--frames", str(last), "--input-script", "@" + sp,
            "--preview-dir", dest, "--preview-at", ",".join("%s@%d" % s for s in shots)]
    try:
        p = subprocess.run(args, cwd=os.path.dirname(exe), env=env, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
                           text=True, errors="replace", creationflags=NO_WINDOW, timeout=900)
        made = [l for l in p.stderr.splitlines() if l.startswith("[preview]")]
        log("%s: exit %d, %d pictures" % (tag, p.returncode, len(made)))
    except Exception as e:                      # never fatal: the game works without its previews
        log("%s: %s" % (tag, e))
    finally:
        try:
            os.remove(sp)
        except OSError:
            pass


def make(exe, roms, dest, log=print):
    """The fights are run by a copy of the game in a folder of its own, so a settings.ini the player already has
    (other arcade settings, another region) can't change how they go."""
    os.makedirs(dest, exist_ok=True)
    tmp = os.path.join(os.path.dirname(dest), "_previews_tmp")
    shutil.rmtree(tmp, ignore_errors=True)
    os.makedirs(tmp)
    try:
        copy = os.path.join(tmp, os.path.basename(exe))
        shutil.copyfile(exe, copy)
        jobs = max(1, min(len(FIGHTS), os.cpu_count() or 2))
        with concurrent.futures.ThreadPoolExecutor(jobs) as ex:
            list(ex.map(lambda f: run(copy, roms, dest, f, log), FIGHTS))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--exe", required=True)
    ap.add_argument("--roms", required=True, help="the folder with sams64/ and hng64/ (the game's roms folder)")
    ap.add_argument("--dest", required=True)
    a = ap.parse_args()
    make(os.path.abspath(a.exe), os.path.abspath(a.roms), os.path.abspath(a.dest))
