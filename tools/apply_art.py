"""Turn the player's widescreen pictures into the files the game loads (widescreen_art/<key>.png).

    python tools/apply_art.py                         every widescreen_work/1_worth_drawing folder with a my_wide.png
    python tools/apply_art.py --graphic common/001_fills_screen_add --picture some.png      one graphic, any picture

For each picture:
  1. It is lined up with the arcade picture it was drawn from (the key frame; tools/widescreen_work.py made the
     16:9 canvas): size and position are searched, so a picture that came back a little bigger, smaller or
     shifted (as image generators tend to do) still fits. Any 16:9-ish shape works; it is read at its height.
  2. The middle 512 columns are put back exactly as the arcade drew them, so only the sides are yours
     (--use-my-middle keeps your middle too).
  3. The background goes: black in a picture the game adds on top ("_add"), bright green in one with see-through
     parts, and magenta that was not painted over, are "nothing".
  4. Every frame of the animation that only slides or fades the key frame gets its own picture: your sides moved
     and faded the same way, with that frame's own arcade middle. Frames that are a different picture are
     listed; in the game they stay stretched.
  5. The pictures are written to widescreen_art/ in the project folder and copied next to the game
     (recomp/widescreen_art for the developer build, dist/ReSho 64/widescreen_art for the installed copy).
     A preview, my_wide_result.png, goes next to the player's picture.

A picture's file name is the key of the arcade frame it replaces: the CRC-32 of the frame's PNG bytes (R, G, B,
A per pixel, row by row), top half then bottom half (recomp/runtime/wide_art.cpp, wide_art_key).

Game artwork made from the player's ROMs: for their own use, never committed or shared.
Needs Pillow and numpy.
"""
import argparse, glob, os, shutil, zlib
import numpy as np
from PIL import Image

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
art = os.path.join(root, 'extracted_art')
work = os.path.join(root, 'widescreen_work', '1_worth_drawing')
pack = os.path.join(root, 'widescreen_art')
W, H = 512, 448
MAX_W = 896                     # 21:9; the game's wide buffers hold 912
GREEN = np.array([0, 255, 0], np.float32)
MAGENTA = np.array([255, 0, 255], np.float32)

ap = argparse.ArgumentParser()
ap.add_argument('--graphic', help='owner/graphic folder inside extracted_art (with --picture)')
ap.add_argument('--picture', help='the widescreen picture for --graphic')
ap.add_argument('--use-my-middle', action='store_true', help="keep the picture's own middle, not the arcade's")
ap.add_argument('--no-copy', action='store_true', help='only write widescreen_art/ in the project folder')
a = ap.parse_args()


def key_of(px):
    b = np.ascontiguousarray(px).tobytes()
    half = len(b) // 2
    return '%08x%08x' % (zlib.crc32(b[:half]) & 0xffffffff, zlib.crc32(b[half:]) & 0xffffffff)


def load(p):
    return np.asarray(Image.open(p).convert('RGBA'))


def key_frame(pxs):
    return max(range(len(pxs)), key=lambda i: float((pxs[i][..., 3].astype(np.float32) * pxs[i][..., :3].max(axis=2)).mean()))


def flat(px, additive):
    """the key frame as it appears on the canvas (tools/widescreen_work.py, canvas)"""
    rgb = px[..., :3].astype(np.float32)
    if additive:
        return rgb
    al = px[..., 3:4].astype(np.float32) / 255
    return rgb * al + GREEN * (1 - al)


def sample(img, out_w, out_h, s, ox, oy, scale_out=1.0):
    """the player's picture resampled into arcade pixels: out_w x out_h, centred, `s` times the nominal size"""
    Wu, Hu = img.size
    sy = Hu / H / s                                 # picture pixels per arcade line
    sx = (Hu * 4 / 3) / W / s                       # per arcade column: the 512 columns fill a 4:3 area of the height
    cx_out, cy_out = out_w / 2, out_h / 2
    # PIL's affine: input = a*x + b*y + c (x, y in output pixels)
    k = 1 / scale_out
    coeffs = (sx * k, 0, Wu / 2 + ox - cx_out * sx, 0, sy * k, Hu / 2 + oy - cy_out * sy)
    o = img.transform((int(round(out_w * scale_out)), int(round(out_h * scale_out))), Image.AFFINE, coeffs, Image.BILINEAR)
    return np.asarray(o, dtype=np.float32), sx


