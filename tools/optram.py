"""Find where the running game keeps its copy of each operator setting.

Boots the game headless once per save-memory file made by tools/testmenu.py (recomp/tm_<name>.nvram, each
with one option changed) and once with tm_base.nvram, saves main RAM at the same frame, and prints the RAM
bytes that differ from the base run. Runs are deterministic, so the differences are the setting's copies
(and anything that follows from it).

  optram.py <frame> <name> [name ...]
"""
import os, shutil, subprocess, sys

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
recomp = os.path.join(root, 'recomp')
frame = int(sys.argv[1])
names = ['base'] + sys.argv[2:]
out = os.path.join(recomp, 'optram')
os.makedirs(out, exist_ok=True)
rams = {}
for n in names:
    d = os.path.join(out, n)
    os.makedirs(d, exist_ok=True)
    nv = os.path.join(d, 'nvram.bin')
    shutil.copyfile(os.path.join(recomp, 'tm_%s.nvram' % n), nv)
    env = dict(os.environ, SAMS64_RAMDUMP='%s:%d' % (d, frame))
    subprocess.run([os.path.join(recomp, 'sams64.exe'), '--headless', '--no-sound', '--frames', str(frame + 2), '--nvram', nv],
                   cwd=recomp, env=env, stderr=subprocess.DEVNULL, stdout=subprocess.DEVNULL, timeout=300)
    rams[n] = open(os.path.join(d, 'ram_%05d.bin' % frame), 'rb').read()
base = rams['base']
for n in names[1:]:
    r = rams[n]
    diff = [i for i in range(len(base)) if base[i] != r[i]]
    print('%s: %d bytes differ: %s' % (n, len(diff), ' '.join('%08X:%02X>%02X' % (0x80000000 + i, base[i], r[i]) for i in diff[:24])))
