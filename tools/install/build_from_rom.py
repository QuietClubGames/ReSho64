#!/usr/bin/env python3
"""
Build a playable Samurai Shodown 64 from the player's own ROMs: the step Setup runs on their PC.

    python tools/install/build_from_rom.py --rom sams64.zip --bios hng64.zip --dest "D:/Games/ReSho 64"

1. check the ROM sets by checksum and unpack what the game reads   (any file names, any MAME version)
2. cut the game's code out of the program ROMs
3. translate it to C                        (N64Recomp, then tools/fix_generated.py)
4. compile and link                         (64-bit clang++, in parallel)
5. start the new game once without a window to make sure it boots
6. copy the game and its ROM data to --dest  (settings, saves and controls already there are kept)
7. make the Widescreen page's preview pictures (make_previews.py: five short fights without a window)
(and between 5 and 6, the game's icon from its own title logo: make_rom_icon, rom_art.py)

Nothing made from the ROMs is ever shipped: this script makes it on the player's machine. Lines starting
with "@@" are for Setup: "@@progress <0-100> <text>", "@@error <text>", "@@done <path to exe>".

Everything is written under <dest>/_build (removed afterwards) and <dest>; the source folder is only read.
"""
import argparse
import concurrent.futures
import ctypes
import os
import shutil
import struct
import subprocess
import sys
import time
import traceback
import zipfile
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import product  # noqa: E402

NO_WINDOW = getattr(subprocess, "CREATE_NO_WINDOW", 0)   # no console windows flashing up under Setup
LIBS = ["user32", "gdi32", "winmm", "d3d11", "dxgi", "ole32", "ws2_32", "shell32", "advapi32"]
RUNTIME_SUBDIRS = ["iomcu", "audiocpu", "frontend"]      # I/O board MCU, sound CPU, PC front end

# What the game reads at run time: (file name, size, CRC-32). Samurai Shodown 64 (MAME "sams64") and
# the Hyper Neo Geo 64 system ROMs (MAME "hng64"). Of the 16 texture ROMs only the first four are read (the
# other twelve are copies for the board's other rendering units).
GAME_ROMS = [
    ("002-pro1a.81", 0x400000, 0xE5B907C5), ("002-pro2a.82", 0x400000, 0x803ED2EB),
    ("002-pro3a.83", 0x400000, 0x582156A7), ("002-pro4a.84", 0x400000, 0x5A8291E9),
    ("002-sc01a.41", 0x400000, 0x77C3DF69), ("002-sc02a.42", 0x400000, 0x60065174),
    ("002-sc03a.43", 0x400000, 0x5D4A5289), ("002-sc04a.44", 0x400000, 0xAA5536FA),
    ("002-sc05a.45", 0x400000, 0xFD242BEE), ("002-sc06a.46", 0x400000, 0x87AFC297),
    ("002-sc07a.47", 0x400000, 0xE01E8A95), ("002-sc08a.48", 0x400000, 0xA17464D0),
    ("002-sp01a.53", 0x400000, 0xC73CF9B4), ("002-sp02a.54", 0x400000, 0x04B0ECC8),
    ("002-sp03a.55", 0x400000, 0x13C80B74), ("002-sp04a.56", 0x400000, 0xB1A6A06D),
    ("002-sp05a.57", 0x400000, 0xFA71E825), ("002-sp06a.58", 0x400000, 0x1BCFE48E),
    ("002-sp07a.59", 0x400000, 0xA5049BD7), ("002-sp08a.60", 0x400000, 0xC2E57813),
    ("002-tx01a.1", 0x400000, 0x233749B5), ("002-tx02a.2", 0x400000, 0xD5074BE2),
    ("002-tx03a.3", 0x400000, 0x68C313F7), ("002-tx04a.4", 0x400000, 0xF7DAC24F),
    ("002-vt01a.17", 0x400000, 0x403FD7FD), ("002-vt02a.18", 0x400000, 0xE1885905),
    ("002-vt03a.19", 0x400000, 0x2074A6A6), ("002-vt04a.20", 0x400000, 0xAEFC4D94),
    ("002-vt05a.21", 0x400000, 0xD32EE9CB), ("002-vt06a.22", 0x400000, 0x13BF3636),
    ("002-sd01a.77", 0x400000, 0x6215036B), ("002-sd02a.78", 0x400000, 0x32B28310),
    ("002-sd03a.79", 0x400000, 0x53591413),
]
SYSTEM_ROMS = [   # (name, size, crc, required)
    ("brom1.bin", 0x80000, 0xA30DD3DE, True),          # BIOS, Japan: the game's code is matched to this one
    ("tmp87ph40an.bin", 0x8000, 0xB70DF21F, True),     # the I/O board's microcontroller (controls)
    ("bios_us.bin", 0x80000, 0xAB5948D6, False),       # BIOS, USA: English (the default region)
    ("bios_export.bin", 0x80000, 0xBBF07EC6, False),   # BIOS, export: English
    ("bios_korea.bin", 0x80000, 0xAC953E2E, False),    # BIOS, Korea
]


