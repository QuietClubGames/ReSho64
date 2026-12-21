# Samurai Shodown 64 recomp: working notes

A static recompilation of Samurai Shodown 64 (SNK, 1997, Hyper Neo Geo 64; MAME set `sams64`),
built on the ReBuriki project (`D:\Buriki`, Buriki One on the same board). ReBuriki's `NOTES.md`
is the reference for everything about the board and the runtime that is not repeated here.

## Where things stand (2026-11-12, end of the third pass)

- The game's code is translated (2,230 functions, no translator errors), compiles and links:
  `recomp\sams64.exe` (developer build) and, through the installer's build, `ReSho64.exe`.
- Plays from power on through fights in automated tests, headless and in a window with the enhanced
  (Direct3D 11, high-resolution) renderer, in 4:3 and widescreen. All four regions' BIOS boot.
- Controls, the pause menu, arcade settings, widescreen, save states, online play (rollback) and the
  installer are all adapted to this game and pass their automated tests (see "Tests run").
- **Not done by a person yet:** nobody has played it by hand, with a keyboard or a controller, or
  listened to it. Online play has not been tried between two real PCs.
- **Not checked against a reference:** no frame has been compared with the arcade board or MAME. The
  how-to-play demo's stage and fighters are grey while Kuroko's flags and hands are coloured; taken to
  be the game's own look, not verified. The Hyper Neo Geo 64 logo's letters fly in as grey shapes on
  white before the coloured logo; also unverified.
