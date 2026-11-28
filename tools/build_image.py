"""Build the Samurai Shodown 64 program images from the ROM set.

Usage: build_image.py <roms dir> <work dir>

Writes into <work dir>:
  sams64_program_be.bin     the 16 MB cart program (002-pro1a..4a), big-endian
  sams64_ram_80000000.bin   main RAM 0x80000000-0x802FFFFF as the game's own loader leaves it:
                            this is what gets recompiled (code) and searched for jump tables

How the game gets into RAM (differs from Buriki One, where the BIOS copies everything):
  - The BIOS copies only a 4 KB loader: cart 0x200 -> RAM 0x1000 (header +0x50/+0x54/+0x58),
    and jumps to header +0x5C = 0x80001000.
  - The loader clears RAM and copies four blocks from the cart (through 0xA4000000):
        cart 0x000500 -> 0x80000800   0x000500 bytes   exception handler
        cart 0x000A00 -> 0x8006AA00   0x004960 bytes   small data (gp = 0x8006CA90)
        cart 0x005360 -> 0x800C0000   0x09EB00 bytes   the game's code
        cart 0x0A3E60 -> 0x80180000   0x148700 bytes   data
    then calls main at 0x800CEF50.
The block list is read out of the loader's own instructions and checked against the list
above, so a different revision of the game fails here instead of producing a wrong image.
"""
import os, struct, sys

roms, work = sys.argv[1], sys.argv[2]
EXPECT = [(0x000500, 0x80000800, 0x000500), (0x000A00, 0x8006AA00, 0x004960),
          (0x005360, 0x800C0000, 0x09EB00), (0x0A3E60, 0x80180000, 0x148700)]
RAM_IMAGE_SIZE = 0x300000


def interleave(lo_path, hi_path):
    a = open(lo_path, 'rb').read()
    b = open(hi_path, 'rb').read()
    il = bytearray(len(a) * 2)
    for i in range(0, len(a), 2):
        il[i * 2:i * 2 + 2] = a[i:i + 2]
        il[i * 2 + 2:i * 2 + 4] = b[i:i + 2]
    n = len(il) // 4
    return struct.pack('>%dI' % n, *struct.unpack('<%dI' % n, il))


d = os.path.join(roms, 'sams64')
be = interleave(os.path.join(d, '002-pro1a.81'), os.path.join(d, '002-pro2a.82'))
be += interleave(os.path.join(d, '002-pro3a.83'), os.path.join(d, '002-pro4a.84'))
if be[0x60:0x6E] != b'HYPER NEOGEO64':
    sys.exit('this does not look like a Hyper Neo Geo 64 program')
src, dst, words, entry = struct.unpack('>4I', be[0x50:0x60])
if (src, dst, words, entry) != (0x04000200, 0x00001000, 0x400, 0x80001000):
    sys.exit('unexpected cart header: %08X %08X %08X %08X' % (src, dst, words, entry))

# Read the loader's copies: each is "lui/ori a1 = 0xA4xxxxxx (source); lui/ori a0 = dest; lui/ori v1 = bytes".
loader = be[0x200:0x1200]
reg, found, cur = {}, [], {}
for i in range(0, 0x230, 4):
    x = struct.unpack('>I', loader[i:i + 4])[0]
    op, rs, rt, imm = x >> 26, (x >> 21) & 31, (x >> 16) & 31, x & 0xFFFF
    if op == 15:
        reg[rt] = imm << 16
    elif op in (9, 13) and rs == rt and rs in reg:
        v = (reg.pop(rs) + (imm - 0x10000 if (op == 9 and imm & 0x8000) else imm)) & 0xFFFFFFFF if op == 9 else reg.pop(rs) | imm
        if (v >> 24) == 0xA4:
            cur = {'src': v & 0x00FFFFFF}
        elif 'src' in cur and 'dst' not in cur and (v >> 28) == 8:
            cur['dst'] = v
        elif 'dst' in cur and v < 0x01000000:
            found.append((cur['src'], cur['dst'], v))
            cur = {}
blocks = []
for s, a, n in found:
    # the first copy is written "a2 = source, a1 = dest, a0 = bytes"; put it in the same order
    blocks.append((s, a, n))
if sorted(blocks) != sorted(EXPECT):
    print('loader copies found:', ['%06X->%08X+%X' % b for b in blocks])
    if set(EXPECT[1:]) - set(blocks):
        sys.exit('the loader does not match the revision this project was made for')
blocks = EXPECT

ram = bytearray(RAM_IMAGE_SIZE)
ram[0x1000:0x2000] = be[0x200:0x1200]                      # the BIOS's copy of the loader
for s, a, n in blocks:
    ram[a - 0x80000000:a - 0x80000000 + n] = be[s:s + n]

os.makedirs(work, exist_ok=True)
open(os.path.join(work, 'sams64_program_be.bin'), 'wb').write(be)
open(os.path.join(work, 'sams64_ram_80000000.bin'), 'wb').write(ram)
print('program %d MB; RAM image %d MB; blocks: %s' % (len(be) >> 20, len(ram) >> 20,
      ', '.join('%06X->%08X+%X' % b for b in blocks)))