def say(*parts):
    print(*parts, flush=True)


def progress(pct, text):
    say(f"@@progress {int(pct)} {text}")


_cleanup = []     # the scratch folder, removed if the build stops (unless --keep-work)
SCRATCH = "_build"
SCRATCH_MARK = ".setup-scratch"     # in <dest>/_build: Setup made this folder, so Setup may delete it


def fail(text):
    say(f"@@error {text}")
    for d in _cleanup:
        shutil.rmtree(d, ignore_errors=True)
    sys.exit(1)


def plain_path_hint(path):
    """Older Windows versions can't give the build tools a folder name with letters outside the PC's own set."""
    if path.isascii():
        return ""
    return " Try an install folder whose path has only plain English letters, such as C:\\Games\\" + product.PRODUCT + "."


def run(cmd, cwd, what, env=None, hint=""):
    """Run a step, echoing its output into the log; stop with a readable error if it fails."""
    say("> " + " ".join(os.path.basename(c) if i == 0 else c for i, c in enumerate(cmd)))
    p = subprocess.run(cmd, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                       encoding="utf-8", errors="replace", creationflags=NO_WINDOW)
    if p.stdout:
        say(p.stdout.rstrip())
    if p.returncode != 0:
        fail(f"{what} failed (see setup.log).{hint}")
    return p.stdout or ""


def total_ram_gb():
    class MS(ctypes.Structure):
        _fields_ = [("len", ctypes.c_ulong), ("load", ctypes.c_ulong), ("total", ctypes.c_ulonglong),
                    ("avail", ctypes.c_ulonglong), ("pf_total", ctypes.c_ulonglong), ("pf_avail", ctypes.c_ulonglong),
                    ("v_total", ctypes.c_ulonglong), ("v_avail", ctypes.c_ulonglong), ("ext", ctypes.c_ulonglong)]
    try:
        m = MS()
        m.len = ctypes.sizeof(MS)
        ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(m))
        return m.total / 2**30
    except Exception:
        return 8.0


def find_tool(folder, name, what):
    """<folder>/name or <folder>/bin/name; without a folder, look on PATH (developer machine)."""
    if folder:
        for p in (os.path.join(folder, name), os.path.join(folder, "bin", name)):
            if os.path.isfile(p):
                return p
        return None
    return shutil.which(name)


# ------------------------------------------------------------------ 1. the ROM sets
def open_sets(paths):
    """All files in the given zips, by (size, crc): MAME names differ between versions, checksums don't."""
    found = {}
    zips = []
    for path in paths:
        if not path:
            continue
        try:
            z = zipfile.ZipFile(path)
        except (OSError, zipfile.BadZipFile):
            fail(f"{os.path.basename(path)} can't be read as a zip file. Is the download complete?")
        zips.append(z)
        for info in z.infolist():
            found.setdefault((info.file_size, info.CRC), (z, info))
    return found, zips