def align(img, ref_rgb, wide_w):
    """search size and position so that the picture's middle matches the arcade key frame"""
    q = 0.25
    ref = np.asarray(Image.fromarray(ref_rgb.astype(np.uint8)).resize((int(W * q), int(H * q)), Image.BOX), np.float32)
    best = None
    x0 = int(round((wide_w - W) / 2 * q))
    for s in np.arange(0.92, 1.081, 0.01):
        for ox in range(-40, 41, 4):
            for oy in range(-24, 25, 4):
                o, _ = sample(img, wide_w, H, s, ox, oy, q)
                mid = o[:, x0:x0 + ref.shape[1], :3]
                if mid.shape != ref.shape:
                    continue
                err = float(np.abs(mid - ref).mean())
                if best is None or err < best[0]:
                    best = (err, s, ox, oy)
    err, s, ox, oy = best
    fine = None
    for ds in (-0.005, 0, 0.005):                   # refine at full size
        for dx in range(-3, 4):
            for dy in range(-3, 4):
                o, _ = sample(img, wide_w, H, s + ds, ox + dx, oy + dy, 0.5)
                x0h = int(round((wide_w - W) / 2 * 0.5))
                refh = np.asarray(Image.fromarray(ref_rgb.astype(np.uint8)).resize((W // 2, H // 2), Image.BOX), np.float32)
                mid = o[:, x0h:x0h + W // 2, :3]
                if mid.shape != refh.shape:
                    continue
                e = float(np.abs(mid - refh).mean())
                if fine is None or e < fine[0]:
                    fine = (e, s + ds, ox + dx, oy + dy)
    return fine


def to_modes(rgb, additive):
    """picture colours -> RGBA in the game's file format (alpha 255 solid, 128 half, 64 added, 0 nothing)"""
    out = np.zeros(rgb.shape[:2] + (4,), np.uint8)
    out[..., :3] = np.clip(rgb, 0, 255).astype(np.uint8)
    mag = np.abs(rgb - MAGENTA).sum(axis=2) < 120
    if additive:
        on = (rgb.max(axis=2) > 6) & ~mag
        out[..., 3] = np.where(on, 64, 0)
    else:
        green = np.abs(rgb - GREEN).sum(axis=2) < 150
        out[..., 3] = np.where(green | mag, 0, 255)
    out[out[..., 3] == 0, :3] = 0
    return out


def arcade_modes(px):
    """an arcade frame (extracted_art PNG) -> the file format"""
    out = px.copy()
    a_ = px[..., 3]
    full = a_ == 255
    half = a_ == 128
    out[..., 3] = np.where(full, 255, np.where(half, 128, np.where(a_ > 0, 64, 0)))
    out[out[..., 3] == 0, :3] = 0
    return out


def shift_wide(img, dx):
    o = np.zeros_like(img)
    if dx >= 0:
        o[:, dx:] = img[:, :img.shape[1] - dx]
    else:
        o[:, :dx] = img[:, -dx:]
    return o


def match(frame, keyp):
    """how a frame relates to the key frame: (dx, gain, error); a slide sideways and a fade"""
    def prof(px):
        return px[..., :3].max(axis=2).astype(np.float32) * (px[..., 3] > 0)
    f, k = prof(frame), prof(keyp)
    fs, ks = f[::4, ::2], k[::4, ::2]
    best = None
    for dx in range(-256, 257, 2):
        kk = np.zeros_like(ks)
        if dx >= 0:
            kk[:, dx:] = ks[:, :ks.shape[1] - dx]
        else:
            kk[:, :dx] = ks[:, -dx:]
        den = float((kk * kk).sum())
        if den <= 0:
            continue
        g = float((fs * kk).sum()) / den
        err = float(np.abs(fs - g * kk).sum()) / max(float(fs.sum()), 1.0)
        if best is None or err < best[2]:
            best = (dx * 2, g, err)
    return best


def apply(graphic_dir, picture, out_preview):
    frames = sorted(glob.glob(os.path.join(graphic_dir, 'frame_*.png'))) + sorted(glob.glob(os.path.join(graphic_dir, 'extra_*.png')))
    name = os.path.basename(graphic_dir)
    additive = '_add' in name
    pxs = [load(f) for f in frames]
    k = key_frame(pxs)
    keyp = pxs[k]
    img = Image.open(picture).convert('RGB')
    Wu, Hu = img.size
    wide_w = min(MAX_W, int(Wu / ((Hu * 4 / 3) / W)) // 2 * 2)
    err, s, ox, oy = align(img, flat(keyp, additive), wide_w)
    rgb, _ = sample(img, wide_w, H, s, ox, oy)
    master = to_modes(rgb[..., :3], additive)
    x0 = (wide_w - W) // 2
    print('  lined up: size x%.3f, offset %+d, %+d; middle differs from the arcade by %.1f (0-255)' % (s, ox, oy, err))
    if err > 40:
        print('  WARNING: the picture does not look like the arcade frame it should extend; check my_wide_result.png')
    if not a.use_my_middle:
        master[:, x0:x0 + W] = arcade_modes(keyp)
    os.makedirs(pack, exist_ok=True)
    written, skipped = [], []
    for f, px in zip(frames, pxs):
        dx, g, e = match(px, keyp)
        if e > 0.2 and f != frames[k]:
            skipped.append(os.path.basename(f))
            continue
        if f == frames[k]:
            dx, g = 0, 1.0
        out = shift_wide(master, dx).astype(np.float32)
        out[..., :3] *= g
        out = np.clip(out, 0, 255).astype(np.uint8)
        out[:, x0:x0 + W] = arcade_modes(px)          # this frame's own arcade middle
        Image.fromarray(out, 'RGBA').save(os.path.join(pack, key_of(px) + '.png'))
        written.append(key_of(px))
    # preview: the key frame's replacement over grey, at 16:9 square pixels
    show = master.astype(np.float32)
    al = np.where(show[..., 3:4] > 0, 1.0, 0.0)
    prev = show[..., :3] * al + np.array([70, 70, 78], np.float32) * (1 - al)
    disp_w = int(round(wide_w * (H * 4 / 3) / W * 1080 / H))          # square pixels, 1080 high
    Image.fromarray(prev.astype(np.uint8), 'RGB').resize((disp_w, 1080), Image.BILINEAR).save(out_preview)
    print('  %d frame picture(s) written%s' % (len(written), (', %d left stretched (a different picture): %s' % (len(skipped), ', '.join(skipped[:6]) + (' ...' if len(skipped) > 6 else ''))) if skipped else ''))
    return written


jobs = []
if a.graphic:
    if not a.picture:
        raise SystemExit('--graphic needs --picture')
    jobs.append((os.path.join(art, a.graphic.replace('/', os.sep)), a.picture,
                 os.path.splitext(a.picture)[0] + '_result.png'))
else:
    for d in sorted(glob.glob(os.path.join(work, '*'))):
        pic = os.path.join(d, 'my_wide.png')
        if os.path.exists(pic):
            owner, g = os.path.basename(d).split('__', 1)
            jobs.append((os.path.join(art, owner, g), pic, os.path.join(d, 'my_wide_result.png')))
if not jobs:
    raise SystemExit('No pictures to apply: put a my_wide.png in a widescreen_work\\1_worth_drawing folder.')
total = 0
for gd, pic, prev in jobs:
    print(os.path.relpath(gd, art))
    total += len(apply(gd, pic, prev))
if not a.no_copy:
    for dest in (os.path.join(root, 'recomp', 'widescreen_art'), os.path.join(root, 'dist', 'ReSho 64', 'widescreen_art')):
        if os.path.isdir(os.path.dirname(dest)):
            os.makedirs(dest, exist_ok=True)
            for f in glob.glob(os.path.join(pack, '*.png')):
                shutil.copy2(f, dest)
            print('copied to', dest)
print('%d picture(s) for the game in %s' % (total, pack))