- The PC version is named **ReSho 64** (the user's choice, 2026-11-12; file names use `ReSho64`):
  `recomp/runtime/product.h`, `tools/install/product.py`. The pause menu shows the fighters' select-screen illustrations in an ink-style tone, built from the ROMs. No Setup picture or icon art yet
  (those can only come from a picture the user supplies).
- The folder is a git repository with nothing committed. Nothing is on GitHub. Test runs leave
  `settings.ini`, `controls.ini`, logs and pictures in `recomp\` (all ignored by git).

## Folder layout

- `sams64.zip`, `hng64.zip`: the original dumps (untouched). `hng64.zip` is byte-for-byte the
  one ReBuriki uses.
- `roms/sams64`, `roms/hng64`: extracted copies.
- `work/`: `sams64_program_be.bin` (the 16 MB cart program, big-endian),
  `sams64_ram_80000000.bin` (the RAM image that gets recompiled), `bios_9fc00000.bin`,
  `recomp_rom.bin`, the Ghidra project.
- `third_party/`: a folder link (junction) to `D:\Buriki\third_party` (N64Recomp, Ghidra, JDK,
  the MAME source). Nothing was downloaded for this project.
- `recomp/`: `sams64.toml`, generated C (`generated/`), the runtime (`runtime/`), the exe.
- `dist/`: the Setup package (`ReSho64-Setup/`, `ReSho64-Setup.zip`) and a test install made by it (`ReSho 64/`).
- `tools/`: build steps. New or changed for this game: `build_image.py`, `sections.py`,
  `make_symbols.py`, `fix_generated.py`, `manual_jump_tables.txt`, `find_pointer_targets.py`,
  `extra_functions.txt`, `ghidra_scripts/SeedAndExport.java`, `build_recomp.ps1`.

Build: `powershell -ExecutionPolicy Bypass -File tools\build_recomp.ps1` (add `-Ghidra` to
redo function discovery). Run headless: `tools\run_recomp.ps1 -Frames N -Log run.log
-Extra "--no-sound --dump-dir frames --dump-every 250"`, then
`python -I tools\contact_sheet.py recomp\frames recomp\sheet.png`.

## How this game differs from Buriki One

### Loading
- Program ROMs: two pairs (`002-pro1a.81`/`pro2a.82`, `pro3a.83`/`pro4a.84`), 16 MB,
  interleaved as in Buriki. Header: "SAMURAI SPIRITS 64" at 0, "HYPER NEOGEO64" at 0x60.
- Header +0x50: source 0x04000200, destination 0x1000, 0x400 words, entry **0x80001000**.
  So the BIOS copies only a 4 KB loader. The loader (0x80001000) tests RAM, then copies:

  | cart | RAM | bytes | what |
  |---|---|---|---|
  | 0x000500 | 0x80000800 | 0x500 | exception handler and register save/restore helpers |
  | 0x000A00 | 0x8006AA00 | 0x4960 | small data (gp = 0x8006CA90) |
  | 0x005360 | 0x800C0000 | 0x9EB00 | the game's code, all of it code to the last word |
  | 0x0A3E60 | 0x80180000 | 0x148700 | data, including the jump tables |

  It copies a 5-word stub (`jr 0x80000800`) to the vectors 0x80000000/80/180, clears
  0x80004000 + 0x669F4 (which wipes the BIOS services the BIOS put at 0x80004000), and calls
  main at **0x800CEF50**.
- `tools/build_image.py` rebuilds that RAM layout as one 3 MB image at 0x80000000 for the
  recompiler, and checks the loader's copy list so another revision fails loudly.
  At run time the recompiled loader does the copies itself, as on the board.
- Code ranges recompiled (`GAME_RANGES` in `tools/sections.py`): 0x80000A98-0x80000D00,
  0x80001000-0x800012E0, 0x800C0000-0x8015EB00.

### Interrupts
- The handler at 0x80000800 can't be recompiled (Cause, EPC, eret). `hw_events` in `hw.cpp`
  does what it does: level from 0xBF701104 (kept at 0x80000478), nesting byte at
  0x80000460 + level, two acknowledge writes to 0xBF70111C, Status = (Status & ~0x1F) | 1,
  then the handler at [0x80000400 + level * 4]. Those handlers (0x800C03E0 on) call through
  a second table at 0x80005DD0; unused levels point at 0x800C0000, an empty routine.
- The original runs handlers with interrupts open (nesting). The runtime doesn't nest. No
  problem seen so far.
- The game writes Status 0x30010401 / 0x30010400 (helpers at 0x80000CA8 / 0x80000CC8): that
  clears FR, where Buriki keeps FR = 1. `cop0_status_write` switches the float register mode
  when Status changes, so this is followed, but nobody has checked the float results yet.
  **Suspect this first if 3D positions or lighting look wrong.**

### TLB
- The game maps its own: 0xC0000000 -> 0x20000000 (video), 0xC2000000 -> 0x30000000
  (framebuffer), 0xC4000000 -> 0x60000000 (sound RAM), 0xC6000000 -> 0x6E000000,
  0xC8000000 -> 0x68000000 (sound comms). Buriki uses 0xD0000000 / 0xE0000000 for the last ones.

### Kernel functions (`runtime/kernel.cpp`, `ignored` in `sams64.toml`)
- `func_800C9F90`: write a TLB entry from a table row. `func_800CA018`, `func_800CA03C`,
  `func_800CA09C`, `func_800CA0E0`, `func_800CA124`: cache control, nothing to do.
- BIOS: the same four as ReBuriki. Whether this game calls any BIOS service at all is not
  known; none was reported in 3,000 frames.

### Translator and build fixes this game needed
- 64-bit multiply: `DMULT`/`DDIV` take `int64_t*` but the generated code passes `uint64_t*`,
  which C++ rejects. `tools/make_recomp_header.py` changes the helpers' signatures.
- A jump table N64Recomp doesn't recognise (in `func_801129F4`, the jr at 0x80112A78: the
  compiler walks the table with a pointer). Listed in `tools/manual_jump_tables.txt`;
  `tools/fix_generated.py` turns it into a switch. N64Recomp's log line for this kind of thing
  is "Indirect tail call in func_...".
- Function list: 0x80142014 is not a function (removed with a `-` line in
  `tools/extra_functions.txt`); 0x80001000, 0x800CEF50, 0x80000A98, 0x800C0000 and 0x800C8010
  are added there. `tools/find_pointer_targets.py` looks for more pointer-only functions and
  now finds none.
- Ghidra seeding is limited to the code ranges, so data that looks like a call is ignored.

### ROM layout (from MAME `ROM_START( sams64 )`)
- Tiles: 0x2000000 (`sc01/02` at 0, `sc05/06` at 0x800000, `sc03/04` at 0x1000000,
  `sc07/08` at 0x1800000). Sprites: 0x2000000 (`sp01-04` at 0, `sp05-08` at 0x1000000).
  Textures: `tx01a.1`-`tx04a.4` (the other twelve are copies). Vertices: six chips in two
  banks of three. Sound: three chips.

## Removed or replaced from ReBuriki
- "Unlock Silber", the fight-state query and the fight / other-screens control split: removed (Buriki
  One only).
- `menu_art.cpp` no longer holds Buriki's portrait recipes: see "Menu art".
- The `BURIKI_*` environment variables are `SAMS64_*`; the log is `sams64.log`.

## Graphics: the two fixes (2026-11-12)

### No colours and no backgrounds: the vblank status register
- Symptom: fighters dark grey, no backgrounds, only white text. Not a drawing fault: palette
  RAM held nothing but entry 1 (white). The grey was the 3D light level added to black.
- Cause: tcram 0x48 (0x20208048), the vblank status. ReBuriki returned 1 during vblank, which
  is all Buriki One tests. This game's palette upload (`func_800C52C4`, called from its vblank
  handler `func_800CFCC8`) copies its shadow palette (0x80018DB8, 16 banks, dirty flags at
  0x80013130) only while the low half (0x4A) reads 0xFFFF, so it never copied anything.
  MAME returns 0xFFFFFFFF for the whole word in vblank; `hw.cpp` now does too.
- The same fix brought the tilemaps and sprites: everything this game loads into video memory
  waits on that test.

### Black band under 3D scenes: the projection window
- This game's projection packets give a window of right 256, left -256, top 256, bottom -192:
  screen-sized (512 x 448) but 32 lines off centre. ReBuriki's viewport reading (made for
  Buriki's small "how to play" window) clipped the bottom 32 lines.
- `setCameraProjectionMatrix` now treats a screen-sized window as the whole screen with an
  off-centre eye point (MAME's frustum); smaller windows keep ReBuriki's viewport reading.
  The framebuffer position register (0x30000008 = 0xE0002000 here) fits that: its low half
  is 256 where the centred case would be 224. Buriki's value was not looked up.

### What turned out not to be a problem
- The fighters are textured polygons (header word 1 = 0x8000), palette 0, lit; MAME's note that
  only backgrounds are textured in this game does not match what the game sends in the demo
  and fights. No change to the 3D polygon code was needed.
- FR = 0 float mode: no sign of trouble; positions and lighting look right.

### Diagnostics added
- `HNG_3DDUMP=<frame>`: prints that frame's (and the next one's) 3D display-list packets, one
  line per distinct polygon header in each block, the palette's use per 128 entries, and the
  fade, palette-bank and framebuffer registers.
- `tools/xref.py`: disassemble a range or a function, find callers, constants and pointers in
  the RAM image (needs the `capstone` Python package; a developer tool only).
- `tools\build_recomp.ps1 -Fast`: recompile only the runtime and relink (about 20 s).

## Controls (2026-11-12)
- The cabinet: a stick and four buttons (MAME's `hng64_fight` ports, the same wiring as Buriki).
  A weak slash, B strong slash, C kick, D moves around the arena with the stick (the how-to-play
  demo says so).
- `frontend/fe_input.cpp`: ten controls a player (up down left right, a b c d, start, coin), one key
  and up to three controller buttons each. Controller schemes: Standard (X Y A B = A B C D, RB also
  D), Neo Geo pad (A B X Y = A B C D), Custom. Each stick is the arcade stick or off (default: left
  on, right off). `controls.ini` names: `p1_a_key`, `p1_a_pad`, `p1_scheme`, `p1_left_stick`.
- Test: `SAMS64_TEST_HOLD` (goes through the bindings) and an `--input-script` with the same presses
  end with the same RAM fingerprint.

## Almost any controller: SDL2, with DirectInput as the fallback (2026-12-01, 0.1.1)
- A player reported a Mayflash adapter with a Saturn pad and a Retro-Bit Genesis USB pad weren't seen
  (only XInput was read). The user chose SDL2 + SDL_GameControllerDB, as ReFury 0.1.4 does, so the four
  recomps (ReFury, ReSho 64, ReLayer, ReBuriki) work the same way. Recipe: `D:\Buriki\work\pads\SDL-APPROACH.md`.
- Files: `tools/install/sdl/` (SDL2.dll 2.30.10 64-bit, sha256 f1a82c29...6ec72, official release zip;
  gamecontrollerdb.txt at SDL_GameControllerDB commit 9d63598d, sha256 e0e58f7d...4854b; README-SDL.txt),
  `licenses/LICENSE-SDL2.txt` and `LICENSE-SDL_GameControllerDB.txt` (zlib), all copied from ReFury.
  `make_package.py` packs `tools/install/sdl/`; `build_from_rom.py install()` copies the dll and the list
  next to the game; the uninstaller (`setup_win32.c`) deletes them. For dev runs copy both next to
  `recomp\sams64.exe` (ignored by git).
- `fe_input.cpp`: SDL2.dll loaded at run time from the exe's folder (~30 functions by GetProcAddress,
  SDL2's stable C ABI, as ReFury). Hint `SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS`, events off, state read each
  frame (`SDL_GameControllerUpdate`). Controllers SDL knows go into `g_slot` in the Xbox layout, so the
  schemes apply. `SAMS64_NO_SDL=1` skips SDL.
- Unlike ReFury, a device SDL doesn't know isn't given a 10-button Xbox-style mapping: it is read as a plain
  joystick (buttons 1-32 -> `SRC_J1`.., `btn1`.. in `controls.ini`, "BTN n" in the menu; hat 0 -> D-pad; axes
  0/1 -> left stick). Masks are `uint64_t` (`SRC_BIT`, `SRC_J`). Defaults for those in every scheme
  (MAME-like): buttons 1 2 3 4 = A B C D, 10 Start, 9 coin. Such a device takes part only from its first
  button / hat press: this PC's Keychron K10 HE keyboard and Keychron Link receiver each show up as a
  16-button, 6-axis joystick (ReFury and ReBuriki saw the same).
- Without SDL2.dll: XInput plus DirectInput read directly (Windows' `dinput8.dll` loaded at run time,
  `<initguid.h>` GUIDs, our own DIJOYSTATE-like format, axes -32767..32767, no SetCooperativeLevel).
  XInput pads are skipped in DirectInput when `DIPROP_GUIDANDPATH` has `IG_`. `EnumDevices` runs on a
  thread (start, `WM_DEVICECHANGE`, a pad that stops answering) and hands devices over under an SRW lock.
  `SAMS64_NO_DINPUT=1` skips it. Same first-press rule and BTN n bindings.
- Schemes: Standard, Neo Geo pad, and new **Saturn / Mega Drive** (`sega` in controls.ini): SDL's list maps
  those pads' A B C to A, B, RT; X Y to X, Y; Z to a shoulder; Saturn L / Mega Drive Mode to LT (Mayflash
  Saturn Adapter, Retro Bit Sega Genesis Adapter lines checked). So A B C = A B RT, D = X LB RB, coin = LT
  or Back. The menu opens with any button on coin + any on Start (Back + Start in Standard, L + Start
  there). On unlisted pads button 1 OK, 2 back, 5 / 6 tabs. The menu's control rows show the buttons of
  the kind of pad the player has (Xbox layout or numbered); three per control per kind.
- Player order: the Xbox-layout slots first, then unlisted pads in the order of their first press.
  `swap_controllers = 1` (Controls > Swap controllers) turns P1 / P2 round. The connect message names the pad.
- Tests: clean boot still `9AEE0418C438E8BB` with SDL loaded (it found this PC's Xbox Series X controller and
  held back the two Keychrons) and with `SAMS64_NO_SDL`. `SAMS64_TEST_HOLD` names `j1`..`j32`, `jup`
  `jdown` `jleft` `jright` press an unlisted pad's buttons as player 1's: j9 j10 j1-j4 jup jleft give the
  same fingerprint (5E04B6869D7DCF41 at 2400 frames) as coin start a-d up left, also with `p1_scheme = sega`
  and with hand-written `btn11` / `BTN12` lines.
- `tools/netplay_test.py --frames 3000 --fast` failed about one run in two, with or without the new
  controller code: whichever copy stops first drops the link, and the other, still on its last frame,
  reports "The other player left the game. (frame 2999)". The test excused that only as "lost" at frame
  3000. Fixed in the test (both wordings, frame N-1 or N). Since: 8 runs PASS (2 with the excused ending),
  and `--frames 6000 --sim "60,20,3"` PASS with 89 of 89 memory checks the same.
- Not tested: a real Saturn / Genesis / PlayStation pad (none here), hot-plugging, the Controls page by eye.

## Arcade options (2026-11-12)
- Found with `tools/testmenu.py`, which presses Test, walks the operator menu and prints the nvram
  bytes that changed. The settings block starts at nvram 0x2000 with the text "BACKUP M 000"; each
  setting is a 32-bit word (the value in its last byte). No checksum.

  | nvram | Test menu | values |
  |---|---|---|
  | 0x2047 | COIN/CREDIT SETTING > FREEPLAY | 0 off, 1 on |
  | 0x2053 | DIFFICULTY | 0 easy, 1 normal, 2 hard, 3 hardest |
  | 0x205B | CONTINUE | 0 off, 1 on |
  | 0x204B / 0x204F | MATCH COUNT (CPU) / (VS) | 0 = 1 match ... 4 = 5 matches |
  | 0x2057 | VIOLENCE | 0 = level 1 ... 2 = level 3 |
  | 0x206B | DEMO SOUND | 0 off, 1 on |
  | 0x205F | CREDIT | 0 off, 1 on: only whether the credit count is shown (not free play) |
  | 0x203F | 1 COIN VS | 0 off, 1 on |
  | 0x203B | COIN/CREDIT SETTING > VS MODE | 0 off, 1 on (not in the menu; meaning not looked into) |
  | 0x2063 and 0x2067 | LANGUAGE | 0 Japanese, 1 English (left to the Test menu) |

- Defaults depend on the BIOS region (Japan: violence level 3; USA: level 1).
- The game keeps no RAM copies: booting with one option changed leaves RAM identical at frame 1400
  (`tools/optram.py`), apart from options that change what the demo does. So `hw_game_option_set`
  writes the nvram only. Free play was confirmed by a run: Start alone reaches character select.
- Menu: Game page (Free play, region) and Rules page (the rest). Region now includes Korea.

## Widescreen (2026-11-12)
- This game's arenas are all 3D, so ReBuriki's test for an arena (a floor tilemap) never fires.
  The 3D camera's window tells instead: flat screens use top 224 / bottom -224; fights and the demo
  use a window 22 to 32 lines lower that moves with the camera and shakes on hits
  (`video3d_arena()`, with 4 frames of grace). `video.cpp` ORs that into `g_arena`.
- Forced wide (`SAMS64_WIDE_ALWAYS=1`) showed the stage simply continues at the sides; no objects
  were seen popping in at the edges in the frames looked at. Character select and versus stay 4:3.
- HUD at the screen edges (`hud_shift_for`): top band down to line 130 (health bars, names, POW
  marks, round boxes; the clock zone x 224-288 stays), bottom band from line 360 (rage gauges).
  CREDIT and the clock text are not sprites and stay put.

## Save states and online play (2026-11-12)
- Where a frame ends: in fights every other vblank arrives in `func_800C1044` and the rest in
  `func_800C3594` / `func_800C3604`, all at stack 0x80003F18 (the game runs its logic at 30 frames a
  second and waits two vblanks). `SAMS64_LOGVBL` shows 1 to 3 frames in 600 ending anywhere else.
- `SAMS64_SAVETEST=3000,8,200,loop` through a fight: 200 of 200 save / replay cycles identical;
  state 23.8 MB.
- Netplay's one game-specific constant, `WAIT_SP`, is 0x80003F18 here.

## Installer (2026-11-12)
- `tools/install/build_from_rom.py`: this game's 33 files by size and CRC (of the 16 texture ROMs only
  the first four), the Korea BIOS as optional, the RAM image through `tools/build_image.py`.
- `tools/install/make_package.py` needs a git repository (it lists files with `git ls-files`): the
  folder was `git init`ed for that, nothing committed. New package README.
- `Setup.exe` strings and the uninstaller's folder names follow `product.py`.

## Menu art (2026-11-12)
- The user asked for the art to come from the ROMs, first Shiki alone, then every fighter, and found
  the full-colour version too colourful and the menu hard to read over it.
- The character select screen's big illustrations are sprites: chained blocks of sequential 16x16
  tiles, 256 colours (`SAMS64_SPRITES=2200`: Haohmaru 16 x 19 tiles from 0x180E8, palette bank 0x0B).
- Their table is in the program ROM at 0x3C47E8: 22 entries of 8 bytes, `02 05 cols-1 rows-1` then the
  tile number. Two per fighter (Shura, Rasetsu) in the select screen's order: Haohmaru 0-1, Nakoruru
  2-3, Rimururu 4-5, Galford 6-7, Hanzo 8-9, Ukyo 10-11, Genjuro 12-13, Kazuki 14-15, Sogetsu 16-17,
  Shiki 18-19, Hanma 20-21. (Names from the game's own list; matched to the pictures by eye.)
- A sprite block is at most 16 x 16 tiles, so a picture is a run of blocks: 16 rows at a time, and
  within those rows 16 columns at a time. Hanma's pictures are 17 tiles wide and need that; the
  other order (columns first) scrambles them.
- Colours: 256 per fighter at program ROM 0xF84C00 + fighter * 0x400 (found by looking the select
  screen's shadow palette up in the ROM); both versions of a fighter use the same set.
- `menu_art.cpp` reads the table and palettes from the player's ROM at start-up, checks each entry's
  shape, and builds all 22; the menu shows a different one each time it opens. `SAMS64_DUMP_ART=dir`
  saves them in full colour as .bmp. A `menu_art.png` next to the exe still replaces them.
- Look (`tone_for_menu`): 22% of the colour kept, 70% brightness, like an ink drawing, under the
  menu's dark gradient. The menu no longer turns black pixels see-through (these pictures have
  their own transparency).

## Hidden fighters (2026-11-12): investigated; not meant to be playable in this release
The user's rule: no unlock option unless they have everything a proper character has.

- **What the data holds.** The game's model list (program ROM 0x101100, stored last to first) is:
  0 Haohmaru, 1 Nakoruru, 2 Genjuro, 3 Ukyo, 4 Galford, 5 Hanzo, 6 Kazuki, 7 Sogetsu, 8 Hanma, 9 Shiki,
  10 Rimururu, 11 Yuga, 12 Gandara, 13 Papy (Galford's dog), 14 Shikuruu (the wolf), 15 Mamahaha (the
  hawk), 16 Kuroko, 17 Deku M, 18 Deku W. The sound test's list (0x1DDC90) has the fighters only.
  (An earlier note here called 13 and 14 Kuroko and Deku: wrong, they are the animals.)
- **Player 1's chosen fighter** is the word at 0x8006A860 (gp - 0x2230); found with `tools/ramdiff.py`.
  The select screen (`func_80122D10`, 0x80122FF8) replaces any ID of 11 or more with the random pick, so
  the release never lets a player choose one. Forcing the ID through the confirmation
  (`tools/pokeshot.py`, `SAMS64_POKE=2030-2110:8006A863=0B`) and mashing buttons for 6,000 frames:

  | ID | forced as player 1 |
  |---|---|
  | 11 Yuga | Loads, attacks, wins rounds and goes on to a second match. Coloured normally. |
  | 12 Gandara | Loads and fights, coloured normally (the all-white frame seen earlier was a flash, not missing colours). Lost, then the continue screen came up as usual. |
  | 13, 14 | The dog and the wolf, as "fighters". Curiosities. |
  | 16 Kuroko, 17 and 18 Deku | The game reads from an invalid pointer (0x0000AAAA) while loading the fight and stops, around frame 2470. No player-side data. |

- **Further checks on Yuga (11) and Gandara (12), 2026-11-12** (`tools/mashscript.py` writes the
  input scripts; each run is 6,000 frames of random presses, none of them stopped with an error):

  | check | Yuga | Gandara |
  |---|---|---|
  | Shura version, player 1 | Fights; won matches and went on to a third opponent. | Fights; lost each time it was tried. |
  | Rasetsu version, player 1 | The same Yuga: no second version. | **Kuroko**, the black-clad referee, as a fighter (so slot 12's second version is Kuroko). |
  | Player-2 side (versus) | Yuga, in Yuga's stage. | A small dark-blue figure, not Gandara, in Gandara's stage. |
  | Mirror match | Two identical Yugas (no second colour). | Gandara against that dark-blue figure. |
  | Select and pre-fight art | None: the pre-fight screen shows Rimururu's picture under Yuga's name, or scrambled art. | None. |
  | After winning | The match-end scene and the next opponent come up. | Not seen (never won). |
  | After losing | Continue as usual; re-selecting gives a regular fighter. | The same. |
  | Ending | Not checked. The debug ENDING switch does not jump to an ending (the game goes to the next opponent), and nobody has played through the ladder. | Not checked. |

- **What this adds up to:** Yuga and Gandara fight because they are the bosses and the boss data
  serves either side, but nothing was finished for a player choosing them: no art, no second
  version (Gandara's is a different character), no mirror colours, an inconsistent player-2 side.
  Kuroko exists as a fighter only as slot 12's second version, the leftover of the developers'
  GANDARA and KUROKO switches. Kuroko as ID 16 and Deku (17, 18) have no player-side data at all.
- **Decision (user, 2026-11-12): leave them out.** The game stays at the arcade's eleven fighters and no
  unlock option is to be built. Nothing found says the release was meant to unlock them. Left undone
  on purpose: a hunt for a button code on the select screen, a search of the nvram for an unlock
  flag, and their endings.

## Debug dips (2026-11-12): the developers' switches, still in the save memory
- The ROM holds a developer menu of eight pages, "DEBUG DIP 1" to "DEBUG DIP 8" (tables at
  0x80291208 on: page = { title, count, items }, item = { bit mask, label, count, values }). How the
  menu is opened was not looked into. Its switches are eight bytes in the nvram settings block,
  0x2010-0x2017 (`[gp + 0x1290]` = 0xBF802000, bytes +0x10 to +0x17), and the released code still
  reads some of them. The game clears them at power on, so they have to be set while it runs
  (`SAMS64_POKE=1700-9000:1F802012=08`); a prepared nvram file does not work (`tools/debugdip.py`
  makes one, kept for the record).
- Switches the released code still tests (found by scanning for `lw x, 0x1290(gp)` then `lbu` and
  `andi`; other access patterns could be missed):
  DIP 1 (0x2010): 01 MAIN SHADOW, 02 GP SHADOW, 04 CLOCK, 20 3D MAP off, 40 PLAYER SELECT old, 80 2D
  PALETTE stop. DIP 3 (0x2012): 18 COM CHARA (08 Gandara, 10 Yuga, 18 Deku), 60 CAMERA (1P eye, 1P
  back, top view). DIP 4 (0x2013): 02 BACK SPR, 04 FACE SER. DIP 6 (0x2015): 01 NAKO SEL, 02 BOSS,
  04 ENDING, 08 PRACTICE, 10 EXTRA, 40 PRACTICE1.
- Switches in the menu that no code tests any more: DIP 3 80 **GANDARA on/off** and DIP 4 40
  **KUROKO on/off** (and DIP 2's LIFE, WALK and others not listed above were not all checked). So
  the developers once had switches for Gandara and Kuroko, and what they did was taken out of the
  release.
- COM CHARA works: with it set, the first opponent is Gandara, Yuga or Deku in his own stage, fully
  coloured. That is the quick way to see a boss (`tools/pokeshot.py com08 "1700-9000:1F802012=08" ...`).
  Deku there is a dark copy of a fighter. PLAYER SELECT old, EXTRA, BOSS and NAKO SEL showed no
  change on the select screen in a quick look.

## Regions, violence and movement (2026-11-12)
- **Violence is the blood setting.** Same fight, same frame, Japan BIOS: level 3 gives red blood and a red
  stain on clothing; levels 2 and 1 give a white splash and no stain (2 and 1 looked the same in the
  frame compared and ended with the same RAM fingerprint). The fight itself is the same either way.
- **Defaults by region** (nvram after a fresh boot): Japan violence level 3, Japanese; USA, export and
  Korea level 1, English. Difficulty, continue, credit display and demo sound are the same in all four.
  With the USA BIOS and violence forced to level 3 the blood is red: the region only sets the default.
  The USA BIOS also shows a "parental advisory" warning in place of Japan's "for use in Japan only".
  Not compared between regions: finishing moves, win quotes, anything deeper than the above.
- ReSho 64 boots the USA BIOS by default, which would give a new install white blood. The user chose
  red blood as the default (2026-11-12): when there is no save memory file yet, `fe_nvram.cpp` waits
  until the game has written its own defaults and then sets violence to level 3, once. After that the
  setting is the player's (menu: Rules > Violence). Tested in a window: a new file ends at level 3;
  a file where level 1 had been chosen stays at level 1. Headless runs and the arcade's own
  "backup memory clear" still give the region's arcade default.
- **Movement.** The game's own how-to-play (English text with the USA BIOS): "To run, push button D and
  move the joystick where you want to go." Checked in a fight: D with the stick up moves the fighter
  into the screen, D with the stick down moves it towards the camera. Also from the demo: A and B
  attack, C throws (the word is hard to read at this size), C + D for combo attacks when the yellow
  gauge shows, and moving the stick with the right timing deflects.
- The how-to-play demo is grey while Kuroko explains and in full colour while the move is shown, so
  the grey there is the game's own doing.

## Graphics: things seen that may be wrong (2026-11-12, none checked against a reference)
- A solid disc at the point of a hit or a guard: white in some frames, dark teal with a rim in others,
  in both the original and the enhanced picture. Could be an effect that should be see-through.
- The whole screen going white for a frame on a heavy hit (the fight display stays), and a fighter
  turning all white when struck. Probably the game's own flashes.
- A grey-and-red checkerboard over a rage gauge in some frames (the sprite "checkerboard" flag, a
  stipple on the arcade monitor); coarse-looking when the picture is enlarged.
- The Hyper Neo Geo 64 logo's letters fly in grey on white before the coloured logo.
- MAME's notes for this game list blending it gets wrong (additive blends, sprites that should be
  hidden for a frame after "Fair and Square"); the code here is a port of MAME's, so the same
  mistakes are likely present. None has been looked for specifically.

## Tests run (2026-11-12, all on the final build unless noted)
- Scripted play, headless, 6,000 frames: coin, select, two rounds. No errors.
- Attract mode soak, headless, 45,000 frames (12.5 minutes of game time): no errors.
- `tools\netplay_test.py --frames 12000 --sim "60,20,3" --fast`: PASS. Solo, host and joiner end with
  the same fingerprint; 1,199 rollbacks; memory compared 189 times, all the same. (Also 6,000 frames
  at "40,10,2".) The solo run is 12,000 frames of random two-player input, so it doubles as a play soak.
- Window, enhanced graphics: 3,700 frames at 60 fps; widescreen with the HUD at the arcade position
  and at the edges; menu pages photographed (Controls, Game, Rules).
- BIOS: Japan, USA, export, Korea each boot to the title and demo.
- Installer: `build_from_rom.py` on its own, and the packaged `Setup.exe` silently to
  `dist\ReSho 64` with PATH cut to Windows' folders: both build and boot the game. Setup's window
  photographed with `/shot=` (`dist\setup_shot.png`).
- Not tested: a real controller (other pads: see above), the keyboard by hand, two real PCs online, exclusive full screen,
  the uninstaller, a full play-through to the ending.

## Next
1. The user plays an installed copy and reports what looks, sounds or feels wrong.
2. Art for Setup and the icon (a picture from the user).
3. Compare frames and sound with a reference (footage or MAME screenshots from the user).
4. Frame timing (`--ticks-per-frame`, inherited guess of 50,000) against the real board's speed.
5. Git: first commit, then GitHub and a release, when the user asks.

## Graphics pass after the user's report (2026-11-12): two fixes, review unfinished
- **Dark lines round 3D shapes in the enhanced renderer** (the "box outline" on the Hyper Neo Geo 64
  logo's white screen): the 3D target held straight alpha, so anti-aliased edge pixels were multiplied
  by their coverage twice. `hd3d.cpp` now writes premultiplied colour and composites with
  `3D + below * (1 - alpha)`. Checked on the logo: the lines and the letter outlines are gone.
- **Tutorial control panel pulled apart in widescreen with "HUD at the screen edges"**: the edge rules
  now apply only while the fight display is on screen (`hud_on_screen`: a health bar on each side), and
  were redone from the real sprite positions (name plates and round markers move with the bars).
  Checked: the demo's panel stays whole; Japan and USA fight displays move out together.
- Tried and undone: drawing stippled sprites as 50% blends in the enhanced renderer (the white flash
  over a rage gauge then covered the gauge completely). The stipple is left as the arcade draws it; it
  looks coarse at non-whole-number scales.
- **Sweep finished** (title, select, versus, round start, fight, finishing blow, win pose, second round,
  in enhanced widescreen with the HUD at the edges): one more fault found and fixed. With the Japanese
  BIOS the round markers sit under the upright name plates at about line 200, below the side rule's
  old limit, so they stayed behind when the bars moved out; the side rule now reaches line 260.
- Seen in the sweep and left alone, not known to be wrong: the whole screen turning red with the
  fighters as black silhouettes on the finishing blow; a stippled shadow under the select panel and
  under the win pose's name (coarse at non-whole-number scales, like the gauge flash).
- **The white disc and ring on hits and guards** are 3D polygons, not sprites (no sprite is there in
  the sprite list at that frame). None of that frame's polygon headers has MAME's blend bit (word 1,
  0x4000), so both renderers draw them solid. The effect objects do share an unexplained bit, word 2
  0x4000, with the stage's far objects (MAME: "unknown, sometimes used on objects further away").
  Whether the board draws them see-through is not known; a picture of the real game at a hit would
  settle it.
- The logo's letters are still white on white during the fly-in in both renderers (not known to be
  wrong).
- The Setup package was rebuilt with all of this and installed silently into `dist/verify` and
  `dist\ReSho 64`; the installed copy boots and builds its menu art.

## Widescreen: stage pieces vanishing at the sides (2026-11-12): fixed
- The user's report: in widescreen, bits of the stage disappear and come back as the camera turns.
- `SAMS64_LOGMODELS=1` logs every 3D object as it starts or stops being drawn, with where its origin
  was on screen. Stage pieces (models 0x1208A4 to 0x120D66 on the first stage) came and went with their
  origins about 290 to 390 pixels from the middle: just past the arcade screen's edge (256), well inside a
  16:9 picture (341). `SAMS64_LOGMODELS=<model>` also prints the functions that ran before it was drawn.
- The chain: `func_800CCF70` walks the stage's pieces (0x54-byte records at 0x80032870, count at
  gp - 0x273C), asks `func_800CD1CC` whether each is visible, sorts the visible ones by depth and draws
  them with `func_800CD2D4` (near or far model) / `func_800CD36C`. The test itself is `func_800C709C`: the
  piece's bounding box against the screen's edges, which are floats in the view record at [gp + 0xF50]:
  +0x14C the projection distance (512), +0x150 the near limit (128), +0x154 / +0x158 top / bottom,
  +0x15C / +0x160 left / right (-238.7 / 238.7 in a fight: 256 less the camera's zoom). `func_800C6F08`
  writes them; the game's projection set-up (`func_800C6FA0`) reads the same values.
- The fix: `func_800C709C` is wrapped (`runtime/kernel.cpp`). For the length of the test the left and
  right edges are multiplied by how much wider than 4:3 the 3D view is being shown
  (`video_wide_factor()`, set by `hd3d.cpp`; 1 in the original picture, in 4:3 and on flat screens),
  then put back. Not during online play, because what is drawn changes memory.
- How the wrap is done: `sams64.toml` lists the function under `[patches] renamed`, so N64Recomp emits
  it as `func_800C709C_recomp`. N64Recomp also renames the game's own call to it, so
  `tools/fix_generated.py` points that call back at `func_800C709C`, which is the wrapper.
- Checked: in a 1280x720 widescreen window the pieces' appear / disappear distance went from a median
  of 301 to 394 pixels (x 1.31; the picture is x 1.33). A 4:3 window gives the same 301 as before, and
  the headless scripted run ends with the same RAM fingerprint as before (58906726A31605D5).
- Not checked: every stage (only the first two were on screen), 21:9, and whether the extra pieces
  ever push a frame's work past the time budget (`--ticks-per-frame`).

## Open graphics questions, second look (2026-11-12)
- **White disc / ring on hits:** tried reading polygon header word 2 bit 0x4000 as "half see-through"
  (it is set on the effects and the shadows). Wrong: the stage's buildings carry it too and went
  see-through, while the disc stayed solid. Removed. Still unexplained; needs a picture of the real game.
- **Online-play test "FAIL"** seen once after these changes was the test's own ending: the two copies
  stop on the same frame, and the one still on its last frame when the other closes reports a lost
  connection in place of a fingerprint. `tools/netplay_test.py` no longer counts that copy; all 89
  memory checks matched and solo, host and joiner give the same fingerprint as before (DBF3C0EE9DEB56DA).
- The Setup package was rebuilt with the widescreen fix and installed into `dist/verify` and
  `dist/ReSho 64`.

## Widescreen scenery in online play (2026-11-12): fixed
- The user asked why the scenery fix was off online. The reason was only that what gets drawn changes
  memory, and the two players' memories are compared: a widescreen player and a 4:3 player would differ.
- Now both copies use one fixed factor in an online game, `NETPLAY_WIDE_CULL` = 1.75 (a 21:9 picture),
  whatever screens they have (`runtime/kernel.cpp`). The netplay build tag is "SamSho64 netplay 2", so a
  copy without this refuses to link with one that has it.
- `SAMS64_WIDE_CULL=<factor>` forces a factor; `tools/netplay_test.py` sets it for all three runs so the
  ordinary run matches the linked ones. `--frames 8000 --sim "60,20,3" --fast`: PASS, 123 of 123 memory
  checks the same, one fingerprint for all three (and a different one from factor 1, so it is in effect).
- An online game therefore draws a little more scenery than an offline 4:3 game. Not measured: whether
  that ever costs a frame.

## Speed (2026-11-12)
- A normally paced 1280x720 widescreen window, enhanced graphics, Quality Auto, through boot, select and
  a fight: every `[perf]` line reads 59 fps (the arcade's 59.43 Hz pacing; the display was 60 Hz), with
  the time split about 78% video, 11% sound, 3% I/O, 7% the game itself. 4,200 frames took 72 s.
- Headless with no limit the same fight runs at 220 to 230 frames a second: about 3.7 times real speed.
- The game itself moves at half that: it waits two vblanks per step (every other vblank arrives in
  `func_800C1044`, the rest in `func_800C3594` / `func_800C3604`), and sends a 3D display list every
  other frame. So fights animate at about 30 steps a second on a 59.43 Hz picture. That is what the
  game's code does here; it has not been compared with the real board.

## Full-screen 2D graphics made for 4:3 (2026-11-12): first inventory, not complete
- The user wants to know how many screen-filling 2D graphics appear in fights, to judge making
  widescreen versions. `SAMS64_WIDE2D=<folder>` (widescreen window) finds them: a 2D graphic made for the
  512-pixel screen has picture in the last columns inside the 4:3 area and nothing just outside. It counts
  such lines per frame for the layers in front of and behind the 3D, and saves the arcade picture of each
  new pattern (48 lines or more).
- Sample: four fights of 9,000 frames with random presses (Haohmaru, Shiki and Rimururu with the Japan
  BIOS, Hanzo with the USA one; `tools/mashscript.py --seed 11..14 --until 12000`, fighter forced with
  `SAMS64_POKE`). 199 finds; 186 are small (a sprite crossing the edge: dust, effects, mostly behind the
  3D, median 82 lines) and 13 are large. The large ones, by kind:
  1. **Ink-splat wipe** at the start of a fight: a black screen with a white starburst, in front of
     the 3D, full height (every fight, frame 2623).
  2. **Round call** ("shobu" and the like): big brush characters in the middle, with something across
     the whole width on lines 70-215.
  3. **White flash behind the 3D**, full screen (heavy hits).
  4. **White flash in front of the 3D**, full screen (seen at three moments).
  5. **Two-face close-up**: hand-drawn close-ups of both fighters' faces over black, full screen, in
     front of the 3D (seen once, Haohmaru against Ukyo). Almost certainly one face per fighter, perhaps
     per version; where they are stored was not looked for.
  6. **Flame border**: see-through flames up both sides and along the bottom during a rage explosion
     (seen with two fighters; animated).
- Not seen in the sample, so not counted: finishing-blow screens, win poses, continue, anything a
  particular move or fighter brings up. The red screen with black silhouettes on a finishing blow did
  not trigger the detector, so it may already fill the wide picture.
- How each could be handled without new artwork (none of this is built):
  solid colours (3, 4, the black of 1 and 5) can be continued out to the sides by the renderer;
  the flames (6) can be stretched across, or their left and right halves moved out like the fight
  display; the wipe (1) can be stretched. Only the face close-ups (5) are real pictures: left in the
  middle with the black carried out to the sides they would need no new art either.
- Pictures: `recomp/wide2d/` (184 files), sheets `recomp/wide2d_a.png` and `wide2d_b.png`.
- The Setup package was rebuilt with the online scenery fix and installed into `dist/verify` and
  `dist/ReSho 64`.

## Art extraction for widescreen versions (2026-11-12): full rip done
- The user wants the big 2D screen graphics, every animation frame, in a folder to redraw for
  widescreen. `tools/extract_art.py` does it into `extracted_art/` (git-ignored: it is game artwork).
- **Runtime side** (`SAMS64_EXTRACT=<folder>`, `runtime/video.cpp`, arena scenes only):
  - `extract_art`: each switched-on tilemap layer is drawn again by itself into an empty 512x448
    picture and saved once per different picture if it is big (an eighth of the screen, or both side
    edges on 48 lines or more). Layers behind the 3D count too: the finishing blow's red screen, white
    flash and night sky with drifting lights are there (settings `0BFF`), on the layer the stage backdrop
    was on. A run of consecutive frames gets a sequence number; a change of the layer's settings starts
    a new one. At most 150 pictures per sequence, because a stage's own layers (backdrop `0FFA`/`0FFF`,
    a tree in front `0F4D`) are a new picture at every step for a whole fight.
  - `extract_sprites` (called after `screen_update`): the big sprites (a twelfth of the screen, 400 wide
    or 300 tall) drawn at the very front (depth value 0x700 or more), or half the screen at any depth,
    are drawn again by themselves. The fight display is small sprites; dust, hit rings and sparks in
    the arena are big ones at the fighters' depth (0x0CE-0x188) and are left out this way.
  - Every log line says who is fighting: fighter and version of both sides, from 0x8006A863/0x8006A89B
    and 0x8006A867/0x8006A89F (`hw_ram_byte`). The P2 word is right for computer opponents too.
  - Things that did NOT tell stage scenery from screen graphics: the layer's scroll words (a stage
    layer's picture changes with all eight position words unchanged: the game rewrites the tiles), its
    zoom (cut-in art zooms too, scenery is mostly 1:1), bit 0x0400 (8 bits per pixel; the paper texture
    has it as well). The limit of 150 plus "same layer and settings as a run that hit the limit" is what
    the script uses.
- **Fights that play themselves:** debug dip 2 bit 0 (PLAYER1 COM), poked with
  `SAMS64_POKE=1700-999999:1F802011=01`, hands player 1 to the computer (checked against a run without
  it: there the fighter stands still). With free play poked (`1F802047=01`) and Start/A pressed every
  300 frames a run goes up the arcade ladder by itself. The ladder is the same for every fighter:
  Ukyo (rasetsu), Hanzo (shura), Haohmaru (shura), Kazuki (rasetsu), Shiki (shura), Galford (shura),
  Sogetsu (rasetsu). 72,000 frames get a run through two to seven of them.
- **The script:** 22 runs (eleven fighters, shura and rasetsu), eleven at a time, about 25 minutes in
  all; a worker per run turns the pictures into PNGs; then everything is sorted together: each picture
  kept once, later showings of the same big animation left out when their pictures all but match
  (16x14 thumbnails), owner = the one fighter present every time it was seen, common when the fights
  share no fighter, a likelihood rule when two fighters were always there. One or two pictures seen in
  one fight go to `leftover_frames/`. `--sort-only` sorts `extracted_art/_runs` again without running
  the game (17 s).
- **Result:** 220 graphics, 4,661 pictures (164 MB with samples): common 34, Haohmaru 28, Galford 16,
  Ukyo 16, Shiki 15, Rimururu 14, Hanzo 9, Hanma 9, Genjuro 7, Sogetsu 7, Kazuki 4, Nakoruru 4,
  unsure_whose 57; 105 of them "fills_screen". Plus 381 leftover pictures and 841 scenery samples.
  Seen in it: the ink-splat wipe, round calls, win/combo calligraphy, the rage explosion's flame border,
  white flashes, the finishing blow (red screen, night sky, silhouettes), two-face close-ups, cut-in
  illustrations, ink portraits with the paper texture and win quotes. The three kinds the first version
  missed (wipe, round calls, close-ups) are sprites and are there now.
- **Known gaps:** only what the computer happened to do in these fights. Nakoruru, Genjuro, Hanma and
  Rimururu were never met as opponents and the bosses (Gandara, Yuga) and endings were not reached.
  Kazuki and Nakoruru have few graphics. A two-face close-up is one picture of a pairing, not a face per
  fighter. The sorting is automatic: some graphics sit under the wrong fighter or in common. Screens
  outside fights (select, versus, how to play) are not arena scenes, are shown 4:3, and are not ripped.
- Not built: a way to load redrawn pictures back into the game.

## Art extraction, second pass (2026-11-14): bosses and versus matches
- The user said yes to a second pass at the gaps. Three more kinds of run in `tools/extract_art.py`
  (`--passes ladder,boss,bossdirect,versus`; `run_plan` builds each):
  - **boss**: the ladder with debug dip 6 bit 1 (BOSS, `1F802015=02`). After the first fight (Ukyo) come
    the puppet boss, then Yuga, alternating with another number, and two runs (Hanzo's) went on past
    that to the end of the game and started a new one. 22 runs of 72,000 frames.
  - **bossdirect**: debug dip 3 = 08 (Gandara) or 10 (Yuga) makes that boss the opponent from the first
    fight. Four fighters against each, 30,000 frames.
  - **versus**: a two-player game with both sides played by the computer (debug dip 2 = 03). Both
    fighters are poked at the select screen (0x8006A863, 0x8006A867). On the version screen player 1
    starts on shura and player 2 on rasetsu; right changes it. 110 matches of 9,000 frames: each of the
    22 fighter-versions against the ones 1, 2, 3, 5 and 8 places on. The winner goes on up the ladder
    (a best-time name entry screen comes first).
  - Debug dip 6 bit 2 (ENDING) showed no effect in 12,000 frames and was not used.
- **Who the opponent really is:** the chosen-fighter word at 0x8006A864 keeps the ladder's opponent when
  a dip or the boss ladder puts someone else in the arena. The word at 0x8006A508 (also 0x8006A320) has
  the opponent actually there: 11 Yuga, 12 Gandara, 13 the puppet boss, 14 and 15 seen in the boss ladder
  (14 alternates with Yuga; 15 comes just before the game ends) and not identified. Bits 0x10 and 0x20
  are set on it at times between rounds and fights (35 = 3, 27 = 11); the script masks them off.
  `extract_who` in `video.cpp` reads it now.
- **Sorting changes:** repeats are matched more loosely (thumbnail distance 5 instead of 3; measured:
  true repeats sat at 0-4.9, different pictures from 6.4 up). Layer settings that are stage layers in
  dozens of fights (`0FFA`, `0FFF`, `0F55`, `0F4D`) always go to the scenery samples, because a short
  versus fight leaves them under the 150 limit. The same settings are not always scenery, though: the
  flame border's `0B4D` and the finishing sky's `0BFF` hit the limit in some runs, so a general "same
  settings as scenery anywhere" rule was not used.
- Tried and dropped: cutting a two-face close-up into a picture per face. A close-up is a rare event,
  most were seen in one fight, and the halves were as unattributable as the whole.
- **Result (162 runs, both passes):** 285 graphics, 6,034 pictures, 130 of them "fills_screen": common
  45, Galford 26, Ukyo 17, Haohmaru 16, Shiki 12, Hanzo 10, Rimururu 10, Nakoruru 9, Yuga 8, Sogetsu 7,
  Genjuro 5, Hanma 4, Kazuki 4, Gandara 1, boss_15 1, unsure_whose 110. 725 leftover pictures, 1,910
  scenery samples. 292 MB, plus 1.3 GB in `_runs` (kept so `--sort-only` can sort again).
- **Still open:** 110 graphics are "one of these two fighters": artwork seen in a single fight, which no
  amount of sorting settles (looking at it does). Some stage scenery with other layer settings still
  sits among the graphics (a village backdrop under Nakoruru). Gandara has one graphic. The endings
  were reached twice by accident and never on purpose; nothing says the ending scenes are arena scenes
  at all. Still only what the computer happened to do.

## Widened full-screen 2D pictures and the player's own widescreen art (2026-11-21)
- The user asked what to do with the rip: extend pictures with ChatGPT or stretch them. Answer given: most
  are animations, glows and flat colours that the game can widen by itself; only painted pictures are worth
  drawing. Built: the game's own widening, a loader for the player's pictures, a worklist, and the tool
  that turns a finished picture into the game's files.
- **In the game** (`runtime/video.cpp`, `prepare_wide_2d`; only in widescreen, only in fights shown wide,
  never in the 4:3 picture): each frame every enabled tilemap layer is drawn by itself into its own wide
  buffer (`g_layer_px`), and the big front sprites into `g_spr_px` (same test as `extract_sprites`). A
  picture that stops dead at the old screen edges (`stops_at_edges`: something in the last 8 columns inside,
  nothing in the 8 outside, on 48+ lines each side and 90% of the lines that reach an edge) is stretched
  sideways about the middle by `video_wide_factor()`: layers by resampling the buffer (`stretch_wide`),
  sprites by widening their jobs (xpos and zoom) when the sprite list is rebuilt for the wide pass. Stage
  layers carry on past the edges by themselves and are left alone. The wide back layers are redrawn after
  the arcade picture's middle was copied out, so `g_bitmap` stays exactly the arcade's.
- **The player's pictures** (`runtime/wide_art.cpp`): `widescreen_art/<16 hex>.png` next to the exe,
  448 lines high, any width, centred; alpha 255 solid, 128 half, 64 added, 0 nothing. The name is the
  CRC-32 of the arcade frame's PNG bytes (R, G, B, A as extracted_art saves them), top half then bottom
  half, so it matches one exact frame. A matching layer or sprite picture is replaced by it (sprites: put
  in at their priority group, the big jobs left out of the list). Read with WIC on first use.
- **Menu:** Display, "Full-screen 2D": Widened (default) / Arcade 4:3, shown in widescreen only
  (`widescreen_2d` in settings.ini). `SAMS64_WIDE2D_OFF=1` turns it off for tests.
- **Checked:** widescreen window, scripted fight start: the ink-burst wipe and the round call fill the
  wide picture (before: a 4:3 box over the fight). A stand-in picture made for the ink burst (stripes in
  the sides, scaled 3% and shifted as an image generator might) went through `tools/apply_art.py`, was
  lined up (size x1.000, offset +9, +2), and the game used it at frames 2625-2626, the frames around it
  unchanged. The stand-in was removed afterwards. Widescreen window with it all on: 59 fps, picture
  3.3 ms a frame. Headless fingerprint unchanged (9AEE0418C438E8BB).
- **`tools/widescreen_work.py`** -> `widescreen_work/` (git-ignored): 79 pictures in `1_worth_drawing`
  (each: the key frame on a 1920x1080 canvas with magenta sides to fill, what the game does now, info.txt),
  50 that the game stretches in `2_game_widens_itself` (before/after sheets per owner), 156 in
  `3_needs_nothing.txt`. Its own guess (sharp-edge share, `--threshold 0.10`) missed the soft painted
  portraits, so `tools/widescreen_choices.txt` holds corrections made by eye (draw / stretch / scenery).
  Canvas backgrounds: black for "_add" pictures (added like light), bright green for see-through parts.
- **`tools/apply_art.py`**: for each `my_wide.png` in a worklist folder (or `--graphic` + `--picture`):
  read at its height (the arcade's 512 columns = a 4:3 area), size and position searched to match the
  key frame, the arcade middle put back exactly (`--use-my-middle` to keep the player's), backgrounds
  removed, and a picture written for every frame that only slides or fades the key frame (searched
  sideways shift and brightness; error over 0.2 = a different picture, left stretched). Writes
  `widescreen_art/` and copies it to `recomp/` and `dist/ReSho 64/`.
- **Limits:** a replacement matches one exact frame, so a showing that differs by a pixel (a drifting
  light) keeps the stretch; frames that are a different picture (the ink burst grows: 9 of its 10 frames)
  need their own drawing or stay stretched; repeats left out of the rip are not covered; picture-for-
  picture replacement draws sprite art at one priority level. Cut-ins that reach one side may already
  be drawn past the old edge by the game; not checked one by one.
- The Setup package was rebuilt and installed into `dist/ReSho 64` (the user's copy keeps Picture shape
  4:3 until they change it).
- **When each picture shows (2026-11-21):** `tools/art_context.py` finds, for every worklist graphic, a
  rip run that showed it (run pictures matched by file contents), replays that run headless to the
  moment (the runs repeat exactly: same script, pokes and BIOS; 21 minutes for all, 14 at a time) and
  saves the arcade screen a second before and at the moment as
  `extracted_art/<owner>/<graphic>/where_it_appears.png` (list: `extracted_art/moments.tsv`). Labels from
  looking at them are in `tools/widescreen_moments.txt` (round won: winner's portrait over the fallen
  loser; sword clash: both faces; super move: ink drawing then a flash; end of the match: black-and-white
  close-up with the health bars gone; special-move cut-ins; match decided: red screen and what follows;
  round start; colour flashes; glows; background changes; Yuga). `widescreen_work.py` copies the picture
  and the label into each worklist folder, the before/after sheets and list.txt.
- Everything widened or listed is from arena scenes only (3D fight camera on): title, select, versus,
  how-to-play, continue and menus stay 4:3 in widescreen as before.
- **Three choices (2026-11-23):** Display > Full-screen 2D is now Arcade 4:3 / Stretched / Edges stretched
  (`widescreen_2d` 0/1/2; old files with 1 keep Stretched). Edges stretched (`stretch_edges`) keeps the
  middle as drawn and pulls only the outer 86 arcade columns on each side out to the screen edge; for the
  big front sprites it reshapes their picture (`g_spr_px`) and draws it the way replacement art is drawn.
  Checked: clean-boot fingerprint unchanged, the mapping is continuous; not yet looked at in a window.
  The user's picks from mock-ups (`widescreen_work/examples`): stretch the red screen and end-of-match
  close-up.
- **Choice per kind of picture (2026-11-23):** a WIDESCREEN menu page (between Display and Audio; health
  bars moved there too) with Arcade 4:3 / Stretched / Edges stretched for special move pictures, sword
  clash, round won portrait, super move, match decided, end-of-match close-up, background change and
  everything else (`widescreen_2d_<kind>` in settings.ini, default Stretched; "everything else" is the old
  `widescreen_2d`). The game tells the kinds apart by fingerprint (`wide_art_key`):
  `recomp/runtime/wide_kinds.inc`, 3,009 fingerprints, made by `tools/wide_kinds.py` from the rip and
  `tools/widescreen_moments.txt` (numbers only, no picture data). A picture missing from the list straight
  after a listed one in the same layer is taken as more of it (2 frames). Tabs now share the panel width.
  Checked: builds, clean-boot fingerprint unchanged. Not checked in a window: the menu page's look and
  that each kind is recognised in play.
- **Special-move pictures need nothing (checked 2026-11-23):** they are one whole picture on tilemap layer 1
  (sometimes others) moved by the layer's x scroll, and the game keeps the whole picture in the tilemap. So
  with the widescreen margins they already come in from past the new edge, stop showing the whole fighter
  and leave past the far edge (probe of all 11 fighters' ladders: no sliding frame stopped at the old edge).
  The 4:3 rip made them look cut. The only "special move" frame that does stop at the edges is the one-frame
  white flash at the start (common/007 frame 1, also drawn on layer 2/3). So the Special move pictures row
  was taken off the Widescreen page (and its setting key); kind 1 now follows "Everything else".
- **More widescreen choices (2026-11-23):** defaults now Health bars at the screen edges and special move
  pictures Edges stretched (the rest Stretched). Sword clash has a fourth choice, Faces moved out
  (`split_to_edges`: each half of the picture moved out by the extra width, middle left clear).
  "Sides outside fights" (`widescreen_sides_outside_fights`, 0 black default, 1 blurred): on 4:3 screens in
  widescreen, fe_d3d11.cpp copies the 4:3 picture, draws it stretched over the wide area darkened and
  blurred (the backdrop shader, texel x12), then sharp in the middle. Special-move pictures slide in from
  one side and out of the other (their column ranges over the frames), but the drawing ends at the old edge,
  so "coming in from the new edge" would need wider art: not built. None of this seen in a window yet.

## CRT screen filters (2026-11-23)
- Screen filter now also has CRT and CRT (curved) (`screen_filter` 3 and 4), copied from ReBusters 2nd
  (`D:\Beast Busters 2nd Nightmare`): the shader in `frontend/fe_d3d11.cpp` (224 gaussian beams, glow,
  aperture-grille mask, linear light; curved = tube warp with rounded, shaded corners), `g_blit_crt` set in
  `fe_menu_host.cpp`. Changes for this game: the curved corners use the drawn picture's own shape
  (`aspect` = width / height, so it fits the widescreen picture too) and the glow's pixel size follows that
  shape; the blurred widescreen sides are drawn without it and the filter then goes over the whole picture.
  ReBusters' mouse/light-gun warp (`crt_warp`) is not needed here (no pointer on the picture).
- Checked only with a numpy copy of the shader on a saved frame (widescreen_work/examples/12_screen_filters.png)
  and a clean build (boot fingerprint unchanged); not yet seen in the game's window.

## Play-test fixes (2026-11-26)
- Sword clash default is now Faces moved out (`wide_2d_kind[1] = 3`): the faces slide in from each edge, so
  each half goes to its own wide edge. A picture that fills the middle of the screen (the white flash just
  before the faces, `fills_middle`) is stretched instead of split. Existing settings files keep their choice.
- Continue screen: the last ~9 frames of a fight have no 3D (only the stage's 2D backdrop and the win text,
  fading), so `wide_scene` said 4:3 and the picture dropped to 4:3 for a moment before the continue screen
  (an arena scene, wide). hd3d now keeps a wide frame wide for up to 30 frames while there is no 3D at all;
  a non-fight screen with 3D still goes 4:3 at once.
- The tap-the-button icon in a clash (sprite, 112x96, slides in from the right to x 208, line 320) was in
  place in a headless widescreen replay (Haohmaru v Haohmaru, frame 24696): not reproduced; asked the user
  for a photo. Same for the "white hit screen" that looked 4:3 (Shiki's white entrance is not it).
- Headless widescreen check used here (removed again): screen_update(true) with the wide factor 4/3, dumping
  g_below_w + g_over_w (2D only, no 3D) - see wide_view.py in widescreen_work.
- **Tap-the-button icon half on screen (found):** the game parks the red button icon (group 2, 112x96) at
  x -152 when it isn't in use, out of the arcade's sight; the widescreen sides showed part of it. Now a
  group-2 sprite wholly outside the 512 columns isn't drawn when the sprite margin is on (`draw_sprites_buffer`).
  Seen in Hanzo's and Shiki's ladder runs (hundreds of frames).
- **White super move (found):** the struck fighter's white portrait (layer 1, settings 0FCD) is cut at one
  edge only, and `stops_at_edges` wanted both edges, so it stayed 4:3 beside the stretched ink drawing.
  `stops_at_edges(buf, one_side)` now also takes a cut at one edge, except on the stage scenery settings
  0FFA/0FFF/0F55/0F4D (`stage_scenery_regs`), which end at one edge on some stages. All-fighter check: the
  one-sided cuts were those scenery layers, the super portraits (0FCD), round-won portraits (0BE5) and
  background changes (0BC5/0BCA).
- Hanzo's intro (when he is the second fighter): ninja stars with his intro words fly in from the left; in a
  headless widescreen replay they look right. Asked the user what they saw.
- **"As drawn" (2026-11-26, the user's choice, now the default):** widescreen mode 4 (`as_drawn` in video.cpp):
  the game's own picture at its own size, nothing drawn in. Cut off at one side only -> moved out to that side
  by the extra width (`move_to_cut_side`), so the cut sits on the screen edge; cut at both sides with plain
  edges (a background colour, 90% one colour) -> the edge colour carries on (`fill_sides`); cut at both sides
  with drawing at an edge -> only the outer strips stretched (`stretch_edges`). Defaults: Everything else,
  round won, super move, background change = As drawn; match decided and end-of-match = Stretched (the
  user's earlier choice); sword clash = Faces moved out. Menu lists As drawn first (`w2d_index`/`w2d_mode`
  map menu order to the stored values). Checked headless on 8 runs (supers, round-won portraits, flashes,
  background changes): looked right; not yet seen in the game window.

## Widescreen page previews (2026-11-26)
- The Widescreen page shows, beside the panel, a picture of the focused row's moment as its current choice
  shows it (`draw_preview_card` in menu.cpp, `uip_preview` in fe_ui_d3d11.cpp: texture slot t2, shader mode 3).
  The pictures are previews/<name>_<value>.bmp next to the exe (480x270), made by Setup on the player's PC
  from their own ROMs: tools/install/make_previews.py runs five two-player fights (both sides the computer)
  without a window, with --preview-dir / --preview-at name@frame (video.cpp `make_preview`: every choice of
  that row at that frame; 2D widened as in the game, the arcade's 3D in the middle with its outer strips
  stretched). Runs from a copy of the exe in _previews_tmp so a settings.ini can't change the fights. ~1 minute;
  never fatal. Uninstall removes previews/. Checked: a silent Setup install made the same 32 pictures as the
  dev build. Names: hud, clash, round, super, decided, end, background, other, sides.
- The panel moves left on that page to make room (card 380-640 units wide; no card if the window is too narrow).
- Widescreen rows reordered to the order things come up in a fight.
- "As drawn" `plain_edge`: an edge counts as plain only when it is covered all the way down and 99.5% one
  colour (a layer touching the edge on some lines only was taken for plain and drawn on as streaks).
- Not yet seen: the card in the real menu (no game window opened).
- Help lines on the Widescreen page shortened (the long ones ran out of the panel into the preview card; seen in
  a real screenshot taken with --menu-test widescreen, the user agreed to the window once).
- **White flash before round one shown 4:3 (user report):** those frames have no 3D, so `wide_scene` said 4:3.
  hd3d `plain_flash`: no 3D and 90% of the 2D (arcade columns and 80 either side) one colour, not black -> wide.
  Headless check (Hanzo ladder): frames 2483-2484 counted as a flash, the fight wide from 2485. Rounds 2 and 3
  never left widescreen. The stage zoom before the fight (2D, no 3D) stays 4:3 as designed.

## Game icon from the title logo (2026-11-26)
- Like ReBusters 2nd: Setup (`build_from_rom.py`, `make_rom_icon`, step 95) runs the new game headless from power
  on with no input, saves frame 1800 (the title: the Samurai Spirits logo on black) and `tools/install/rom_art.py`
  (ReBusters' plain-Python BMP -> PNG-in-ICO, adapted) cuts the logo (x 24-502, y 24-372, the TM blanked), centres
  it on a black square with rounded corners, sizes 256/48/32/24/16, and the game is linked again with it. The
  exe's icon is what the shortcuts and the Apps entry show. Never fatal (plain icon otherwise). Checked with a
  silent Setup install: "icon: made from the title screen", the installed exe shows the logo.
- Setup.exe's icon and Setup's picture exist before any ROM is chosen, so they can't come from the ROMs: still
  make_package.py's plain "64" tile and the plain dark window, unless icon_art.png / setup_art.png are added
  (ReBuriki's way, official artwork, the user's call).

## Setup's picture and icon (2026-11-26, the user's choice, as with ReBuriki's official art)
- `shiki_art.png` (repo root): official artwork of Shiki the user found and saved (500x846, white background).
  `widescreen_work/make_setup_art.py` cuts her out (flood fill of the near-white border), stands her on Setup's
  dark colour with a soft red sun behind (our own drawing) and writes `setup_art.png` (760x1160 = Setup's 380x580
  column at 2x). make_package.py ships it as files/setup_art.png. Checked with Setup /shot (examples/24).
- `icon_art.png` (repo root): the title logo cut from frame 1800 (TM blanked, black see-through) for Setup.exe's
  icon (make_logo_icon). It is made from the ROM; the user chose to ship it (the game's own icon is still made
  again at install from the player's ROMs). These three pictures are kept in the repository like ReBuriki's.

## Slowdown in fights (2026-11-27)
- The user's play log (`sams64.log` next to the installed game, 26 Nov) shows 59 fps throughout except two 10 s
  stretches at 56 and 57 fps (frames 42000-42600 and 43200-43800). Their times match two builds
  (`build_recomp.ps1`, every core) run while they played. Not the game: the PC was shared.
- Measured headless, fights: the game's work comes every other vblank (a 30 Hz loop), about 47,000 of the
  100,000 ticks it has; work that runs past one vblank finishes in the next and the rhythm doesn't change,
  so no frames are lost in the game itself. The CPU cost of a fight frame here: median 4.5 ms, worst 9 ms.
- Change: with a window the game runs at "above normal" priority (`fe_window.cpp`), so background
  programs can't take its time. Headless runs (Setup's previews, tests) stay normal. Fingerprint unchanged.

## Leaving the operator menu (2026-11-28)
- EXIT on the Test menu's main page makes the game jump to the BIOS start (0xBFC00000), a power-on reset.
  That address isn't recompiled, so the game stopped with "indirect call to BFC00000" (an error box).
- Now `get_function` (stubs.cpp) treats it as a reset: with a window `g_reset_hook` = `host_restart`
  (settings and save memory written, a fresh copy started, as System > Restart game); headless the run ends
  with exit 0. Checked headless with `tools/testmenu.py exit 7 300`: "[reset]", nvram written, and booting
  that nvram again gives the clean-boot fingerprint (9AEE0418C438E8BB). Not yet tried with a window.

## Window icon (2026-11-28)
- The window class had no icon, so the title bar showed Windows' default (ReBuriki, ReBusters 2nd and ReLayer
  are the same). `fe_window.cpp` now loads icon resource 1 (built into the installed game by
  build_from_rom.py) for the title bar, taskbar and Alt+Tab; a source build without it keeps the default.

## End of the how-to-play demo stays widescreen (2026-12-03)
- The user saw a moment of black bars as the attract mode's how-to-play demo ends, before the widescreen
  demo fight. Measured headless (a probe of hd3d's decision, removed): frames 7102-7166 went 4:3. The demo
  ends on the cliff stage fading to black; the game stops sending its 3D camera, so the arena signal
  (`video3d_arena`, 4 frames of grace) drops while 27 stage triangles are still drawn.
- `hd_draw` now keeps the picture wide while a scene that was wide keeps fading: unclipped 3D, and the 2D
  picture's average brightness (`picture_brightness`) darker than two frames before, or black. The
  high-score screen after the demo fight (which the user likes in 4:3) dims too, but only after it is up:
  on its first frame the brightness is unchanged, so it still goes 4:3 on the same frame (8668, 20365).
  Over the whole 24,000-frame attract loop those are the only changes. The decision is reused when the
  pause menu draws the same frame again.
- Clean-boot fingerprint unchanged (9AEE0418C438E8BB).

## Slow Enhanced mode on weak graphics (2026-12-03, ported from ReFury)
- A Quiver review of ReSho 64: "very slow on Steamdeck OLED" in Enhanced, even turned down. Why: every quality
  used 4x MSAA, the smallest preset (2x = 1024 lines) is more than the Deck's 800-line screen, Auto never
  measured anything, and the software rasteriser still drew every 3D triangle into a picture nobody saw.
- Ported from ReFury (its NOTES, "2026-12-03: slow Enhanced mode on weak graphics"), the user asked for it in
  every recomp:
  - **Low 1x** preset: 512 lines, no anti-aliasing; stored as quality=6, listed second in the menu.
  - **Auto steps down** (hd3d.cpp `auto_step_tick`, D3D11 timestamp queries): 4x AA, 2x, none, 3/4, 1/2 of
    the resolution, never below 512 lines; on card time over 12.5 ms, or over 8 ms with 6+ of 120 frames
    late. Never steps back up while running.
  - **No software 3D while Enhanced draws the picture** (`video3d_set_software`). ReSho 64 has no delayed
    3D copy (ReFury's g_3d_shown), so here `video_frame` reads the flag the frame was drawn with
    (`g_picture_has_3d`), and a frame drawn without software 3D (just after F9 to Original) is still drawn by
    the high-resolution renderer (`video_picture_has_3d`, fe_d3d11.cpp). Headless runs (tests, Setup's
    previews) always draw software 3D.
  - Log lines: "system: ..." at start, "[perf] ..." every 10 s. advapi32 on both link lines.
- Tested: fingerprint 9AEE0418C438E8BB, netplay_test --fast --sim "40,10,2" PASS. Not tested in a window:
  Auto stepping down (WARP), Low, F9 around the switch, the [perf] lines. The windowed test run was refused
  in this session; the user tests the installed copy.

## Floor cracks (2026-12-03, fixed)
- The user saw holes in the corners of the floor on Hanma's stage (the wooden clockwork room) in widescreen.
- Checked with each frame's 3D triangles (a temporary dump, removed) for Haohmaru against Hanma, Genjuro,
  Kazuki, Sogetsu, Shiki, Nakoruru, Ukyo, Galford, Hanzo, Rimururu (6000-9000 frames each, so not every
  variant of every stage): the only gaps are where the widened view runs past the edge of the set the game
  built for its 4:3 camera (bottom corners on Hanma's rooftop and gear room; one whole side of Genjuro's dojo
  at some angles; Kazuki's bridge edge; a corner of Shiki's). No hole inside the wooden floor itself was
  found, and the windowed shots of the clockwork room show the floor whole.
- Tried: filling such gaps with the floor mirrored at its edge (composite shader). It made visible V-shaped
  joins and painted the roof edge over the town on the rooftop: worse than the gap. Removed.
- What the user meant were cracks: hairlines of the backdrop between neighbouring stage pieces, which in the
  game's data miss each other by about 0.5-4 arcade pixels (wider towards the camera; the back of Hanma's
  clockwork floor is over 4). In the arcade's 4:3 picture and the software renderer too.
- Fixed in the HD composite (`fill_crack`, hd3d.cpp): a pixel with no 3D takes the colour of the nearer side
  when, in at least 2 of 4 directions, there is solid stage on both sides at most 6 arcade px apart and the two
  sides are within 10% of each other's distance from the camera. Needed: a second render target with the
  stage's distance (0 for fighters: they are drawn lit, `packet[1] & 8`, the stage isn't) and a coverage pass
  (see-through texels are left alone, as are the gaps between the maple leaves on Nakoruru's and Rimururu's
  stage). The distance test keeps the strip of sky between two masts on Galford's ship; the 2-direction rule
  keeps the inside corners of railing openings. Costs about 0.1 ms of graphics card a frame (RTX 5070 Ti, 1706x960).
- Checked with window runs on all 11 stages (before/after/holes shown, `widescreen_work/floor/stg.py`): every
  change is a seam (boards, planks, a carpet edge, a beam). Left: a few pixels between a fighter's spikes
  during the one-frame white hit flash (the flash is drawn unlit); one small notch where Hanma's clockwork
  crack meets the green beam in 4:3 only.
- **Corner "black triangles" (Hanma's clockwork room, the user's report), fixed (2026-12-04):** a crack in
  the floor. Two of its pieces (models 2A6E74 and 2A6E7B, part of 2A6E5F-2A6E9E) don't meet just outside the
  4:3 picture, and the wedge between them grows towards the front corners. In widescreen the pillars' bases
  (models 2A6DE1/E8/EF, tex 13/14 pal 1344), which go on below the floor, are drawn there and show through
  black; in 4:3 they're culled. The rooftop has the same crack (the floor is the same models), showing a
  yellow sliver, also in 4:3 (left as the game draws it there).
  Found with a temporary probe listing the triangles under a pixel, then hiding models one range at a time.
  Fix: `kCrackedFloors` in video3d.cpp lists the floor's models. Those pieces are marked (HdTri.black, flag 16:
  the stage target's second channel) and drawn again 4x bigger about their middle (extend_stage; texture
  mirrored past its span, the light as it was) into a picture of their own with its distance. In widescreen
  the composite shows that floor where the scenery lies under it (3% margin) and the hole has the real floor
  on at least two sides, going left/right/up/down across the hole (`floor_round`): not past the floor's edge
  (between the railings, behind the green beam). Fighters stay in front (the stage target is 0 there).
  Checked: all 11 stages, 16:9 and 4:3. Only Hanma's changes, only in widescreen; every change is a dark or
  yellow gap turned to floor. No measurable cost. Left: a dark slatted hole by the green beam on the rooftop
  (bounded by the beam on two sides, so the rule can't tell it from the edge), also in 4:3.
  Tried first, dropped: replacing dark pixels in general (hit real dark art: Genjuro's and Shiki's floor gaps,
  the rooftop's green beam, Kazuki's bamboo, the fighters' shadows), carrying on every stage polygon (a jumble
  of planes). Kazuki's bridge drop is meant to be there (the user): never fill it. `SAMS64_EXTEND=0` turns
  the fix off, `SAMS64_NO_EXTEND_SHOW=1` keeps the floor carried on but doesn't show it.
  Survey of all stages for more (2026-12-04): `SAMS64_CRACK_ALL=1` treats every floor as cracked and
  `SAMS64_CRACK_SHOW=1` paints what would be filled magenta (`widescreen_work/floor/crackwalk.py`, `cwside.py`).
  It marks real scenery under floor level too (shrine steps, Hanzo's sunken floor), so read the pictures.
  Only Hanma's floor has such a crack. Different problem: Genjuro's and Shiki's rooms aren't built past the
  4:3 view (no walls, floor or ceiling there, no 2D backdrop behind), so the widened sides show black. Hanzo's
  and Kazuki's sides show their 2D backdrop (fine; Kazuki's drop is meant).
- Test switches: `SAMS64_NO_CRACK_FILL=1` (as before), `SAMS64_SHOW_NO3D=1` (magenta: no 3D left after the
  fill; cyan: see-through texel), `SAMS64_CRACK_ZTOL` (the distance limit, default 0.1).

## Save states, the new pause menu, weak graphics cards (2026-12-04, for 0.1.2)

The three queued items of `D:\Recomp Shared\TRACKER.md` (owner: "Let's get 1, 2, and 3 done"), ported from
ReBuriki's working copy (which has ReFury 0.1.6-0.1.8 in it) by a three-way merge: base = the ReBuriki commit
ReSho was copied from, theirs = ReBuriki now (BURIKI_ renamed SAMS64_), ours = ReSho. Work files in
`work_port/` (not part of the game). Backup of the code before: `backups/code_2026-12-04_before_ports`.

- **Weak graphics cards:** ReSho already had the Low quality, Auto stepping down, the software-3D skip and
  the [perf] log lines. New: the **Graphics card** setting changes straight away (`switch_gpu` in
  fe_window.cpp; test switch `SAMS64_GPU_AT="frame:card,..."`).
- **Save states:** `savefile.cpp` / `savefile.h` (file magic `RESHO64S`; `SAMS64_STATEFILE=save:N:path;load:N:path`
  for tests), `frontend/fe_slots.cpp` (8 slots + undo.state in `saves/`, with pictures), the keys and buttons
  in fe_input.cpp (`k_ss_names`, `back_chords`: the save state buttons are taken out of what the game sees).
  ReSho's controller sources are 64-bit (`SRC_BIT`, SDL's generic buttons above SRC_J1), ReBuriki's 32-bit: the
  merged code uses `uint64_t` / `SRC_BIT` throughout. Linked with `--disable-dynamicbase` (build_recomp.ps1 and
  build_from_rom.py) so a file saved in one run loads in the next. Setup keeps `saves/`; Uninstall deletes it
  only when asked to delete the settings too.
- **The pause menu (design A):** ReFury's slanted strip with the sections, the settings in a slanted panel.
  ReSho's colours in product.h (strip 16131A, accent D23A24, darker accent 9E2414, ink 160806; the test
  switch `SAMS64_MENU_COLOURS` overrides them). The fighters' illustrations (menu_art.cpp, from the ROMs) are
  drawn toned inside the strip. The title is 一時停止 ("pause") in `UI_FONT_JP`: the first of HG Gyoshotai,
  HG Seikaishotai, Yu Mincho, MS Mincho, Yu Gothic UI ... that has the four characters (a brush font when
  Office's HG fonts are there, otherwise Yu Gothic, which every Windows 10/11 has); "PAUSE" if none has.
  Pages: Resume, Save states, Picture (the old Display and Widescreen pages together: a widescreen row shows
  its preview under the rows, which make room for it), Sound, Controls (a third group, Save states),
  Game (the old Game and Rules pages together), Online, System. Old page names still work for `--menu-test`.
- Merge slips found and fixed: a shader string line broken by a raw newline, a duplicated
  `g_picture_has_3d`. (The Bash tool's heredocs ate backslashes in my edit scripts: escapes are written with
  chr(92) now.)
- Tested (hidden windows): every page drawn at 1920x1080; save at frame 2000 (attract) and 3600 (a fight,
  Haohmaru v Hanzo, widescreen Enhanced), loaded in fresh runs with `SAMS64_STACK_SHIFT` /
  `SAMS64_ARENA_SHIFT`: the same RAM fingerprint at the end as a run that never saved; quick save F5 / next
  slot F7 / the Save states page with both pictures; netplay_test PASS (40 ms, 2% loss, fast). Not tried on a
  real controller.

## The menu in two steps, QUIT, Peek, filter card, sound options (2026-12-04, for 0.1.2)

Copied from ReFury 0.1.9 and 0.1.10 (D:\Recomp Shared\TRACKER.md section 3b; ReFury's NOTES.md explains each
piece). Merged three ways (base: ReBuriki's design-A copy, which is what ReSho's menu came from), then every hunk
from ReFury checked by hand so nothing of Fatal Fury came along (its step buttons, Li Xiangfei, Language row,
one-press rebinding, 432-line picture). work_port\m2 has the merge; backups\pre_menu3b the files before it.
- Sections: RESUME, SAVE STATES, PICTURE, SOUND, CONTROLS, SYSTEM (the old GAME page plus the operator menu,
  Pause in the background, Menu style, Menu mouse), ONLINE, QUIT (a box: Back to the game / Restart / Quit).
- Two steps (menu_style 0, the default) or Quick (1, the old LB / RB way). Menu mouse off by default.
- Peek: hold Y / P (middle mouse with Menu mouse): the menu fades away to the paused game.
- Screen filter card: uip_preview_card (renamed from ReFury's uip_preview, which in ReSho already draws the
  widescreen preview pictures), drawn as overlay mode 6 (mode 5 stays the widescreen preview; both share texture
  slot t3, never in the same frame).
- Sound: Sound in the background, Sound output (audio_out.cpp taken whole from ReFury: waveOut by device, full
  names from Core Audio). System: Pause in the background (off by default).
- product.h gained PICTURE_TOP 0, PICTURE_H 448, FRAME_HZ, FRAME_HZ_TEXT (the names ReFury's shared code uses).
- Tests: --menu-test display-list / quitbox / filter / filter-peek / "display@Sword clash"; --shot-frames;
  SAMS64_MENU_ART=N picks the strip's picture (the contact sheet, work_portrt). Key runs: into PICTURE and back,
  down to QUIT, the box, Back to the game (game carries on); mouse clicks QUIT then Back to the game.
  netplay_test --fast --sim "40,10,2" PASS. Not tried on a real controller or by hand with the mouse; Sound
  output not heard by ear.

## Picture tabs, saving over a slot at once (2026-12-04, for 0.1.3)

Asked for by the owner (relayed by the ReFury session).

- **Picture page tabs.** `menu.cpp`: `g_pic_tab` (0 Display, 1 Widescreen); `pic_row_tab()` puts every row
  from "Health bars" on (`pic_wide_first()`) on the Widescreen tab, and `item_visible()` hides rows of the
  other tab. Inside the page PREV / NEXT (LB / RB, Q / E) call `set_pic_tab()`; in Two-step mode they never
  leave the section, in Quick mode they go on to the next section past the last tab. On the section list
  LB / RB still jump sections. The pills are drawn top right of the panel and are mouse hits (`HIT_PTAB`).
  The hint bar label reads "Display / Widescreen" inside the page. With widescreen off the Widescreen tab's
  help says how to turn it on. `--menu-test "display@Row"` picks the row's tab.
- **Save states page:** X / F5 on a filled slot saves over it straight away (no second press). Delete
  still needs two presses.

## Tabs menu style, the default (2026-12-04, for 0.1.4)

Asked for by the owner (relayed by the ReFury session), from ReFury's `D:\Recomp Shared\tabs_menu\refury_tabs.diff`.

- **Menu style: Tabs** (`menu_style` 2, `tabs_style()`). It works as Quick. `draw_tab_band()` draws a band across the top
  with the title (一時停止 when the PC has the font), the game's name and the 8 sections as tabs (gliding bar,
  LB / RB or Q / E at the ends, HIT_TAB clicks). There's no strip; the panel is lower, without its title, and the fighter art is faded
  inside the panel; the filter card on the left is up to 700 wide; the save cards sit higher. ReSho keeps its own
  colours (ink band, vermilion edge, MENU_TINT art).
- **The default.** `settings_defaults` sets `menu_style = 2`, and the ini key is now `pause_menu_style` (0-2), so an old
  install's saved `menu_style = 0` is passed over once. Tests: `--set pause_menu_style=N`.
- **Picture page in Tabs.** LB / RB always change the section, so the page's own tabs become a switch row:
  `k_display[0]` ("Show", `CHOICEV(..., tabs_style)`), drawn as DISPLAY | WIDESCREEN halves with arrows at the ends
  (HIT_PTAB per half). `pic_row_tab()` returns -1 for it, so it shows on both sides, and `set_pic_tab()` keeps the
  row on it. A widescreen row's preview goes on the big left card (16:9, not slanted, captioned "Row: Choice"),
  not under the rows; the help line says "on the left". Two steps and Quick are as in 0.1.3.
- Checked: fresh settings and an old `menu_style = 0` settings.ini both open in Tabs. Clicking a band tab and the
  switch halves works.


## From the GitHub issues (2026-12-05; TRACKER 6a, 6b, 6d)

- **Hanzo's stage intro (ReSho64 #2, 6d).** The shuriken thrown at the camera are sprites in priority group 4
  (tiles 0x43Cxxx / 0x43Dxxx, palette 0x0C), which MAME's mixing (and ours, copied from it) draws behind the 3D,
  so the stage covered them; on the arcade they fly in front. They are the only group-4 sprites with a near depth
  (0x79E): the fight effects in group 4 use 0x100-0x18E and the select screen 0x3C (surveyed over a whole
  Kazuki v Hanzo match, frames 300-9000). `draw_sprites_buffer` now draws a group-4 sprite with depth 0x700 or
  more as group 3, the lowest group in front of the 3D. Checked headless (Kazuki v Hanzo, `SAMS64_POKE` 8006A863=06,
  8006A867=05, frames 2620-2700): the four stars now stick in front of the wall. Not compared with a real board.
- **Game buttons in the menu (ReSho64 #3, 6a; System page, `menu_game_buttons`, on by default).** The same design
  as ReFury's (its NOTES "2026-12-05: Shared buttons and Game buttons in the menu"), plus the numbered-button rule below:
  - A key or button does one thing only. One that already has a job in the open menu keeps it: the arrows, Enter,
    Space, Esc, Backspace, Tab, F5, S, Delete, Q, E, PgUp, PgDn, P (`menu_fixed_key` in fe_menu_host.cpp), and an
    Xbox-layout controller's D-pad, A B X Y, LB RB, Start, Back.
  - Any other key or button that is on a player's game control (either player) does that control's menu job:
    stick = move (with key repeat), A = choose, B = back, C / D = previous / next tab, Start = back to the game,
    coin = nothing. Keys come through the key queue (`bind_key_game_control`); controller buttons are read each
    frame per player with their own layout (`bind_pad_game_controls`), and one already held when the menu opens
    is not a press.
  - A DirectInput controller's numbered buttons are the exception: their fixed jobs (1 choose, 2 back, 5 / 6 tabs)
    were a guess, so a numbered button on a game control does the game control's job instead.
  - With the default keys: Z choose, X back, C / V tabs, 1 back to the game (player 2: A choose, W next tab; S
    stays "save here", Q stays the previous tab).
  - Checked in a hidden window with the default keys: V, V, C changed the tabs, the down arrow moved, Z switched
    Mute, X closed the menu. Not tried with a real controller or arcade encoder.
- **Start / Insert coin keys (6b).** Already there: Controls > Show: Cabinet, sticks... has Start and Insert coin, for
  the player chosen in the Player row. A key is stored as the key Windows reports when it's pressed (its virtual
  key: the letter printed on it on any layout, the digit for the top row), so any keyboard layout works; the defaults
  are QWERTY-placed. Reserved: Esc, Tab, F2, F9, F11, 9, the Windows keys.
- **6c (ReFury's "Shared buttons").** ReSho 64 has no one-press extras (no step or macro buttons: each control is one
  cabinet button, and a button on two controls presses both on purpose), so there is no clash and no Shared buttons option.

## Coin + Start on the keyboard opens the menu (2026-12-05; TRACKER 6h, as in ReFury)
- For cabinets whose encoders send only the game keys. fe_input.cpp coin_start_chord(), run per player on the
  keyboard keys before the pad bits (pads already have Back + Start): the coin key reaches the game when it is let
  go (3-frame pulse) unless Start came while it was down; Start is kept from the game while the coin key is down;
  both down = bind_take_menu_chord() request, both hidden until both are let go. menu_host_frame opens the menu
  (logs "Coin + Start: menu (game frame N)"). With Game buttons in the menu on, a Start key-down while a coin key
  is held doesn't close the menu (so the chord's own Start can't shut what it just opened).
- Test hook: SAMS64_TEST_HOLD names "k1coin", "k2start" (k + player + control) hold that player's keyboard key
  before the chord check (the plain names still go in after, as a pad would).
- Tested hidden, free play poked off and credits shown: coin alone P1 then P2 (credits 0, 1, 2); P1 coin then
  start and P2 start then coin (menu opened at game frames 1816 / 2011, no credit, no game started, Esc closed it),
  then a lone coin still gave a credit. Not tried on a real keyboard or cabinet.

## 2026-12-21: play from the zips, and Setup's Apps & features tickbox (uncommitted, not released)

- **ROMs stay zipped** (asked on ReSho64 #6): Setup copies the player's `sams64.zip` and `hng64.zip` into the
  install's `roms` folder and writes `roms/zips.txt` (ROM file, zip, its name in the zip). The game unpacks what it
  needs into memory at start (`runtime/romfs.cpp`: its own zip reader and Deflate decoder, no outside library). A
  ROM file on disk is still read from disk (development tree, older installs). Setup only drops the unpacked
  folders after the installed game has started from the zips (120 headless frames); if that fails, or an entry is
  packed with something other than Deflate, it keeps them unpacked as before. Uninstall removes the copies.
- Ported from ReSho 64 2 (same day). Tests (silent): frames 600/1500/2999 byte-identical from zips and from
  unpacked ROMs; start-up 0.76 s from zips against 0.50 s; install 73 MB (was 160 MB); updating an old unpacked
  install leaves only the zips and keeps settings.ini; uninstall removes the folder.
- **Setup tickbox** "Apps & features entry" (ReSho64 #5): ticked by default; unticked = no registry entry
  (`/noregister` starts it unticked); Uninstall.exe is always left in the game folder.