def check_sets(found, game_zip, bios_zip):
    missing = [n for n, size, crc in GAME_ROMS if (size, crc) not in found]
    if missing:
        if len(missing) == len(GAME_ROMS):
            fail(f"{os.path.basename(game_zip)} is not Samurai Shodown 64. Choose the MAME set sams64.zip "
                 "(Samurai Shodown 64 / Samurai Spirits / Paewang Jeonseol 64).")
        fail(f"{os.path.basename(game_zip)} is not the Samurai Shodown 64 set this needs: {len(missing)} of the "
             f"{len(GAME_ROMS)} files it must hold are missing or different (the first is {missing[0]}). "
             "It needs MAME's sams64.zip, complete.")
    missing = [n for n, size, crc, req in SYSTEM_ROMS if req and (size, crc) not in found]
    if missing:
        if not bios_zip:
            fail("The Hyper Neo Geo 64 system ROMs are needed too. Choose the MAME set hng64.zip.")
        fail(f"{os.path.basename(bios_zip)} is missing {' and '.join(missing)}. It needs MAME's hng64.zip from a "
             "recent MAME version (one that includes the I/O board file tmp87ph40an.bin).")
    optional = [n for n, size, crc, req in SYSTEM_ROMS if not req and (size, crc) not in found]
    for n in optional:
        say(f"note: {n} is not in the system ROM set; that region will fall back to Japan")


def unpack(found, folder, name, size, crc):
    z, info = found[(size, crc)]
    os.makedirs(folder, exist_ok=True)
    out = os.path.join(folder, name)
    check = 0
    try:
        with z.open(info) as src, open(out, "wb") as dst:
            while True:
                block = src.read(1 << 20)
                if not block:
                    break
                check = zlib.crc32(block, check)
                dst.write(block)
    except (zipfile.BadZipFile, zlib.error, EOFError):
        check = None                                   # damaged data inside the zip
    except (NotImplementedError, RuntimeError) as e:   # a compression method or encryption Python can't read
        say(f"{name}: {e}")
        fail(f"{name} is packed in the zip in a way Setup can't read. Unpack the set and zip it again normally.")
    if check != crc:
        fail(f"{name} did not unpack correctly (the zip file may be damaged).")
    return out


def unpack_sets(found, roms):
    todo = [("sams64", n, s, c) for n, s, c in GAME_ROMS] + \
           [("hng64", n, s, c) for n, s, c, _ in SYSTEM_ROMS if (s, c) in found]
    total = sum(t[2] for t in todo)
    done = 0
    for folder, name, size, crc in todo:
        unpack(found, os.path.join(roms, folder), name, size, crc)
        done += size
        progress(4 + 14 * done / total, f"Unpacking your ROMs ({done >> 20} of {total >> 20} MB)")


# The installed game reads its ROMs straight from the player's zips (ReSho64 #6, 2026-12-21): Setup copies them
# into <dest>/roms as these names and lists in roms/zips.txt which entry each ROM file is (runtime/romfs.cpp).
# The unpacked folders are only used while building, and kept only if the game can't start from the zips.
ZIP_COPIES = {"game": "sams64.zip", "bios": "hng64.zip"}
ZIP_LIST = "zips.txt"


def zip_plan(found, rom, bios):
    """[(set/file, zip copy name, entry name)] and {source zip: copy name}, or None if an entry is packed in a way
    the game's own reader doesn't read (it reads stored and Deflate entries, what MAME sets use)."""
    todo = [("sams64", n, s, c) for n, s, c in GAME_ROMS] + \
           [("hng64", n, s, c) for n, s, c, _ in SYSTEM_ROMS if (s, c) in found]
    copies, lines = {}, []
    for folder, name, size, crc in todo:
        z, info = found[(size, crc)]
        if info.compress_type not in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED) or info.flag_bits & 1:
            say(f"{name}: packed with method {info.compress_type}; the ROMs stay unpacked")
            return None
        src = os.path.abspath(z.filename)
        if src not in copies:
            copies[src] = ZIP_COPIES["game" if src == rom else "bios"]
        lines.append((f"{folder}/{name}", copies[src], info.filename))
    return lines, copies


