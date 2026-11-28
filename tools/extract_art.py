"""Extract the game's big 2D screen graphics from fights, for making widescreen versions of them.

    python tools/extract_art.py [--frames 72000] [--fighters 0,5,9] [--versions 0,1] [--jobs 8]
                                [--passes ladder,boss,bossdirect,versus] [--bios brom1] [--keep-runs] [--sort-only]

For the owner's own use, from their own ROMs. Everything goes to extracted_art/ in the project folder,
which git ignores: it is game artwork and must never be committed or shipped.

How it works
  1. For every fighter in both versions (Shura and Rasetsu) the game is run without a window, with
     SAMS64_EXTRACT set. The developers' "PLAYER1 COM" switch is turned on (debug dip 2 bit 0, poked into
     the save memory), so the computer plays both sides and special moves, rage explosions and finishing
     blows happen by themselves; free play is on and Start and A are pressed now and then, so a run carries
     on after a lost fight. A run is one fighter going up the arcade ladder for --frames frames.
     Three more kinds of run (see run_plan): the ladder with the developers' BOSS switch, which brings the
     boss fights on after the first fight; Gandara or Yuga as the opponent from the start; and two-player
     matches with both sides played by the computer, every fighter in both versions against ten others,
     so that fighters meet who never meet on the ladder.
  2. In fights the runtime saves every big 2D picture it has not saved before (recomp/runtime/video.cpp):
     each tilemap layer by itself (extract_art) and the big sprites drawn at the very front by themselves
     (extract_sprites). No fighters, no health bars. With each picture it logs who is fighting.
  3. Each run's pictures are turned into PNGs (a worker process per run: --worker).
  4. All runs are sorted together into extracted_art/:

       common/NNN_<kind>/frame_001.png ...      graphics seen with unrelated fighters: everybody's
       <Fighter>/NNN_<kind>[_shura|_rasetsu]/   graphics seen only when that fighter was in the fight
       unsure_whose/NNN_<kind>_<A>_or_<B>/      the same two fighters were there every time
       leftover_frames/                         single stray pictures seen in one fight only
       stage_scenery_samples/                   a few samples of each stage's own moving 2D layers
       _runs/                                   the per-run pictures all this is sorted from (--keep-runs);
                                                --sort-only sorts them again without running the game
       index.txt                                the list, with what each is and where it was seen
       <folder>.png beside each folder          up to eight of its frames side by side

     kind: "fills_screen" (covers half the screen or reaches both side edges: needs a widescreen version),
     "plain_colour" (one flat colour over the whole screen: no artwork, the program can widen it),
     "centre" (a graphic in the middle that does not reach the sides; it needs no widescreen version),
     with "_behind" when it is drawn behind the fighters and "_add" when the game adds it to the picture
     (glows, flames: a replacement must be added the same way).

PNG transparency: a solid pixel is fully opaque; a half see-through one has alpha 128; an added pixel gets
its own brightness as alpha.

Whose is it: every picture is logged with both fighters of the fight. A graphic's owner is the one fighter
who was there every time it was seen. Seen in fights that share no fighter: common. When two fighters were
there every time (mostly: seen in one fight), it is given to the one for whom that is at least three times
likelier by chance (the ladder's opponents are in every run, the run's own fighter in a handful of fights),
and index.txt says "probably"; otherwise it goes to unsure_whose. The sorting is automatic and some of it
will be wrong: index.txt lists the fights each graphic was seen in. A close-up of two faces is one picture
with both fighters in it, so it is filed under one of them or under unsure_whose.

Repeats: drifting lights, flames and fades come out a little different every time they are shown. A big
picture's later showings that all but match an earlier one are left out (index.txt counts them).

Stage scenery: a stage's backdrop and things like a tree in the foreground are 2D layers too, redrawn at
every step of a fight. A run of more than 150 different pictures on one layer is taken for that, and so is
every other run of frames with the same layer and settings in that run of the game; four samples are kept.

Needs Pillow and numpy. Only what happens in these fights is found.
"""
import argparse, glob, hashlib, math, os, re, shutil, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
recomp = os.path.join(root, 'recomp')
out = os.path.join(root, 'extracted_art')
runs_dir = os.path.join(out, '_runs')
NAMES = ['Haohmaru', 'Nakoruru', 'Genjuro', 'Ukyo', 'Galford', 'Hanzo', 'Kazuki', 'Sogetsu', 'Hanma', 'Shiki', 'Rimururu',
         'Yuga', 'Gandara', 'Deku', 'boss_14', 'boss_15']   # by the game's fighter number; 11 and up: bosses
