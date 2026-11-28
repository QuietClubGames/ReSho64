"""Show where in a fight each worklist picture appears: the whole arcade screen at that moment.

    python tools/art_context.py [--jobs 12]

For every graphic listed in widescreen_work/list.txt as worth drawing or widened by the game, this finds a run
of tools/extract_art.py that showed it (extracted_art/_runs, matched file by file), plays that run again
headless up to that moment (the runs are repeatable: same input script, same memory pokes, same BIOS) and saves
the arcade picture one second before and at the moment, side by side:

    extracted_art/<owner>/<graphic>/where_it_appears.png
    extracted_art/moments.tsv            graphic, run, frame (what tools/widescreen_work.py reads)

tools/widescreen_work.py copies the picture into each worklist folder, with the label for the moment from
tools/widescreen_moments.txt (written by looking at these pictures).
Game artwork from the player's ROMs: for their own use only. Needs Pillow.
"""
import argparse, glob, hashlib, os, re, shutil, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor
from PIL import Image

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
recomp = os.path.join(root, 'recomp')
art = os.path.join(root, 'extracted_art')
runs = os.path.join(art, '_runs')
BOSS = {'Gandara': 0x08, 'Yuga': 0x10}
NAMES = ['Haohmaru', 'Nakoruru', 'Genjuro', 'Ukyo', 'Galford', 'Hanzo', 'Kazuki', 'Sogetsu', 'Hanma', 'Shiki', 'Rimururu']

ap = argparse.ArgumentParser()
ap.add_argument('--jobs', type=int, default=12)
a = ap.parse_args()


def md5(p):
    return hashlib.md5(open(p, 'rb').read()).hexdigest()


def pokes_for(run):
    """the memory pokes tools/extract_art.py used for a run (run_plan there)"""
    m = re.match(r'(vs_|boss_|boss(Gandara|Yuga)_)?(\d\d)_[A-Za-z]+_(shura|rasetsu)(?:_(\d\d)_[A-Za-z]+_(shura|rasetsu))?$', run)
    if not m:
        return None
    kind = m.group(1) or ''
    fid = int(m.group(3))
    two = kind == 'vs_'
    p = ['1700-999999:1F802011=%02X' % (3 if two else 1), '1700-999999:1F802047=01', '2030-2110:8006A863=%02X' % fid]
    if kind == 'boss_':
        p.append('1700-999999:1F802015=02')
    elif kind.startswith('boss'):
        p.append('1700-999999:1F802012=%02X' % BOSS[m.group(2)])
    elif two:
        p.append('2030-2110:8006A867=%02X' % int(m.group(5)))
    return ';'.join(p)


# which graphics
wanted = []
for line in open(os.path.join(root, 'widescreen_work', 'list.txt'), encoding='utf-8'):
    f = line.split()
    if f and f[0] in ('1_worth_drawing', '2_game_widens_itself'):
        wanted.append(f[1])
print(len(wanted), 'graphics')

# every picture the runs saved, by file contents
index = {}
for d in sorted(glob.glob(os.path.join(runs, '*'))):
    run = os.path.basename(d)
    for p in glob.glob(os.path.join(d, 'seq*_frame*.png')):
        fr = int(re.search(r'frame(\d+)\.png$', p).group(1))
        index.setdefault(md5(p), []).append((fr, run))
print(len(index), 'run pictures indexed')

need = {}            # run -> {frame}
moment = {}          # graphic -> (run, frame)
for name in wanted:
    owner, g = name.split('__', 1)
    gd = os.path.join(art, owner, g)
    frames = sorted(glob.glob(os.path.join(gd, 'frame_*.png'))) + sorted(glob.glob(os.path.join(gd, 'extra_*.png')))
    best = None
    # the middle frame of the animation shows it best; any occurrence will do, the earliest replays fastest
    order = sorted(frames, key=lambda f: abs(frames.index(f) - len(frames) // 2))
    for f in order[:3]:
        for fr, run in index.get(md5(f), []):
            if pokes_for(run) and (best is None or fr < best[1]):
                best = (run, fr)
    if best:
        moment[name] = best
        need.setdefault(best[0], set()).update({best[1], best[1] - 60})
    else:
        print('  not found in the runs:', name)

tmp = tempfile.mkdtemp(prefix='art_context_')


def replay(run):
    frames = sorted(need[run])
    out = os.path.join(tmp, run)
    os.makedirs(out)
    env = dict(os.environ, SAMS64_POKE=pokes_for(run))
    env.pop('SAMS64_EXTRACT', None)
    subprocess.run([os.path.join(recomp, 'sams64.exe'), '--headless', '--no-sound', '--bios', 'brom1.bin',
                    '--frames', str(frames[-1] + 2), '--dump-dir', out, '--dump-frames', ','.join(map(str, frames)),
                    '--input-script', '@' + os.path.join(runs, run, 'script.txt')],
                   cwd=recomp, env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return run


with ThreadPoolExecutor(max_workers=a.jobs) as ex:
    for run in ex.map(replay, sorted(need)):
        print('  replayed', run, flush=True)

rows = []
for name, (run, fr) in sorted(moment.items()):
    owner, g = name.split('__', 1)
    pics = []
    for f in (fr - 60, fr):
        p = os.path.join(tmp, run, 'frame_%05d.bmp' % f)
        if os.path.exists(p):
            pics.append(Image.open(p).convert('RGB').resize((512 * 7 // 6, 448)))   # the arcade's 4:3 shape
    if len(pics) == 2:
        im = Image.new('RGB', (pics[0].width * 2 + 8, 448), (20, 20, 20))
        im.paste(pics[0], (0, 0)); im.paste(pics[1], (pics[0].width + 8, 0))
        im.save(os.path.join(art, owner, g, 'where_it_appears.png'))
        rows.append('%s\t%s\t%d' % (name, run, fr))
open(os.path.join(art, 'moments.tsv'), 'w', encoding='utf-8').write('\n'.join(rows) + '\n')
shutil.rmtree(tmp, ignore_errors=True)
print(len(rows), 'pictures of the moment written')