def use_zips(plan, dest, exe):
    """Swaps the installed unpacked ROM folders for the zips, if the game starts from them; else leaves them."""
    lines, copies = plan
    rdir = os.path.join(dest, "roms")
    try:
        for src, name in copies.items():
            shutil.copyfile(src, os.path.join(rdir, name))
        with open(os.path.join(rdir, ZIP_LIST), "w", encoding="utf-8", newline="\n") as f:
            f.write("# ROM file <tab> zip in this folder <tab> its name in the zip (written by Setup)\n")
            for key, zname, entry in lines:
                f.write(f"{key}\t{zname}\t{entry}\n")
        aside = []
        for sub in ("sams64", "hng64"):            # out of the way, so the test below reads the zips
            if os.path.isdir(os.path.join(rdir, sub)):
                os.rename(os.path.join(rdir, sub), os.path.join(rdir, "_" + sub))
                aside.append(sub)
        p = subprocess.run([exe, "--headless", "--no-sound", "--no-nvram", "--frames", "120", "--roms", rdir],
                           cwd=dest, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace",
                           creationflags=NO_WINDOW, timeout=300)
        if p.returncode == 0:
            for sub in aside:
                shutil.rmtree(os.path.join(rdir, "_" + sub), ignore_errors=True)
            say("ROMs: the game reads them from the zips (" + ", ".join(sorted(copies.values())) + ")")
            return True
        say("\n".join((p.stdout or "").splitlines()[-8:]))
        say("ROMs: the game didn't start from the zips; keeping them unpacked")
        for sub in aside:
            os.rename(os.path.join(rdir, "_" + sub), os.path.join(rdir, sub))
    except (OSError, subprocess.SubprocessError) as e:
        say(f"ROMs: keeping them unpacked ({e})")
        for sub in ("sams64", "hng64"):
            if os.path.isdir(os.path.join(rdir, "_" + sub)) and not os.path.isdir(os.path.join(rdir, sub)):
                os.rename(os.path.join(rdir, "_" + sub), os.path.join(rdir, sub))
    for name in [ZIP_LIST] + list(ZIP_COPIES.values()):
        try:
            os.remove(os.path.join(rdir, name))
        except OSError:
            pass
    return False


# ------------------------------------------------------------------ 2. the code images
def make_images(roms, work, env):
    """The game's code as its own loader leaves it in RAM (tools/build_image.py), and the BIOS."""
    os.makedirs(work, exist_ok=True)
    run([sys.executable, os.path.join(SRC, "tools", "build_image.py"), roms, work], work, "Reading the game's code", env)
    shutil.copyfile(os.path.join(roms, "hng64", "brom1.bin"), os.path.join(work, "bios_9fc00000.bin"))


# ------------------------------------------------------------------ 4. compile + link
def compile_all(build, clangxx, jobs):
    rt = os.path.join(SRC, "recomp", "runtime")
    gen = os.path.join(build, "recomp", "generated")
    hdr = os.path.join(build, "recomp", "gen_runtime")           # recomp.h, func_table.cpp
    odir = os.path.join(build, "obj")
    os.makedirs(odir, exist_ok=True)
    inc = ["-I", rt, "-I", hdr, "-I", gen]
    tasks = []
    for f in sorted(os.listdir(gen)):
        if f.startswith("funcs_") and f.endswith(".c"):
            tasks.append((os.path.join(gen, f), "gen_" + f, "-O1"))
    tasks.append((os.path.join(hdr, "func_table.cpp"), "func_table.cpp", "-O2"))
    for sub in [""] + RUNTIME_SUBDIRS:
        d = os.path.join(rt, sub)
        for f in sorted(os.listdir(d)):
            if f.endswith(".cpp") and f != "func_table.cpp":
                tasks.append((os.path.join(d, f), (sub + "_" if sub else "rt_") + f, "-O2"))
    tasks.sort(key=lambda t: -os.path.getsize(t[0]))             # biggest first, so the slowest don't finish last

    def one(task):
        src, name, opt = task
        obj = os.path.join(odir, name + ".o")
        cmd = [clangxx, "-x", "c++", "-std=c++20", opt, "-w"] + inc + ["-c", src, "-o", obj]
        p = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace",
                           creationflags=NO_WINDOW)
        return src, obj, p.returncode, p.stdout

    objs, done = [], 0
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as ex:
        futs = [ex.submit(one, t) for t in tasks]
        for f in concurrent.futures.as_completed(futs):
            src, obj, rc, out = f.result()
            done += 1
            if out.strip():
                say(out.rstrip())
            if rc != 0:
                fail(f"Compiling {os.path.basename(src)} failed (see setup.log).")
            objs.append(obj)
            progress(34 + 56 * done / len(tasks), f"Compiling the game ({done} of {len(tasks)})")
    return objs