VERS = ['shura', 'rasetsu']
SCENERY_RUN = 150           # the runtime's limit per run of frames (video.cpp, extract_art)
W, H = 512, 448

ap = argparse.ArgumentParser()
ap.add_argument('--frames', type=int, default=72000)
ap.add_argument('--fighters', default=','.join(str(i) for i in range(11)))
ap.add_argument('--versions', default='0,1')
ap.add_argument('--jobs', type=int, default=8)
ap.add_argument('--bios', default='brom1')
ap.add_argument('--keep-runs', action='store_true', help='keep extracted_art/_runs (the per-run PNGs) afterwards')
ap.add_argument('--sort-only', action='store_true', help='sort the runs already in extracted_art/_runs again')
ap.add_argument('--passes', default='ladder,boss,bossdirect,versus',
                help='which kinds of run: ladder (the arcade ladder), boss (the ladder with the BOSS switch: the boss '
                     'fights come after the first fight), bossdirect (Gandara or Yuga as the first opponent), versus '
                     '(two-player matches, both sides the computer, every fighter against ten others)')
ap.add_argument('--worker', metavar='SPEC', help=argparse.SUPPRESS)
a = ap.parse_args()


def fname(i):
    # (numbers above 13 turn up in the boss ladder between and during the boss fights: what they stand
    #  for was not worked out)
    return NAMES[i] if i < len(NAMES) else 'other_%d' % i


# ---- one run of the game (worker) ----------------------------------------------------------------------
# A run is described by a spec, numbers separated by colons:
#   ladder:F:V          fighter F in version V up the arcade ladder
#   boss:F:V            the same with debug dip 6 bit 1 (BOSS): after the first fight come the boss fights
#   bossdirect:F:V:C    debug dip 3 = C (08 Gandara, 10 Yuga): that boss is the opponent from the start
#   versus:F:V:G:U      a two-player match, F in version V against G in version U, both played by the computer
#                       (debug dip 2 bits 0 and 1); the winner then goes on up the ladder
BOSS_NAMES = {0x08: 'Gandara', 0x10: 'Yuga'}


def run_plan(spec):
    """(folder name, input script, pokes, frames)"""
    kind, *n = spec.split(':')
    n = [int(x) for x in n]
    two = kind == 'versus'
    frames = {'ladder': a.frames, 'boss': a.frames, 'bossdirect': min(a.frames, 30000), 'versus': min(a.frames, 9000)}[kind]
    pl = ['p1', 'p2'] if two else ['p1']
    ev = {1800: ['coin1'], 1900: ['p1start']}
    if two:
        ev[1820] = ['coin2']; ev[1930] = ['p2start']
    for f in (2070, 2300, 2500, 2700):
        ev[f] = [x + 'b1' for x in pl]
    # the version screen: player 1 starts on shura, player 2 on rasetsu; right changes it
    turn = (['p1right'] if n[1] == 1 else []) + (['p2right'] if two and n[3] == 0 else [])
    if turn:
        ev[2250] = turn
    f = 3000
    while f < frames:               # carry on after a lost fight: Start, then A on whatever asks for it
        ev[f] = ['p1start']
        ev[f + 150] = ['p1b1']
        f += 300
    steps = {}
    for f, names in ev.items():
        steps[f] = ','.join(names)
        steps.setdefault(f + 6, '')
    script = ';'.join('%d=%s' % (k, steps[k]) for k in sorted(steps))
    pokes = ['1700-999999:1F802011=%02X' % (3 if two else 1),     # debug dip 2: PLAYER1 COM (and PLAYER2 COM)
             '1700-999999:1F802047=01',                             # free play
             '2030-2110:8006A863=%02X' % n[0]]                      # the fighter, at the select screen
    me = '%02d_%s_%s' % (n[0], NAMES[n[0]], VERS[n[1]])
    if kind == 'ladder':
        name = me
    elif kind == 'boss':
        name = 'boss_' + me
        pokes.append('1700-999999:1F802015=02')
    elif kind == 'bossdirect':
        name = 'boss%s_%s' % (BOSS_NAMES.get(n[2], '%02X' % n[2]), me)
        pokes.append('1700-999999:1F802012=%02X' % n[2])
    else:
        name = 'vs_%s_%02d_%s_%s' % (me, n[2], NAMES[n[2]], VERS[n[3]])
        pokes.append('2030-2110:8006A867=%02X' % n[2])
    return name, script, pokes, frames


