"""Make widescreen_work/: what of the ripped 2D art needs a widescreen picture from the player, and what the
game widens by itself.

    python tools/widescreen_work.py [--threshold 0.10]

Reads extracted_art/ (tools/extract_art.py) and writes, in the project folder (git-ignored: game artwork):

    widescreen_work/README.txt                    how to use it, in plain words
    widescreen_work/1_worth_drawing/<name>/       painted pictures the game would stretch, or that stop at one side:
        original_16x9.png                           the key frame on a 16:9 canvas, the sides to fill in magenta
        game_does_now_16x9.png                      what the game shows in widescreen without your picture
        info.txt                                    what it is, its frames, what to do
        (you add: my_wide.png)                      your finished picture; then run tools/apply_art.py
    widescreen_work/2_game_widens_itself/<owner>.png   before / after of everything the game stretches by itself
    widescreen_work/3_needs_nothing.txt           graphics in the middle of the screen: nothing to do
    widescreen_work/list.txt                      every graphic and which of the three it is

"Stretched" here is what the game does in widescreen (recomp/runtime/video.cpp, prepare_wide_2d): a picture
that reaches both side edges of the arcade screen is stretched sideways to the width shown. A picture that
reaches one side only is left as it is, so in widescreen it stops at the old screen edge.

Which stretched pictures are "worth drawing": the ones with painted detail (outlines, faces), measured as the
share of the picture's pixels on a sharp edge (--threshold); soft glows, flames and flat colours stretch
without anyone noticing. The measure is rough: the before / after pictures are there to judge by eye.

Needs Pillow and numpy.
"""
import argparse, glob, os, shutil
import numpy as np
from PIL import Image, ImageDraw

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
art = os.path.join(root, 'extracted_art')
out = os.path.join(root, 'widescreen_work')
W, H = 512, 448
WIDE16 = 683                    # 16:9 in arcade pixels (512 * (16/9) / (4/3))
CANVAS = (1920, 1080)           # what the player gets: square pixels, 16:9; the arcade picture is the middle 1440
MAGENTA = (255, 0, 255)
KEY_GREEN = (0, 255, 0)

ap = argparse.ArgumentParser()
ap.add_argument('--threshold', type=float, default=0.10)
a = ap.parse_args()


def graphics():
    for owner in sorted(os.listdir(art)):
        d = os.path.join(art, owner)
        if owner.startswith('_') or owner in ('leftover_frames', 'stage_scenery_samples') or not os.path.isdir(d):
            continue
        for g in sorted(os.listdir(d)):
            gd = os.path.join(d, g)
            if os.path.isdir(gd):
                frames = sorted(glob.glob(os.path.join(gd, 'frame_*.png'))) + sorted(glob.glob(os.path.join(gd, 'extra_*.png')))
                if frames:
                    yield owner, g, gd, frames


def load(p):
    return np.asarray(Image.open(p).convert('RGBA'))


def edges(px):
    cov = px[..., 3] > 0
    return int(cov[:, :8].any(axis=1).sum()), int(cov[:, -8:].any(axis=1).sum()), float(cov.mean())


def detail(px):
    """share of the covered pixels on a sharp edge (painted outlines and faces score high, glows low)"""
    al = px[..., 3].astype(np.float32) / 255
    lum = (px[..., 0] * 0.3 + px[..., 1] * 0.59 + px[..., 2] * 0.11) * al
    gx = np.abs(np.diff(lum, axis=1))[:-1, :]
    gy = np.abs(np.diff(lum, axis=0))[:, :-1]
    g = np.maximum(gx, gy)
    cov = (px[:-1, :-1, 3] > 0)
    n = cov.sum()
    return float(((g > 48) & cov).sum() / n) if n else 0.0


def stretch(px, width):
    """the game's stretch (video.cpp stretch_wide), as a picture `width` columns wide"""
    xs = np.floor(256 + (np.arange(width) - width / 2 + 0.5) * (W / width)).astype(int)
    ok = (xs >= 0) & (xs < W)
    o = np.zeros((H, width, 4), np.uint8)
    o[:, ok] = px[:, xs[ok]]
    return o


def boxed(px, width):
    o = np.zeros((H, width, 4), np.uint8)
    x0 = (width - W) // 2
    o[:, x0:x0 + W] = px
    return o


def on_backdrop(px, colour=(70, 70, 78)):
    """a wide arcade-pixel RGBA picture over a flat backdrop, shown at 16:9 square pixels (height 270)"""
    rgb = px[..., :3].astype(np.float32)
    al = px[..., 3:4].astype(np.float32) / 255
    bg = np.empty_like(rgb); bg[:] = colour
    im = Image.fromarray((rgb * al + bg * (1 - al)).astype(np.uint8), 'RGB')
    return im.resize((480, 270), Image.BILINEAR)


