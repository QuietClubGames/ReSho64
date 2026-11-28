"""Make a save-memory file with the game's developer "debug dip" switches set.

  debugdip.py <out.nvram> [N=VV ...]      N = dip number 1-8, VV = hex byte   e.g.  3=80 4=40

The eight debug dip bytes are in the arcade's save memory at 0x2010-0x2017 (the settings block that starts
with "BACKUP M" at 0x2000); the released game still reads them. NOTES.md, "Debug dips", lists every switch.
Starts from recomp/tm_base.nvram (made by: tools/testmenu.py base 0 --frames 1600).
"""
import os, sys

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
nv = bytearray(open(os.path.join(root, 'recomp', 'tm_base.nvram'), 'rb').read())
for a in sys.argv[2:]:
    n, v = a.split('=')
    nv[0x2010 + int(n) - 1] = int(v, 16)
open(sys.argv[1], 'wb').write(nv)
print(sys.argv[1], 'dips:', nv[0x2010:0x2018].hex(' '))
