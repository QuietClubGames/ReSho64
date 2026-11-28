"""Small code-reading helpers for the RAM image (needs the capstone package; a developer tool only).

  xref.py dis <start_hex> <end_hex>      disassemble a range
  xref.py func <addr_hex>                disassemble the function containing the address
  xref.py calls <addr_hex>               who calls (jal) this address
  xref.py const <hex> [mask_hex]         code that builds this 32-bit constant with lui + addiu/ori
                                         (with a mask: constants where value & mask == hex)
  xref.py lui <hex16>                    every "lui reg, 0xXXXX"
  xref.py ptr <addr_hex>                 data words equal to this value
"""
import os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from sections import SECTIONS, GAME_RANGES

sec = SECTIONS[0]
img = open(sec['image'], 'rb').read()
base = sec['vram']
W = struct.unpack('>%dI' % (len(img) // 4), img)
funcs = sorted(int(l.split()[0], 16) for l in open(sec['funcs']))
for line in open(sec['extra']):
    line = line.split('#')[0].strip()
    if line and not line.startswith('-'):
        funcs.append(int(line, 16))
funcs = sorted(set(funcs))


def word(a):
    return W[(a - base) // 4]


def func_of(a):
    import bisect
    i = bisect.bisect_right(funcs, a) - 1
    return funcs[i] if i >= 0 else 0


def func_end(f):
    import bisect
    i = bisect.bisect_right(funcs, f)
    end = funcs[i] if i < len(funcs) else f + 0x1000
    for lo, hi in GAME_RANGES:
        if lo <= f < hi:
            end = min(end, hi)
    return end


def dis(a, b):
    from capstone import Cs, CS_ARCH_MIPS, CS_MODE_MIPS64, CS_MODE_BIG_ENDIAN
    md = Cs(CS_ARCH_MIPS, CS_MODE_MIPS64 | CS_MODE_BIG_ENDIAN)
    pc = a
    while pc < b:
        w = img[pc - base:pc - base + 4]
        ins = next(md.disasm(w, pc), None)
        mark = '>' if pc in funcs else ' '
        print('%s %08X  %s  %s' % (mark, pc, w.hex(), (ins.mnemonic + ' ' + ins.op_str) if ins else '?'))
        pc += 4


def code_addrs():
    for lo, hi in GAME_RANGES:
        for a in range(lo, hi, 4):
            yield a


cmd = sys.argv[1]
if cmd == 'dis':
    dis(int(sys.argv[2], 16), int(sys.argv[3], 16))
elif cmd == 'func':
    f = func_of(int(sys.argv[2], 16))
    dis(f, func_end(f))
elif cmd == 'calls':
    t = int(sys.argv[2], 16)
    want = 0x0C000000 | ((t & 0x0FFFFFFF) >> 2)
    for a in code_addrs():
        if word(a) == want:
            print('%08X  in func_%08X' % (a, func_of(a)))
elif cmd == 'lui':
    v = int(sys.argv[2], 16)
    for a in code_addrs():
        x = word(a)
        if x >> 26 == 15 and x & 0xFFFF == v:
            print('%08X  in func_%08X  reg %d' % (a, func_of(a), (x >> 16) & 31))
elif cmd == 'const':
    v = int(sys.argv[2], 16)
    mask = int(sys.argv[3], 16) if len(sys.argv) > 3 else 0xFFFFFFFF
    for a in code_addrs():
        x = word(a)
        if x >> 26 != 15:
            continue
        rt, upper = (x >> 16) & 31, (x & 0xFFFF) << 16
        if upper & mask == v & mask and mask & 0xFFFF == 0:
            print('%08X  in func_%08X  lui only -> %08X' % (a, func_of(a), upper))
            continue
        for b in range(a + 4, a + 24, 4):
            y = word(b)
            op, rs, rt2, imm = y >> 26, (y >> 21) & 31, (y >> 16) & 31, y & 0xFFFF
            if op in (9, 13) and rs == rt:
                c = (upper + (imm - 0x10000 if op == 9 and imm & 0x8000 else imm)) & 0xFFFFFFFF if op == 9 else upper | imm
                if c & mask == v & mask:
                    print('%08X  in func_%08X  -> %08X' % (a, func_of(a), c))
                break
elif cmd == 'ptr':
    v = int(sys.argv[2], 16)
    for i, x in enumerate(W):
        if x == v:
            print('%08X' % (base + i * 4))