def canvas(px, additive):
    """the key frame on a 1920x1080 canvas: middle 1440 the arcade picture, sides magenta to fill in"""
    bgc = (0, 0, 0) if additive else KEY_GREEN
    rgb = px[..., :3].astype(np.float32)
    al = px[..., 3:4].astype(np.float32) / 255
    full_cover = px[..., 3].astype(bool).mean() > 0.98
    if additive:
        mid = rgb                                    # added on: black is "nothing", keep the colours as they are
    else:
        bg = np.empty_like(rgb); bg[:] = bgc
        mid = rgb * al + bg * (1 - al)
    mid = Image.fromarray(mid.astype(np.uint8), 'RGB').resize((1440, 1080), Image.LANCZOS)
    c = Image.new('RGB', CANVAS, MAGENTA)
    c.paste(mid, (240, 0))
    return c, ('black' if additive else ('none' if full_cover else 'green'))


# corrections made by eye (tools/widescreen_choices.txt): name -> draw / stretch / scenery
choices = {}
cp = os.path.join(root, 'tools', 'widescreen_choices.txt')
if os.path.exists(cp):
    for line in open(cp, encoding='utf-8'):
        f = line.split()
        if len(f) == 2 and not line.startswith('#'):
            choices[f[1]] = f[0]

# when each picture shows up (tools/widescreen_moments.txt, from tools/art_context.py's pictures, by eye)
moments = {}
mp = os.path.join(root, 'tools', 'widescreen_moments.txt')
if os.path.exists(mp):
    for line in open(mp, encoding='utf-8'):
        if not line.startswith('#') and '\t' in line:
            n, t = line.rstrip('\n').split('\t', 1)
            moments[n] = t

shutil.rmtree(out, ignore_errors=True)
os.makedirs(os.path.join(out, '1_worth_drawing'))
os.makedirs(os.path.join(out, '2_game_widens_itself'))
rows, stretched_by_owner, nothing = [], {}, []
for owner, g, gd, frames in graphics():
    pxs = [load(f) for f in frames]
    e = [edges(p) for p in pxs]
    both = any(l >= 48 and r >= 48 for l, r, c in e)
    one = not both and any(l >= 48 or r >= 48 for l, r, c in e)
    # the key frame: the fullest, brightest one
    key = max(range(len(pxs)), key=lambda i: float((pxs[i][..., 3].astype(np.float32) * pxs[i][..., :3].max(axis=2)).mean()))
    kp = pxs[key]
    det = detail(kp)
    plain = 'plain_colour' in g
    additive = '_add' in g
    name = '%s__%s' % (owner, g)
    big = max(c for l, r, c in e) >= 0.10
    choice = choices.get(name)
    if choice == 'scenery':
        nothing.append(name + '   (a stage backdrop: the game carries it on past the edges by itself)')
        rows.append(('3_needs_nothing', name, len(frames), det, both, one))
        continue
    worth = both and not plain and det >= a.threshold or one and big and det >= a.threshold / 2
    if choice:
        worth = choice == 'draw'
    if worth:
        kind = '1_worth_drawing'
        d = os.path.join(out, kind, name)
        os.makedirs(d)
        shot = os.path.join(gd, 'where_it_appears.png')
        if os.path.exists(shot):
            shutil.copyfile(shot, os.path.join(d, 'where_it_appears.png'))
        c, bgname = canvas(kp, additive)
        c.save(os.path.join(d, 'original_16x9.png'))
        now = stretch(kp, WIDE16) if both else boxed(kp, WIDE16)
        Image.fromarray(now, 'RGBA').resize((1920, 1080), Image.BILINEAR).save(os.path.join(d, 'game_does_now_16x9.png'))
        bg_text = {'black': 'The black in the middle is "nothing" (the game adds this picture on top of the fight): keep it black.',
                   'green': 'The bright green in the middle is "see-through" (the fight shows there): keep it that green.',
                   'none': 'The picture fills the whole arcade screen.'}[bgname]
        open(os.path.join(d, 'info.txt'), 'w', encoding='utf-8').write(
            'When it shows: %s.\n(where_it_appears.png: the whole screen one second before, and at the moment)\n\n'
            '%s, %s\n\n%d frame(s) (in extracted_art\\%s\\%s); the key frame is %s.\n'
            'In widescreen the game now %s.\n\n'
            'To make a widescreen version:\n'
            '  1. Take original_16x9.png. Fill in the magenta areas at the left and right so the picture carries on\n'
            '     out to the sides. Leave the middle as it is. %s\n'
            '  2. Save your picture here as my_wide.png (any size, as long as it is 16:9).\n'
            '  3. Run tools\\apply_art.py (or ask Claude): it lines your picture up with the original, keeps the\n'
            '     arcade middle exactly as it was, and makes the picture for every frame of the animation that\n'
            '     only moves or fades the key frame.\n'
            % (moments.get(name, 'not known'), owner, g, len(frames), owner, g, os.path.basename(frames[key]),
               'stretches it sideways' if both else 'leaves it as it is, so it stops at the old 4:3 screen edge', bg_text))
    elif both or plain:          # (a small effect touching one edge only is left as it is: listed with the rest)
        kind = '2_game_widens_itself'
        stretched_by_owner.setdefault(owner, []).append((g, kp, moments.get(name, '')))
    else:
        kind = '3_needs_nothing'
        nothing.append(name)
    rows.append((kind, name, len(frames), det, both, one))

