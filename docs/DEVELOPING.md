# Developing the Samurai Shodown 64 recomp

This is a static recompilation: the game's MIPS code is translated to C by
[N64Recomp](https://github.com/N64Recomp/N64Recomp) and compiled with a hand-written runtime that stands in
for the Hyper Neo Geo 64 hardware. The runtime, tools and installer come from
[ReBuriki](https://github.com/QuietClubGames/ReBuriki) (Buriki One, on the same board). `NOTES.md` is the
project diary: what was found, how, and what is still open. This page is the short version of how to build
and test.

Nothing made from the ROMs is ever committed or shipped. The repository holds no game code or data; builds
are made from your own ROM sets.

The PC version's name, "ReSho 64" (file names use "ReSho64"), is in two places: `recomp/runtime/product.h` and
`tools/install/product.py`.

## Layout

| Path | What |
|---|---|
| `recomp/sams64.toml` | N64Recomp configuration |
| `recomp/runtime/` | The runtime: memory map and interrupts (`hw.cpp`), 2D and 3D video (`video.cpp`, `video3d.cpp`), the Direct3D 11 renderer (`hd3d.cpp`), sound board (`sound.cpp`, `l7a1045.cpp`, `audiocpu/`), I/O board (`io_board.cpp`, `iomcu/`), front end (`frontend/`), names (`product.h`) |
| `tools/build_image.py` | Rebuilds the game's RAM layout from the program ROMs (what gets translated) |
| `tools/data/` | Function address lists for the game code and BIOS (addresses only) |
| `tools/extra_functions.txt`, `tools/manual_jump_tables.txt` | Corrections to the automatic function list; jump tables the translator misses |
| `tools/*.py` | Build steps: symbols, function table, header, fixes to the generated C |
| `tools/install/` | The installer: `setup_win32.c`, `build_from_rom.py`, `make_package.py`, names in `product.py` |
| `licenses/`, `LICENSE.md` | Licences |

## What you need

- Windows 10 or 11, 64-bit.
- [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) on PATH (`clang++`, `x86_64-w64-mingw32-clang++`).
- Python 3.11 or newer (Pillow as well, for packaging; `capstone` for `tools/xref.py`).
- N64Recomp built in `third_party/N64Recomp/build/N64Recomp.exe`. (On the original machine `third_party` is a
  folder link to ReBuriki's.)
- Your own `sams64.zip` and `hng64.zip`.

## Building

The quickest way is the same script Setup runs. It checks the ROM sets, translates, compiles and installs
into a folder of your choice:

    python tools/install/build_from_rom.py --rom sams64.zip --bios hng64.zip --dest dist/dev --keep-work

`tools/build_recomp.ps1` is the developer build (unpacked ROMs in `roms/sams64` and `roms/hng64`, output
`recomp/sams64.exe`, a console program). `-Fast` recompiles only the runtime and relinks; `-Ghidra` redoes
function discovery.

## Running and testing

The exe takes options for automated runs (the full list is at the top of `recomp/runtime/main.cpp`):

    sams64.exe --headless --no-sound --frames 3000 --input-script "1800=coin1;1806=;1900=p1start;1906=;2100=p1b1;2106="
    sams64.exe --frames 3500 --no-throttle --shot-every 300 --shot-dir shots --set picture_shape=3

- `--headless` runs without a window as fast as possible, with the Japanese BIOS, a zero clock and no save
  memory, so two runs with the same input script give the same result. At the end it prints a fingerprint of
  main RAM. The title is up from about frame 1700.
- `--dump-dir` with `--dump-every` or `--dump-frames` saves the 512x448 picture; `--shot-every` saves the
  window. `tools/contact_sheet.py` and `tools/bmp2png.py` turn them into PNGs.
- `--set key=value` changes a `settings.ini` value for one run. `--menu-test PAGE --menu-shot FILE.bmp`
  photographs a menu page.
- `python tools\testmenu.py` drives the arcade's operator Test menu and shows which save-memory bytes an
  option changes; `python tools\optram.py` looks for a setting's copy in RAM.
- Online play (menu: Online) can also be started from the command line: `--netplay-host PORT` on one copy and
  `--netplay-join ADDRESS[:PORT]` on the other. `python tools\netplay_test.py` runs two linked copies through
  a simulated bad connection and checks they end up identical to an ordinary run.
- Environment variables for diagnostics are listed in `NOTES.md` and in ReBuriki's (`SAMS64_3DDUMP`,
  `SAMS64_LOG3D`, `SAMS64_SPRITES`, `SAMS64_RAMDUMP`, `SAMS64_POKE`, `SAMS64_WATCH`, `SAMS64_SAVETEST`,
  `SAMS64_LOGVBL`, `SAMS64_TEST_HOLD` and others).

## Packaging

    python tools/install/make_package.py

makes `dist/ReSho64-Setup/` and `dist/ReSho64-Setup.zip`: Setup.exe, a trimmed Python, a trimmed clang++,
N64Recomp and this project's source. It lists the source with `git ls-files`, so the folder must be a git
repository. Test it by unzipping somewhere clean and running
`Setup.exe "/rom=..." "/bios=..." "/dest=..." /silent /noshortcuts /noregister` with PATH cut down to Windows'
own folders.