# The manifest makes Windows (10 version 1903 and later) give the game its file paths as UTF-8, so it
# runs from folders whose names have characters outside the PC's own code page (a user name in another
# alphabet, for example). The game's code uses the ordinary narrow file functions throughout.
# It also declares the game DPI-aware: on a display scaled to 125% or more, Windows would otherwise
# draw the game at a lower resolution and stretch it, blurring the picture.
GAME_MANIFEST = """<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0">
  <application xmlns="urn:schemas-microsoft-com:asm.v3">
    <windowsSettings>
      <activeCodePage xmlns="http://schemas.microsoft.com/SMI/2019/WindowsSettings">UTF-8</activeCodePage>
      <dpiAware xmlns="http://schemas.microsoft.com/SMI/2005/WindowsSettings">true</dpiAware>
      <dpiAwareness xmlns="http://schemas.microsoft.com/SMI/2016/WindowsSettings">PerMonitorV2</dpiAwareness>
    </windowsSettings>
  </application>
</assembly>
"""

GAME_RC = """%(icon)s
1 24 "game.manifest"
1 VERSIONINFO
FILEVERSION %(n)s
PRODUCTVERSION %(n)s
FILEOS 0x40004
FILETYPE 0x1
BEGIN
  BLOCK "StringFileInfo"
  BEGIN
    BLOCK "040904B0"
    BEGIN
      VALUE "CompanyName", "%(publisher)s"
      VALUE "FileDescription", "%(description)s"
      VALUE "FileVersion", "%(v)s"
      VALUE "InternalName", "%(product)s"
      VALUE "LegalCopyright", "%(copyright)s"
      VALUE "OriginalFilename", "%(exe)s"
      VALUE "ProductName", "%(product)s"
      VALUE "ProductVersion", "%(v)s"
    END
  END
  BLOCK "VarFileInfo"
  BEGIN
    VALUE "Translation", 0x409, 1200
  END
END
"""


def resource_object(build, clangxx):
    """The game's icon and version details. The icon: rom_icon.ico in the build folder, the game's own title logo
    made from the player's ROMs (make_rom_icon), or else tools/install/game.ico (make_package.py's)."""
    windres = os.path.join(os.path.dirname(clangxx), "llvm-windres.exe")
    if not os.path.isfile(windres):
        return []
    ico = os.path.join(build, "rom_icon.ico")
    if not os.path.isfile(ico):
        ico = os.path.join(HERE, "game.ico")
    have_icon = os.path.isfile(ico)
    if have_icon and os.path.abspath(ico) != os.path.abspath(os.path.join(build, "game.ico")):
        shutil.copyfile(ico, os.path.join(build, "game.ico"))
    with open(os.path.join(build, "game.manifest"), "w", encoding="ascii") as f:
        f.write(GAME_MANIFEST)
    v = product.VERSION
    rc = os.path.join(build, "game.rc")
    with open(rc, "w", encoding="ascii") as f:
        f.write(GAME_RC % {
            "icon": '1 ICON "game.ico"' if have_icon else "",
            "n": ",".join((v.split(".") + ["0", "0", "0"])[:4]), "v": v, "publisher": product.PUBLISHER,
            "description": product.DESCRIPTION, "product": product.PRODUCT, "copyright": product.COPYRIGHT,
            "exe": product.EXE})
    obj = os.path.join(build, "game_res.o")
    p = subprocess.run([windres, "--no-preprocess", "--target=pe-x86-64", "game.rc", "-O", "coff", "-o", "game_res.o"],
                       cwd=build, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace",
                       creationflags=NO_WINDOW)
    if p.returncode != 0:
        say("icon and version details skipped: " + p.stdout.strip())
        return []
    return [obj]


