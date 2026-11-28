"""Drive the arcade's operator Test menu headless, for mapping where its settings are kept.

  testmenu.py <name> <main-menu downs> [step ...] [--frames N]

Presses Test at frame 1500, moves the main menu's cursor down <downs> times and presses A to enter that
page. Each further step is one press, 40 frames apart, starting at frame 2000: u d l r (the stick), a b c d
(the buttons), or a number to wait that many frames. Saves the picture after every step to
recomp/frames_tm_<name>/ and the save memory to recomp/tm_<name>.nvram, and prints the nvram bytes that
differ from recomp/tm_base.nvram if that exists (make it with: testmenu.py base 0 --frames 1600).
"""
import os, subprocess, sys

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
recomp = os.path.join(root, 'recomp')
args = sys.argv[1:]
frames = None
if '--frames' in args:
    i = args.index('--frames')
    frames = int(args[i + 1])
    del args[i:i + 2]
name, downs, steps = args[0], int(args[1]), args[2:]

keys = {'u': 'p1up', 'd': 'p1down', 'l': 'p1left', 'r': 'p1right', 'a': 'p1b1', 'b': 'p1b2', 'c': 'p1b3', 'x': 'p1b4'}
script = ['1500=test', '1510=']
t = 1650
for _ in range(downs):
    script += ['%d=p1down' % t, '%d=' % (t + 6)]
    t += 30
t += 30
dumps = []
if frames is None:
    script += ['%d=p1b1' % t, '%d=' % (t + 6)]
    t = max(t + 60, 2000)
    dumps.append(t - 2)
    for s in steps:
        if s.isdigit():
            t += int(s)
        else:
            script += ['%d=%s' % (t, keys[s]), '%d=' % (t + 6)]
            t += 40
        dumps.append(t - 2)
    frames = t + 20
dumps.append(frames - 1)

out = os.path.join(recomp, 'frames_tm_' + name)
os.makedirs(out, exist_ok=True)
for f in os.listdir(out):
    if f.endswith('.bmp'):
        os.remove(os.path.join(out, f))
nv = os.path.join(recomp, 'tm_%s.nvram' % name)
if os.path.exists(nv):
    os.remove(nv)
cmd = [os.path.join(recomp, 'sams64.exe'), '--headless', '--no-sound', '--frames', str(frames), '--nvram', nv,
       '--dump-dir', out, '--dump-frames', ','.join(str(d) for d in sorted(set(dumps))), '--input-script', ';'.join(script)]
log = open(os.path.join(recomp, 'tm_%s.log' % name), 'w')
r = subprocess.run(cmd, cwd=recomp, stderr=log, stdout=subprocess.DEVNULL, timeout=300)
print('exit', r.returncode, 'frames', frames, 'pictures', len(dumps))
base = os.path.join(recomp, 'tm_base.nvram')
if os.path.exists(nv) and os.path.exists(base) and name != 'base':
    a, b = open(base, 'rb').read(), open(nv, 'rb').read()
    diff = [(i, a[i], b[i]) for i in range(min(len(a), len(b))) if a[i] != b[i]]
    print('nvram differs from base in %d bytes:' % len(diff), ' '.join('%04X:%02X>%02X' % d for d in diff[:40]))
elif not os.path.exists(nv):
    print('no nvram file was written')
