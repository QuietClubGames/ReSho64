"""Find a game variable by running the same moment with different controls and comparing main RAM.

  ramdiff.py <frame> <script A> <script B> [<script C> ...]

Each script is an --input-script. Every run is headless and deterministic, so bytes that differ between
runs follow from the controls. Prints addresses whose values are all different across the runs (the
first run's value first), which is what a cursor position or a chosen fighter looks like.
  --all   print every address that differs between any two runs (can be long)
"""
import os, subprocess, sys

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
recomp = os.path.join(root, 'recomp')
args = [a for a in sys.argv[1:] if a != '--all']
show_all = '--all' in sys.argv
frame, scripts = int(args[0]), args[1:]
out = os.path.join(recomp, 'ramdiff')
rams = []
for i, sc in enumerate(scripts):
    d = os.path.join(out, 'run%d' % i)
    os.makedirs(d, exist_ok=True)
    env = dict(os.environ, SAMS64_RAMDUMP='%s:%d' % (d, frame))
    subprocess.run([os.path.join(recomp, 'sams64.exe'), '--headless', '--no-sound', '--frames', str(frame + 2), '--input-script', sc],
                   cwd=recomp, env=env, stderr=subprocess.DEVNULL, stdout=subprocess.DEVNULL, timeout=300)
    rams.append(open(os.path.join(d, 'ram_%05d.bin' % frame), 'rb').read())
n = len(rams[0])
hits = 0
for a in range(n):
    vals = [r[a] for r in rams]
    if show_all:
        ok = len(set(vals)) > 1
    else:
        ok = len(set(vals)) == len(vals)
    if ok:
        hits += 1
        if hits <= 200:
            print('%08X: %s' % (0x80000000 + a, ' '.join('%02X' % v for v in vals)))
print('%d addresses' % hits)
