"""List code addresses that the game's data or code points at but the function list doesn't start a function at.

Functions reached only through pointers (tables of handlers, callbacks) are invisible to the
call-target search. This looks for 32-bit values that land in the code ranges:
  - words in the data areas of the RAM image
  - "lui + addiu/ori" pairs in the code
and prints those that look like a function start (right after a return or jump and its delay
slot, or a stack-frame "addiu sp, sp, -N") but aren't in the list. Jump-table labels (targets in
the middle of a function) are left out by that test.

Usage: find_pointer_targets.py [--all]     (--all also prints the ones that don't look like starts)
Paste the addresses into tools/extra_functions.txt after checking them.
"""
import os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from sections import SECTIONS, GAME_RANGES

sec = SECTIONS[0]
img = open(sec['image'], 'rb').read()
base = sec['vram']
W = struct.unpack('>%dI' % (len(img) // 4), img)
show_all = '--all' in sys.argv


def in_code(a):
    return any(lo <= a < hi for lo, hi in GAME_RANGES)


def word(a):
    return W[(a - base) // 4]


known = set()
bodies = []
for line in open(sec['funcs']):
    e, end = (int(x, 16) for x in line.split())
    known.add(e)
    bodies.append((e, end))
drop = set()
for line in open(sec['extra']):
    line = line.split('#')[0].strip()
    if line.startswith('-'):
        drop.add(int(line[1:], 16))
    elif line:
        known.add(int(line, 16))
known -= drop

cands = {}
# 1. data words
for i, x in enumerate(W):
    a = base + i * 4
    if in_code(a):
        continue
    if x & 3 == 0 and in_code(x) and x not in known:
        cands.setdefault(x, []).append('data %08X' % a)
# 2. lui + addiu/ori pairs in code (same register, within 4 instructions)
for lo, hi in GAME_RANGES:
    for a in range(lo, hi, 4):
        x = word(a)
        if x >> 26 != 15:
            continue
        rt, upper = (x >> 16) & 31, (x & 0xFFFF) << 16
        for b in range(a + 4, min(a + 20, hi), 4):
            y = word(b)
            op, rs, rt2, imm = y >> 26, (y >> 21) & 31, (y >> 16) & 31, y & 0xFFFF
            if op in (9, 13) and rs == rt and rt2 == rt:
                v = (upper + (imm - 0x10000 if op == 9 and imm & 0x8000 else imm)) & 0xFFFFFFFF if op == 9 else upper | imm
                if v & 3 == 0 and in_code(v) and v not in known:
                    cands.setdefault(v, []).append('code %08X' % a)
                break
            if op == 15 and rt2 == rt:
                break


def looks_like_start(a):
    first = word(a)
    if first >> 16 == 0x27BD and first & 0x8000:           # addiu sp, sp, -N
        return True
    if in_code(a - 8):
        prev = word(a - 8)
        if prev == 0x03E00008:                              # jr ra, then the delay slot
            return True
        # (after "j target" is not counted: that is how the cases of a switch end, and the data is
        #  full of jump tables pointing at those)
    return False


n = 0
for a in sorted(cands):
    ok = looks_like_start(a)
    if ok or show_all:
        n += ok
        print('%08X  %s  first word %08X  from %s%s' % (a, 'start' if ok else '?    ', word(a), ', '.join(cands[a][:3]),
                                                       ' ...' if len(cands[a]) > 3 else ''))
sys.stderr.write('%d pointer targets that look like function starts and are not in the list\n' % n)