# before / after sheets
for owner, items in stretched_by_owner.items():
    cols = 2
    sheet = Image.new('RGB', (cols * 2 * 490 + 10, len(items) * 300 // 1 // cols * 1 + 300), (30, 30, 30))
    rows_n = (len(items) + cols - 1) // cols
    sheet = Image.new('RGB', (cols * 980 + 10, rows_n * 296 + 10), (30, 30, 30))
    dr = ImageDraw.Draw(sheet)
    for i, (g, kp, when) in enumerate(items):
        x, y = (i % cols) * 980 + 5, (i // cols) * 296 + 5
        sheet.paste(on_backdrop(boxed(kp, WIDE16)), (x, y + 20))
        sheet.paste(on_backdrop(stretch(kp, WIDE16)), (x + 488, y + 20))
        dr.text((x, y + 4), '%s   %s' % (g, when or '(left: as the arcade, in a 4:3 box; right: widened by the game)'), fill=(255, 255, 0))
    sheet.save(os.path.join(out, '2_game_widens_itself', owner + '.png'))

open(os.path.join(out, '3_needs_nothing.txt'), 'w', encoding='utf-8').write(
    'These sit in the middle of the screen and look the same in widescreen: nothing to do.\n\n' + '\n'.join(nothing) + '\n')
with open(os.path.join(out, 'list.txt'), 'w', encoding='utf-8') as f:
    f.write('which part, graphic, frames, detail score (higher = more painted detail), reaches both edges, reaches one edge, when it shows\n')
    for r in sorted(rows):
        f.write('%-22s %-60s %4d  %.3f  %s  %s  %s\n' % (r[0], r[1], r[2], r[3], 'both' if r[4] else '-', 'one' if r[5] else '-',
                                                       moments.get(r[1], '')))
counts = {}
for r in rows:
    counts[r[0]] = counts.get(r[0], 0) + 1
open(os.path.join(out, 'README.txt'), 'w', encoding='utf-8').write('''Samurai Shodown 64: widescreen pictures to work on
Game artwork from your own ROMs, for your own use: never share or upload this folder as a pack.

In widescreen (Display: Picture shape Widescreen, Full-screen 2D Widened) the game now widens every 2D
picture that fills the arcade screen: a picture of yours if you made one for it, otherwise it stretches the
arcade picture sideways. In 4:3 nothing changes.

1_worth_drawing (%d)      Painted pictures (portraits, cut-ins) where a stretch shows, and pictures that only
                          reach one side of the screen (the game leaves those as they are). Each folder has the
                          picture ready on a 16:9 canvas, a note on when it shows in a fight and what to
                          do, and where_it_appears.png: the whole screen just before and at that moment.
2_game_widens_itself (%d) Flashes, flames, glows, colour screens: stretched by the game, and it looks fine.
                          Each sheet shows them before (left) and after (right), with when they show. If one looks wrong to you, say
                          so and it can be moved to 1_worth_drawing.
3_needs_nothing (%d)      Writing and effects in the middle of the screen: no change needed.

Folders whose name has "_add": the game ADDS these pictures to the fight like light (black is "nothing", dark
colours come out faint, bright ones glow). Keep that in mind when you paint their sides.
Some pictures that reach one side only are cut-ins sliding in from off screen; the game may already draw
the part outside the old screen edge. Check them in the game before spending time on them.

The sorting is done by a program, with corrections by eye (tools/widescreen_choices.txt): trust your eyes.
''' % (counts.get('1_worth_drawing', 0), counts.get('2_game_widens_itself', 0), counts.get('3_needs_nothing', 0)))
print(counts)
