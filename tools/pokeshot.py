"""Run the game headless with a memory poke and save pictures: for trying out a variable's values.

  pokeshot.py <name> <poke> <frames,to,save> <input script> [--nvram FILE]

<poke> is a SAMS64_POKE string ("f0-f1:ADDR=VV;..."), or "-" for none. Pictures go to
recomp/frames_poke_<name>/. Prints the run's last log lines if it stopped with an error.
"""
import os, subprocess, sys

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
recomp = os.path.join(root, 'recomp')
args = sys.argv[1:]
nv = []
if '--nvram' in args:
    i = args.index('--nvram')
    nv = ['--nvram', os.path.abspath(args[i + 1])]
    del args[i:i + 2]
name, poke, frames, script = args[:4]
out = os.path.join(recomp, 'frames_poke_' + name)
os.makedirs(out, exist_ok=True)
for f in os.listdir(out):
    if f.endswith('.bmp'):
        os.remove(os.path.join(out, f))
last = max(int(x) for x in frames.split(','))
env = dict(os.environ)
if poke != '-':
    env['SAMS64_POKE'] = poke
log = os.path.join(recomp, 'poke_%s.log' % name)
with open(log, 'w') as lf:
    r = subprocess.run([os.path.join(recomp, 'sams64.exe'), '--headless', '--no-sound', '--frames', str(last + 2),
                        '--dump-dir', out, '--dump-frames', frames, '--input-script', script] + nv,
                       cwd=recomp, env=env, stderr=lf, stdout=subprocess.DEVNULL, timeout=600)
text = open(log, errors='replace').read()
bad = [l for l in text.splitlines() if 'FATAL' in l]
print(name, 'exit', r.returncode, bad[0][:160] if bad else 'ok')
