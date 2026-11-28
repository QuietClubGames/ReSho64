"""Write recomp/runtime/wide_kinds.inc: which kind of full-screen picture each ripped picture is.

    python tools/wide_kinds.py

For the widescreen menu's choice per kind of picture (special move, sword clash, round won ...). The game
recognises a picture by the same fingerprint it uses for the player's own widescreen art (a CRC of the
picture, see recomp/runtime/wide_art.cpp, wide_art_key): this lists the fingerprint of every frame of every
ripped graphic in extracted_art/ that tools/widescreen_moments.txt labels, with its kind. Only numbers are
written (no picture data). Needs the rip (tools/extract_art.py) and numpy + Pillow.
"""
import glob, os, zlib
import numpy as np
from PIL import Image

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
art = os.path.join(root, 'extracted_art')

# label text (tools/widescreen_moments.txt) -> kind number (recomp/runtime/video.cpp, WIDE_KIND_*)
KINDS = [
    ('Special move:', 1),
    ('Sword clash', 2),
    ('Round won', 3),
    ('Super move', 4),
    ('Match decided', 5),
    ('End of the match', 6),
    ('The background changes', 7),
]


def key_of(px):
    b = np.ascontiguousarray(px).tobytes()
    half = len(b) // 2
    return (zlib.crc32(b[:half]) & 0xffffffff) << 32 | (zlib.crc32(b[half:]) & 0xffffffff)


table = {}
count = {}
clash = set()
for line in open(os.path.join(root, 'tools', 'widescreen_moments.txt'), encoding='utf-8'):
    if line.startswith('#') or '\t' not in line:
        continue
    name, label = line.rstrip('\n').split('\t', 1)
    kind = next((k for t, k in KINDS if label.startswith(t)), 0)
    if not kind:
        continue
    owner, g = name.split('__', 1)
    files = glob.glob(os.path.join(art, owner, g, 'frame_*.png')) + glob.glob(os.path.join(art, owner, g, 'extra_*.png'))
    for f in files:
        px = np.asarray(Image.open(f).convert('RGBA'))
        if px.shape != (448, 512, 4):
            continue
        k = key_of(px)
        if table.get(k, kind) != kind:
            clash.add(k)                       # the same picture in two kinds (a faint frame): left out
        table[k] = kind
    count[kind] = count.get(kind, 0) + len(files)

out = os.path.join(root, 'recomp', 'runtime', 'wide_kinds.inc')
with open(out, 'w', encoding='utf-8', newline='\n') as f:
    f.write('// Made by tools/wide_kinds.py: fingerprint (wide_art_key) -> kind of full-screen picture. Sorted.\n')
    for k in sorted(set(table) - clash):
        f.write('{0x%016xull, %d},\n' % (k, table[k]))
print(len(table) - len(clash), 'fingerprints (%d shared by two kinds left out);' % len(clash), ', '.join('kind %d: %d' % (k, count[k]) for k in sorted(count)))
