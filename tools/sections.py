"""The code sections that get recompiled. Shared by make_symbols.py and the build script.

Each section is a raw big-endian code image loaded at `vram`. Only functions whose entry
falls inside [lo, hi) are recompiled.

The function lists (tools/data/functions_*.txt: start and end address per line) come from Ghidra's
analysis (build_recomp.ps1 -Ghidra). They hold addresses only, no game code, and are kept in the
repository so a build needs neither Ghidra nor Java. They fit Samurai Shodown 64 (set sams64) and BIOS brom1.bin.
"""
import os
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
# Where the code images made from the ROMs are (and the combined ROM goes). The installer's build
# (tools/install/build_from_rom.py) points this at its own scratch folder with SAMS64_WORK.
WORK = os.environ.get('SAMS64_WORK') or os.path.join(ROOT, 'work')

def p(*parts):
    return os.path.join(ROOT, *parts)

def w(name):
    return os.path.join(WORK, name)

# The game's code areas inside the RAM image (see tools/build_image.py for how it gets there).
GAME_RANGES = [
    (0x80000A98, 0x80000D00),   # helpers next to the exception handler (register save/restore, Status)
    (0x80001000, 0x800012E0),   # the loader the BIOS starts (entry 0x80001000)
    (0x800C0000, 0x8015EB00),   # the game
]

SECTIONS = [
    # Main RAM 0x80000000-0x802FFFFF as the game's loader leaves it. Code is only in GAME_RANGES;
    # the rest is data, kept in the image so jump tables can be read.
    dict(name='.text', image=w('sams64_ram_80000000.bin'), vram=0x80000000,
         funcs=p('tools', 'data', 'functions_game.txt'), extra=p('tools', 'extra_functions.txt'),
         ranges=GAME_RANGES),
    # BIOS service routines: BIOS 0x8000-0xBFFF, recompiled at their original address (0x9FC08000+).
    dict(name='.bios', image=w('bios_9fc00000.bin'), vram=0x9FC00000,
         funcs=p('tools', 'data', 'functions_bios.txt'), extra=None,
         ranges=[(0x9FC08100, 0x9FC0C000)],
         # The BIOS is hand-written assembly that N64Recomp doesn't fully understand, and the
         # game only uses a few services. So only functions listed here are included; the
         # runtime names any other service the game calls ("indirect call to ...").
         only={0x9FC08100, 0x9FC09300, 0x9FC09B04, 0x9FC09B24}),
]

COMBINED_ROM = w('recomp_rom.bin')