LOG = re.compile(r'\[extract\] frame (\d+) layer (\w) seq (\d+) regs (\w+) covers (\d+)% edges (\d+)/(\d+) who (\d+)\.(\d+)/(\d+)\.(\d+)')


def worker(spec):
    import numpy as np
    from PIL import Image
    name, script_text, pokes, frames_to_run = run_plan(spec)
    raw = os.path.join(runs_dir, name)
    shutil.rmtree(raw, ignore_errors=True)
    os.makedirs(raw)
    script = os.path.join(raw, 'script.txt')
    open(script, 'w').write(script_text)
    env = dict(os.environ, SAMS64_EXTRACT=raw, SAMS64_POKE=';'.join(pokes))
    log = os.path.join(raw, 'run.log')
    with open(log, 'w') as lf:
        r = subprocess.run([os.path.join(recomp, 'sams64.exe'), '--headless', '--no-sound', '--bios', a.bios + '.bin',
                            '--frames', str(frames_to_run), '--input-script', '@' + script],
                           cwd=recomp, env=env, stderr=lf, stdout=subprocess.DEVNULL)
    recs = {}
    for line in open(log, errors='replace'):
        m = LOG.match(line)
        if m:
            frame, layer, seq, regs = int(m.group(1)), m.group(2), int(m.group(3)), m.group(4)
            who = '%s.%s/%s.%s' % m.group(8, 9, 10, 11)
            recs[(seq, layer, frame)] = (regs, who)
    seqs = {}
    for (seq, layer, frame), (regs, who) in recs.items():
        seqs.setdefault((seq, layer), []).append(frame)
    # stage scenery: a run of frames that reached the runtime's limit, and its like
    scenery_keys = set()
    for (seq, layer), frames in seqs.items():
        if layer != 'S' and len(frames) >= SCENERY_RUN:
            scenery_keys.add((layer, recs[(seq, layer, frames[0])][0]))
    scenery = {}
    rows = []
    for (seq, layer), frames in sorted(seqs.items()):
        frames.sort()
        regs, who = recs[(seq, layer, frames[0])]
        if (layer, regs) in scenery_keys:
            scenery.setdefault((who, layer, regs), []).extend((f, seq) for f in frames)
            continue
        for frame in frames:
            rows.append((seq, layer, frame, regs, recs[(seq, layer, frame)][1], 'art'))
    for (who, layer, regs), lst in sorted(scenery.items()):
        lst.sort()
        for i in range(min(4, len(lst))):
            frame, seq = lst[i * (len(lst) - 1) // 3] if len(lst) >= 4 else lst[i]
            rows.append((seq, layer, frame, regs, who, 'scenery'))
    with open(os.path.join(raw, 'frames.tsv'), 'w') as tsv:
        for seq, layer, frame, regs, who, kind in rows:
            bmp = os.path.join(raw, 'seq%03d_layer%s_frame%05d.bmp' % (seq, layer, frame))
            if not os.path.exists(bmp):
                continue
            data = open(bmp, 'rb').read()[54:]
            px = np.frombuffer(data, dtype=np.uint8).reshape(H, W, 4)          # blue, green, red, how combined
            mode = px[..., 3]
            cov = mode > 0
            added = (mode >= 0x70) & (mode < 0xB0)
            alpha = np.where(mode >= 0xF0, 255, np.where(mode >= 0xB0, 128, np.where(added, px[..., :3].max(axis=2), 0)))
            rgba = np.dstack([px[..., 2], px[..., 1], px[..., 0], alpha.astype(np.uint8)])
            png = 'seq%03d_layer%s_frame%05d.png' % (seq, layer, frame)
            Image.fromarray(rgba, 'RGBA').save(os.path.join(raw, png))
            words = px.view(np.uint32)[..., 0][cov]
            plain = int(cov.mean() >= 0.99 and words.size > 0 and bool((words == words[0]).all()))
            tsv.write('\t'.join(str(x) for x in (
                seq, layer, frame, hashlib.sha1(data).hexdigest()[:20], int(round(cov.mean() * 100)),
                int(cov[:, :8].any(axis=1).sum()), int(cov[:, -8:].any(axis=1).sum()), int(added.any()), plain,
                regs, who, kind, png)) + '\n')
    for f in glob.glob(os.path.join(raw, '*.bmp')):
        os.remove(f)
    fights = []
    for line in open(log, errors='replace'):
        m = LOG.match(line)
        if m:
            w = '%s.%s/%s.%s' % m.group(8, 9, 10, 11)
            if not fights or fights[-1] != w:
                fights.append(w)
    open(os.path.join(raw, 'done.txt'), 'w').write('exit %d\nfights %s\n' % (r.returncode, ' '.join(fights)))
    return 0


if a.worker:
    sys.exit(worker(a.worker))

# ---- all the runs -------------------------------------------------------------------------------------
fighters = [int(x) for x in a.fighters.split(',')]
versions = [int(x) for x in a.versions.split(',')]
if not a.sort_only:
    os.makedirs(runs_dir, exist_ok=True)
    passes = a.passes.split(',')
    fv = [(f, v) for f in fighters for v in versions]
    jobs = []
    if 'ladder' in passes:
        jobs += ['ladder:%d:%d' % x for x in fv]
    if 'boss' in passes:
        jobs += ['boss:%d:%d' % x for x in fv]
    if 'bossdirect' in passes:              # four fighters against each boss, versions alternating
        for i, (f, v) in enumerate(fv[::max(1, len(fv) // 4)][:4]):
            jobs += ['bossdirect:%d:%d:%d' % (f, (v + i) % 2, c) for c in sorted(BOSS_NAMES)]
    if 'versus' in passes:                  # everyone against ten others: the ones 1, 2, 3, 5 and 8 places on
        seen_pairs = set()
        for i in range(len(fv)):
            for k in (1, 2, 3, 5, 8):
                j = (i + k) % len(fv)
                if i != j and (j, i) not in seen_pairs and (i, j) not in seen_pairs:
                    seen_pairs.add((i, j))
                    jobs.append('versus:%d:%d:%d:%d' % (fv[i] + fv[j]))

    def launch(spec):
        r = subprocess.run([sys.executable, os.path.abspath(__file__), '--worker', spec, '--frames', str(a.frames),
                            '--bios', a.bios])
        print('run', run_plan(spec)[0], 'done' if r.returncode == 0 else 'FAILED (%d)' % r.returncode, flush=True)
    with ThreadPoolExecutor(max_workers=a.jobs) as ex:
        list(ex.map(launch, jobs))

# ---- sorting ------------------------------------------------------------------------------------------
import numpy as np
from PIL import Image


def who_pair(who):
    # ((fighter, version), (fighter, version)). The opponent's number carries two more bits (0x10, 0x20) at
    # times, between rounds and fights: 35 is fighter 3, 27 is fighter 11.
    p1, p2 = who.split('/')
    return tuple((int(p.split('.')[0]) & 0x0f, int(p.split('.')[1])) for p in (p1, p2))


class Seq:
    def __init__(self, run, seq, layer):
        self.run, self.seq, self.layer = run, seq, layer
        self.frames = []            # (frame, hash, cover, edge_l, edge_r, add, plain, regs, who, path, half)
        self.mine = []              # the frames this folder keeps
        self.extra = []             # frames taken over from a leftover of the same animation in another run
        self.pairs = set()          # every fight it was seen in
        self.repeats = 0            # other showings of the same animation that were left out


# Layer settings that are a stage's own layers in dozens of fights (backdrops 0FFA/0FFF/0F55, the tree in
# front 0F4D). A short fight leaves such a layer under the runtime's limit of 150 pictures, so it is not
# recognised there: every run of frames with these settings goes to the scenery samples.
SCENERY_REGS = {'0FFA', '0FFF', '0F55', '0F4D'}


def load(rec):
    return Image.open(rec[9])


seqs, scenery, run_notes, all_pairs = {}, [], [], set()
for d in sorted(glob.glob(os.path.join(runs_dir, '*'))):
    tsv = os.path.join(d, 'frames.tsv')
    if not os.path.exists(tsv):
        continue
    run = os.path.basename(d)
    done = os.path.join(d, 'done.txt')
    note = open(done).read().split('\n') if os.path.exists(done) else ['not finished']
    run_notes.append((run, note))
    for x in note:
        if x.startswith('fights '):
            all_pairs |= {who_pair(w) for w in x.split()[1:]}
    for line in open(tsv):
        seq, layer, frame, h, cover, el, er, add, plain, regs, who, kind, png = line.rstrip('\n').split('\t')
        rec = (int(frame), h, int(cover), int(el), int(er), int(add), int(plain), regs, who, os.path.join(d, png), '')
        if kind == 'scenery' or (layer != 'S' and regs in SCENERY_REGS):
            scenery.append((run, layer, regs, who, rec))
            continue
        # (Cutting a two-face close-up into a picture per face was tried, so that each face would be sorted
        #  to its fighter. A close-up is a rare event, most were seen in one fight, and the halves ended up
        #  just as unsure as the whole: left as the game shows it.)
        seqs.setdefault((run, int(seq), layer), Seq(run, int(seq), layer)).frames.append(rec)

# every fight a picture was seen in (all runs)
seen_in = {}
for s in seqs.values():
    for rec in s.frames:
        seen_in.setdefault(rec[1], set()).add(who_pair(rec[8]))
# each picture is kept once: the biggest run of frames takes its pictures first
claimed = {}
order = sorted(seqs.values(), key=lambda s: (-len(s.frames), s.run, s.seq))
for s in order:
    for rec in sorted(s.frames):
        if rec[1] not in claimed:
            claimed[rec[1]] = s
            s.mine.append(rec)
# a run of frames that kept only a small part of itself is the same animation as the one that took the rest
for s in order:
    if not s.mine or len(s.mine) * 3 > len(s.frames):
        continue
    takers = {}
    for rec in s.frames:
        t = claimed[rec[1]]
        if t is not s:
            takers[t] = takers.get(t, 0) + 1
    if takers:
        t = max(takers, key=lambda k: takers[k])
        while t.mine == [] and getattr(t, 'moved_to', None):
            t = t.moved_to
        t.extra.extend(s.mine)
        for rec in s.mine:
            claimed[rec[1]] = t
        s.mine = []
        s.moved_to = t
kept = [s for s in seqs.values() if s.mine or s.extra]
for s in kept:
    for rec in s.mine + s.extra:
        s.pairs |= seen_in[rec[1]]

# The same animation shown again is not always the same pictures: drifting lights, flames and fades come
# out a little different every time. For big pictures (30% of the screen or more) a showing whose pictures
# all but match those of a bigger one is left out, and its fights are added to the bigger one's.
THUMB = (16, 14)


def thumbs(recs):
    out_ = []
    for rec in recs:
        im = load(rec).convert('RGBa').resize(THUMB, Image.BOX)        # colour times alpha
        out_.append(np.asarray(im, dtype=np.int16).reshape(-1))
    return np.stack(out_)


big = [s for s in kept if max(r[2] for r in s.mine + s.extra) >= 30]
big.sort(key=lambda s: (-len(s.mine + s.extra), s.run, s.seq))
reps = []           # (item, thumbnails)
for s in big:
    recs = sorted(s.mine + s.extra)
    t = thumbs(recs)
    pick = t if len(t) <= 6 else t[[i * (len(t) - 1) // 5 for i in range(6)]]
    home = None
    for other, ot in reps:
        if (other.layer[0] == 'S') != (s.layer[0] == 'S'):
            continue
        close = 0
        for v in pick:
            dist = np.abs(ot - v).mean(axis=1).min()
            close += dist <= 5.0
        if close * 3 >= len(pick) * 2:
            home = other
            break
    if home is None:
        reps.append((s, t))
    else:
        home.pairs |= s.pairs
        home.repeats += 1
        s.mine, s.extra = [], []
kept = [s for s in kept if s.mine or s.extra]

# how many different fights each fighter (in each version) was in at all
total = {}
for p1, p2 in all_pairs:
    for who in {p1, p2}:
        total[who] = total.get(who, 0) + 1


def owner_of(s):
    """(folder, suffix for the name, note for the index)"""
    pairs = s.pairs
    shared = None
    for p1, p2 in pairs:
        here = {p1[0], p2[0]}
        shared = here if shared is None else shared & here
    versions_of = lambda f: {p[1] for pr in pairs for p in pr if p[0] == f}

    def version_tag(f):
        v = versions_of(f)
        return ('_' + VERS[next(iter(v))]) if len(v) == 1 and next(iter(v)) < 2 else ''
    if not shared:
        return 'common', '', ''
    if len(shared) == 1:
        f = next(iter(shared))
        return fname(f), version_tag(f), ''
    # Two fighters were there every time (usually: seen in one fight only). The opponents on the arcade
    # ladder are in every run, so a picture of theirs would have been seen in many fights; one seen in a
    # single fight is much more likely the other fighter's, who was in a handful of fights altogether.
    # In numbers: if it is f's, it shows in some of f's fights; how likely is it that those all happen to
    # be the ones against g? (fights of f against g) choose k over (all fights of f) choose k.
    f1, f2 = sorted(shared)
    ids = {f: {(f, v) for v in versions_of(f)} for f in (f1, f2)}
    share = {}
    for f, g in ((f1, f2), (f2, f1)):
        mine = {pr for pr in all_pairs if pr[0] in ids[f] or pr[1] in ids[f]}
        both = {pr for pr in mine if pr[0] in ids[g] or pr[1] in ids[g]}
        k = len(pairs)
        share[f] = math.comb(max(len(both), k), k) / math.comb(max(len(mine), k), k)
    for f, g in ((f1, f2), (f2, f1)):
        if share[f] >= 3 * share[g]:
            return fname(f), version_tag(f), 'probably %s\'s (only seen against %s)' % (fname(f), fname(g))
    return 'unsure_whose', '_%s_or_%s' % (fname(f1), fname(f2)), ''


def kind_of(s):
    recs = s.mine + s.extra
    if all(r[6] for r in recs):
        k = 'plain_colour'
    elif max(r[2] for r in recs) >= 50 or any(r[3] >= 48 and r[4] >= 48 for r in recs):
        k = 'fills_screen'
    else:
        k = 'centre'
    if s.layer[0] != 'S' and (int(recs[0][7], 16) & 0x1f) >= 0x10:
        k += '_behind'
    if any(r[5] for r in recs):
        k += '_add'
    return k


def put(rec, dest):
    shutil.copyfile(rec[9], dest)


def sheet(paths, dest):
    pick = paths if len(paths) <= 8 else [paths[i * (len(paths) - 1) // 7] for i in range(8)]
    im = Image.new('RGB', (len(pick) * 260, 228), (96, 96, 96))
    for i, p in enumerate(pick):
        small = Image.open(p).resize((256, 224), Image.NEAREST)
        im.paste(small, (i * 260 + 2, 2), small)
    im.save(dest)


def pair_text(p1, p2):
    return '%s (%s) v %s (%s)' % (fname(p1[0]), VERS[p1[1]] if p1[1] < 2 else p1[1], fname(p2[0]), VERS[p2[1]] if p2[1] < 2 else p2[1])


# start the sorted folders afresh (only the ones this script makes)
OURS = ('common', 'unsure_whose', 'stage_scenery_samples', 'leftover_frames')
for d in glob.glob(os.path.join(out, '*')):
    base = os.path.basename(d)
    if base == '_runs':
        continue
    if os.path.isdir(d) and (base in OURS or base in NAMES or base.startswith('fighter') or base.startswith('other_')):
        shutil.rmtree(d)
    elif base in ('index.txt', '_preview.png'):
        os.remove(d)

kept.sort(key=lambda s: (s.run, s.seq, s.layer))
groups, leftovers = {}, []
for s in kept:
    recs = s.mine + s.extra
    # one or two pictures seen in a single fight: a stray frame (an effect ring in the arena, a frame of
    # scenery, a frame of an animation whose other frames are in its folder already)
    if len(recs) <= 2 and len(s.pairs) <= 1 and not s.repeats and not all(r[6] for r in recs):
        leftovers.append(s)
        continue
    own, suffix, note = owner_of(s)
    groups.setdefault(own, []).append((s, suffix, note))
ORDER = {'fills_screen': 0, 'plain_colour': 2, 'centre': 1}
index = ['Samurai Shodown 64: big 2D screen graphics taken from fights (tools/extract_art.py).',
         'Game artwork from your own ROMs, for your own use: never commit or ship this folder.', '',
         'kind: fills_screen = needs a widescreen version; plain_colour = one flat colour, no artwork needed;',
         '      centre = sits in the middle, needs none. _behind = drawn behind the fighters. _add = added to',
         '      the picture (glows, flames). Frames are 512x448, the arcade screen, placed as on screen.',
         'Each folder is one animation, its frames in order; the .png beside it shows up to eight of them.',
         'Sorted by a program: some graphics will be under the wrong fighter. _runs/ holds the unsorted pictures',
         'of every run and can be deleted.', '']
total_pics = total_folders = 0
for own in sorted(groups, key=lambda o: (o != 'common', o == 'unsure_whose', o)):
    items = groups[own]
    items.sort(key=lambda it: (ORDER[kind_of(it[0]).split('_behind')[0].split('_add')[0]], it[0].run, it[0].seq))
    index.append('%s/  (%d graphics)' % (own, len(items)))
    for n, (s, suffix, note) in enumerate(items, 1):
        kind = kind_of(s)
        folder = '%03d_%s%s' % (n, kind, suffix)
        dest = os.path.join(out, own, folder)
        os.makedirs(dest)
        paths = []
        for i, rec in enumerate(sorted(s.mine), 1):
            p = os.path.join(dest, 'frame_%03d.png' % i)
            put(rec, p)
            paths.append(p)
        for i, rec in enumerate(sorted(s.extra), 1):
            p = os.path.join(dest, 'extra_%03d.png' % i)
            put(rec, p)
            paths.append(p)
        sheet(paths, dest + '.png')
        recs = s.mine + s.extra
        fights = sorted(pair_text(p1, p2) for p1, p2 in s.pairs)
        index.append('    %-40s %3d pictures, covers up to %3d%%, %s; seen in %d fights%s%s%s' % (
            folder, len(recs), max(r[2] for r in recs), 'sprites' if s.layer[0] == 'S' else 'layer %s' % s.layer,
            len(fights), (': ' + '; '.join(fights)) if len(fights) <= 2 else '',
            ('; %d more showings like it left out' % s.repeats) if s.repeats else '', ('; ' + note) if note else ''))
        total_pics += len(recs)
        total_folders += 1
    index.append('')
if leftovers:
    dest = os.path.join(out, 'leftover_frames')
    os.makedirs(dest)
    n = 0
    for s in leftovers:
        p1, p2 = next(iter(s.pairs))
        for rec in sorted(s.mine + s.extra):
            n += 1
            put(rec, os.path.join(dest, '%04d_%s_%s_v_%s.png' % (n, kind_of(s), fname(p1[0]), fname(p2[0]))))
    index.append('leftover_frames/  (%d pictures)' % n)
    index.append('    Single pictures seen in one fight only: effect rings in the arena, stray frames of scenery, odd')
    index.append('    frames of animations that have their own folder. Named after the fight they came from.')
    index.append('')
# stage scenery samples
if scenery:
    dest = os.path.join(out, 'stage_scenery_samples')
    os.makedirs(dest)
    done_keys = set()
    per_group = {}
    n = 0
    for run, layer, regs, who, rec in sorted(scenery, key=lambda x: (who_pair(x[3]), x[1], x[2], x[4][0])):
        g = (who_pair(who), layer, regs)
        if rec[1] in done_keys or per_group.get(g, 0) >= 4:
            continue
        done_keys.add(rec[1])
        per_group[g] = per_group.get(g, 0) + 1
        p1, p2 = who_pair(who)
        n += 1
        shutil.copyfile(rec[9], os.path.join(dest, '%s_v_%s_layer%s_%s_%05d.png' % (fname(p1[0]), fname(p2[0]), layer, regs, rec[0])))
    index.append('stage_scenery_samples/  (%d pictures)' % n)
    index.append('    Samples of the stages\' own moving 2D layers (backdrops, things in the foreground). The game')
    index.append('    redraws these at every step of a fight, so they are not screen graphics to be remade.')
    index.append('')
index.append('The runs (who fought whom, in order; fighter.version, 0 = shura, 1 = rasetsu):')
for run, note in run_notes:
    index.append('    %s: %s' % (run, '; '.join(x for x in note if x)))
open(os.path.join(out, 'index.txt'), 'w', encoding='utf-8').write('\n'.join(index) + '\n')
if not a.keep_runs and not a.sort_only:
    shutil.rmtree(runs_dir, ignore_errors=True)
print('%d graphics, %d pictures, %d leftover pictures -> %s' % (total_folders, total_pics, sum(len(s.mine + s.extra) for s in leftovers), out))
