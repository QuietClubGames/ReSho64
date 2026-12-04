"""The names the installer and the installed game go by. The one place to change them
(with recomp/runtime/product.h, which holds the same names for the game itself).


Used by make_package.py (Setup.exe, README) and build_from_rom.py (the game's exe name and version details).
"""
PRODUCT = "ReSho 64"                       # the PC version's own name (chosen by the owner, 2026-11-12): Setup title, shortcuts, install folder
FILE_NAME = "ReSho64"                      # the same without the space, for file names (the exe, the Setup download)
GAME = "Samurai Shodown 64"                # the arcade game it runs
EXE = FILE_NAME + ".exe"
VERSION = "0.1.4"
PUBLISHER = "QuietClubGames"
DESCRIPTION = "%s (%s PC port)" % (PRODUCT, GAME)
COPYRIGHT = "%s code: see the licenses folder. %s is a trademark of its owners." % (PRODUCT, GAME)