def make_rom_icon(build, roms, exe_tmp):
    """The game's icon from the player's own ROMs: the new game runs headless from power on and saves its title
    screen (frame 1800, the SAMURAI SPIRITS logo), and rom_art.py makes the icon from the logo. True if it was
    made. Anything going wrong only means the plain icon, so it never stops the install."""
    import rom_art
    title = os.path.join(build, "frame_%05d.bmp" % rom_art.TITLE_FRAME)
    try:
        p = subprocess.run([exe_tmp, "--headless", "--no-sound", "--bios", "brom1.bin", "--roms", roms,
                            "--frames", str(rom_art.TITLE_FRAME + 2), "--input-script", "1=",
                            "--dump-dir", build, "--dump-frames", str(rom_art.TITLE_FRAME)],
                           cwd=build, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace",
                           creationflags=NO_WINDOW, timeout=600)
        if p.returncode != 0 or not os.path.isfile(title):
            say("icon: no title picture")
            return False
        rom_art.icon_from_title(title, os.path.join(build, "rom_icon.ico"))
        say("icon: made from the title screen")
        return True
    except Exception as e:                    # (an icon is not worth failing the install over)
        say(f"icon: not made ({e})")
        return False


def link(build, clangxx, objs, exe):
    objs = objs + resource_object(build, clangxx)
    rsp = os.path.join(build, "link.rsp")
    with open(rsp, "w") as f:
        for o in objs:
            f.write('"' + o.replace("\\", "/") + '"\n')
    # -static: the C++ runtime goes into the exe (no DLLs to ship); -mwindows: no console window
    # --disable-dynamicbase: the program loads at the same address every run, so save state files made in one
    # run load in the next (runtime/savefile.cpp)
    run([clangxx, "-O2", "-static", "-mwindows", "-Wl,--disable-dynamicbase", "@" + rsp, "-o", exe] + ["-l" + l for l in LIBS], build,
        "Linking the game")


def check_dest(dest):
    """Setup deletes and replaces things inside its install folder (roms/sams64, roms/hng64, _build), so it only
    installs into a folder that is new, empty, already holds this game, or holds only what a stopped install
    left. Anything else (someone's MAME folder, say) is refused."""
    if not os.path.isdir(dest) or os.path.isfile(os.path.join(dest, product.EXE)):
        return
    ours = {"setup.log", "settings.ini", "controls.ini", "nvram.bin", "saves"}   # (what uninstalling keeps)
    if os.path.isfile(os.path.join(dest, SCRATCH, SCRATCH_MARK)):
        ours.add(SCRATCH.lower())
    others = [n for n in os.listdir(dest) if n.lower() not in ours]
    if others:
        say(f"the install folder has other files in it: {others[:8]}")
        fail(f"{dest} already has other files in it. Choose an empty or new folder for the game, for example "
             f"{os.path.join(dest, product.PRODUCT)}")


def install(build, roms, exe_tmp, dest):
    exe = os.path.join(dest, product.EXE)
    if os.path.exists(exe):                       # before touching anything: can the old game be replaced?
        try:
            open(exe, "ab").close()
        except OSError:
            fail(f"{product.PRODUCT} is running. Close the game, then press Try again.")
    for name in [ZIP_LIST] + list(ZIP_COPIES.values()):  # an earlier install's zip copies (made again below)
        try:
            os.remove(os.path.join(dest, "roms", name))
        except FileNotFoundError:
            pass
        except OSError:
            fail(f"Setup couldn't replace {name} in {os.path.join(dest, 'roms')}. Close anything that has that "
                 "folder open, then press Try again.")
    for sub in ("sams64", "hng64"):               # the ROM data: only these two folders are ever replaced
        target = os.path.join(dest, "roms", sub)
        if os.path.isdir(target):
            try:
                shutil.rmtree(target)
            except OSError as e:
                say(f"{target}: {e}")
                fail(f"Setup couldn't replace the old ROM data in {target}. Close anything that has that folder "
                     "open, then press Try again.")
        if os.path.isdir(os.path.join(roms, sub)):
            os.makedirs(os.path.join(dest, "roms"), exist_ok=True)
            shutil.move(os.path.join(roms, sub), target)
    shutil.copyfile(exe_tmp, exe)
    # Controller support (SDL2 and the community list of controllers, tools/install/sdl): next to the game, which
    # loads them at start. Without them it reads Xbox controllers (XInput) and other ones (DirectInput) itself.
    for f in ("SDL2.dll", "gamecontrollerdb.txt"):
        src = os.path.join(HERE, "sdl", f)
        if os.path.isfile(src):
            try:
                shutil.copyfile(src, os.path.join(dest, f))
            except OSError as e:
                say(f"{f}: not installed ({e}); the game reads controllers without SDL")
    return exe


# ------------------------------------------------------------------
def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--rom", required=True, help="the MAME sams64.zip")
    ap.add_argument("--bios", help="the MAME hng64.zip (system ROMs); not needed if --rom holds them too")
    ap.add_argument("--dest", required=True, help="folder to install the game into")
    ap.add_argument("--clang", help="folder with x86_64-w64-mingw32-clang++.exe (default: PATH)")
    ap.add_argument("--n64recomp", help="folder with N64Recomp.exe and its recomp.h "
                                        "(default: third_party/N64Recomp in the source tree)")
    ap.add_argument("--jobs", type=int, default=0, help="parallel compiles (default: by CPU count and memory)")
    ap.add_argument("--keep-work", action="store_true", help="keep the intermediate files in <dest>/_build")
    a = ap.parse_args()

    t0 = time.time()
    rom = os.path.abspath(a.rom)
    bios = os.path.abspath(a.bios) if a.bios else None
    dest = os.path.abspath(a.dest)
    clangxx = find_tool(a.clang, "x86_64-w64-mingw32-clang++.exe", "the compiler")
    if a.n64recomp:
        recomp_exe = find_tool(a.n64recomp, "N64Recomp.exe", "the translator")
        recomp_h = os.path.join(a.n64recomp, "recomp.h")
    else:
        recomp_exe = os.path.join(SRC, "third_party", "N64Recomp", "build", "N64Recomp.exe")
        recomp_h = os.path.join(SRC, "third_party", "N64Recomp", "include", "recomp.h")
    if not clangxx or not recomp_exe or not os.path.isfile(recomp_exe) or not os.path.isfile(recomp_h):
        fail("Setup's files folder is incomplete (the compiler or the translator is missing). "
             "Unzip the whole Setup download again.")
    jobs = a.jobs or max(1, min(os.cpu_count() or 2, int(total_ram_gb() / 1.5)))   # up to ~1 GB per compile
    build = os.path.join(dest, SCRATCH)
    say(f"{product.PRODUCT} {product.VERSION} build: rom={rom} bios={bios} dest={dest} clang={clangxx} "
        f"jobs={jobs} python={sys.executable}")

    progress(1, "Preparing")
    check_dest(dest)
    if os.path.isdir(build):
        shutil.rmtree(build)
    rdir = os.path.join(build, "recomp")
    work = os.path.join(build, "work")
    roms = os.path.join(build, "roms")
    hdr = os.path.join(rdir, "gen_runtime")
    os.makedirs(hdr)
    os.makedirs(work)
    open(os.path.join(build, SCRATCH_MARK), "w").close()
    if not a.keep_work:
        _cleanup.append(build)
    shutil.copyfile(os.path.join(SRC, "recomp", "sams64.toml"), os.path.join(rdir, "sams64.toml"))

    # A zip chosen from inside this install's roms folder is one of the copies Setup replaces: work from a copy of it.
    for which in ("rom", "bios"):
        path = rom if which == "rom" else bios
        if path and os.path.normcase(os.path.dirname(path)) == os.path.normcase(os.path.join(dest, "roms")) and \
                os.path.basename(path).lower() in [n.lower() for n in [ZIP_LIST] + list(ZIP_COPIES.values())]:
            safe = os.path.join(build, "source_" + os.path.basename(path))
            shutil.copyfile(path, safe)
            if which == "rom":
                rom = safe
            else:
                bios = safe

    progress(2, "Checking your ROMs")
    found, zips = open_sets([rom, bios])
    check_sets(found, rom, bios)
    unpack_sets(found, roms)
    plan = zip_plan(found, rom, bios)
    for z in zips:
        z.close()

    progress(19, "Reading the game's code")
    tools = os.path.join(SRC, "tools")
    py = [sys.executable]
    env = dict(os.environ, SAMS64_WORK=work, PYTHONPATH=tools)
    make_images(roms, work, env)
    # the compiler's folder first on PATH: N64Recomp.exe needs its C++ runtime DLLs from there
    env["PATH"] = os.path.dirname(clangxx) + os.pathsep + os.path.dirname(recomp_exe) + os.pathsep + env.get("PATH", "")
    run(py + [os.path.join(tools, "make_symbols.py"), "sams64.syms.toml"], rdir, "Listing the game's functions", env)
    run(py + [os.path.join(tools, "find_kernel_funcs.py"), "sams64.syms.toml", "kernel_funcs.txt"], rdir,
        "Checking the game's low-level functions", env)
    run(py + [os.path.join(tools, "make_func_table.py"), "sams64.syms.toml", os.path.join(hdr, "func_table.cpp")],
        rdir, "Listing the game's functions", env)
    run(py + [os.path.join(tools, "make_recomp_header.py"), recomp_h,
              os.path.join(SRC, "recomp", "runtime", "recomp_mem_section.txt"), os.path.join(hdr, "recomp.h")],
        rdir, "Preparing the translator", env)

    progress(22, "Translating the game's code to C")
    out = run([recomp_exe, "sams64.toml"], rdir, "Translating the game", env, hint=plain_path_hint(dest))
    if "Error" in out:
        fail("Translating the game failed (see setup.log)." + plain_path_hint(dest))
    run(py + [os.path.join(tools, "fix_generated.py"), "generated"], rdir, "Tidying the translated code", env)

    progress(34, "Compiling the game")
    objs = compile_all(build, clangxx, jobs)

    progress(91, "Linking")
    exe_tmp = os.path.join(build, product.EXE)
    link(build, clangxx, objs, exe_tmp)

    progress(94, "Testing the new game")
    p = subprocess.run([exe_tmp, "--headless", "--no-sound", "--frames", "300", "--roms", roms], cwd=build,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace",
                       creationflags=NO_WINDOW, timeout=300)
    say("\n".join((p.stdout or "").splitlines()[-12:]))
    if p.returncode != 0:
        fail("The game was built but did not start correctly (see setup.log)." + plain_path_hint(dest))

    progress(95, "Making the game's icon from your ROMs")
    if make_rom_icon(build, roms, exe_tmp):
        link(build, clangxx, objs, exe_tmp)          # again, with the icon

    progress(96, "Installing")
    exe = install(build, roms, exe_tmp, dest)

    progress(97, "Making the widescreen preview pictures")
    try:                                    # (never fatal: the game works without them)
        import make_previews
        shutil.rmtree(os.path.join(dest, "previews"), ignore_errors=True)
        make_previews.make(exe, os.path.join(dest, "roms"), os.path.join(dest, "previews"), log=say)
    except Exception:
        say(traceback.format_exc())
    if plan:
        progress(99, "Keeping your ROMs zipped")
        use_zips(plan, dest, exe)
    if not a.keep_work:
        shutil.rmtree(build, ignore_errors=True)
    say(f"built in {time.time() - t0:.0f} s")
    progress(100, "Done")
    say(f"@@done {exe}")


if __name__ == "__main__":
    try:
        main()
    except subprocess.TimeoutExpired:
        fail("A step took far too long and was stopped (see setup.log).")
    except OSError as e:                         # anything not handled where it happened
        say(traceback.format_exc())
        if e.errno == 28 or getattr(e, "winerror", 0) in (39, 112):
            fail("The disk is full. Setup needs about 500 MB free in the install folder.")
        if isinstance(e, PermissionError):
            fail("Setup isn't allowed to write to the install folder. Choose a folder of your own, such as one "
                 "in Documents or on another drive.")
        fail(f"Setup couldn't write its files: {e.strerror or e} (see setup.log).")
    except Exception:
        say(traceback.format_exc())
        fail("Setup ran into a problem it didn't expect (see setup.log).")
