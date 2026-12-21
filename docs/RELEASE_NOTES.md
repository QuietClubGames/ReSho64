# ReSho 64 release notes

## 0.1.7

- **Choose whether Setup adds an Apps & features entry.** Setup has a third tickbox, next to the desktop and
  Start menu shortcuts: untick it and the game isn't listed in Windows' installed programs. `Uninstall.exe` in
  the install folder still removes the game either way. (`Setup.exe /noregister` does the same from a command
  line.)
- **Smaller install: the ROMs stay zipped.** Setup keeps a copy of your `sams64.zip` and `hng64.zip` in the
  game's `roms` folder and the game reads them from there as it starts, instead of unpacking them. The install
  goes from about 160 MB to about 73 MB. Setup tries the game from the zips before it removes anything, and
  keeps the unpacked files if that doesn't work.
- Uninstall also removes the zip copies.

## 0.1.1

- **Almost any controller.** Controllers are now read through SDL2 and the community SDL_GameControllerDB,
  as ReFury does: PlayStation, Switch and 8BitDo pads, Saturn and Mega Drive / Genesis USB pads and adapters
  (the Mayflash Saturn adapter, Retro-Bit Genesis pads...) and arcade sticks, with their buttons in place.
  Setup installs `SDL2.dll` and `gamecontrollerdb.txt` next to the game.
- **Saturn / Mega Drive scheme:** A B C on the bottom row, D on X, coin on L (Mode), L + Start for the menu.
- A controller that isn't in the list still works: it joins at the first press of one of its buttons, and
  its numbered buttons (BTN 1, BTN 2...) can be set on the Controls page.
- **Controls → Swap controllers** swaps player 1 and player 2.
- Not yet tried with a real Saturn or Genesis pad: reports welcome.

## 0.1.0 (first test release)

<p align="center"><img src="https://raw.githubusercontent.com/QuietClubGames/ReSho64/main/docs/images/fight_snow.png" alt="Haohmaru against Nakoruru in the snow, widescreen" width="720"></p>

ReSho 64 is an unofficial PC version of **Samurai Shodown 64** (SNK, 1997, Hyper Neo Geo 64). It does not
include the game: you need your own legally obtained copies of the MAME sets `sams64.zip` and `hng64.zip`.
Setup turns them into a native Windows program on your PC.

**Download:** `ReSho64-Setup.zip` below. Unzip it, run `Setup.exe` and choose your two ROM sets. Setup isn't
code-signed, so Windows may say "Windows protected your PC": choose **More info**, then **Run anyway**.

> [!WARNING]
> **Experimental:** online play has only been tested on one PC through simulated internet connections, never
> between two real PCs. Please report how it works for you.

### What's in it

- **The whole game, running natively:** every playable fighter and stage, the attract demo, the arcade's operator
  menu and its saved settings and records.
- **Widescreen fights:** the 3D arena fills a 16:9 screen. The full-screen artwork (sword clashes, super moves,
  win portraits, flashes) is placed for widescreen too, "as drawn" by default, and the menu's Widescreen page
  shows a preview picture of each choice. Health bars at the arcade's place or the screen edges.
- **Enhanced graphics:** the 3D redrawn at your screen's resolution. F9 switches back to the arcade's picture.
- **Screen filters:** sharp, smooth, scanlines, or the look of an arcade monitor (CRT, flat or curved).
- **A pause menu** (Tab / Esc, or Back + Start): display, widescreen, audio, controls, game, rules, online and
  system pages, over the fighters' illustrations.
- **The arcade's settings:** free play, difficulty, rounds to win, continue, violence level, demo sound, credit
  counter, one coin for versus; and the region (Japan, USA, World or Korea).
- **Controls:** keyboard and Xbox-style controllers for two players, two ready-made layouts, full remapping.
- **Online versus for two PCs**, with rollback.

<p align="center">
<img src="https://raw.githubusercontent.com/QuietClubGames/ReSho64/main/docs/images/fight_ship.png" alt="Ukyo against Galford on the ship" width="350"> <img src="https://raw.githubusercontent.com/QuietClubGames/ReSho64/main/docs/images/super_ink.png" alt="An ink-drawn super move" width="350">
<img src="https://raw.githubusercontent.com/QuietClubGames/ReSho64/main/docs/images/menu_widescreen.png" alt="The Widescreen page" width="350"> <img src="https://raw.githubusercontent.com/QuietClubGames/ReSho64/main/docs/images/fight_sunset.png" alt="Hanzo against Kazuki at sunset" width="350">
</p>

**Arcade 4:3 or widescreen:** the arcade picture is 4:3, and that is how the game starts. For widescreen, open
the menu and set **Display → Picture shape: Widescreen** (with Graphics: Enhanced). The same moment both ways:

<p align="center"><img src="https://raw.githubusercontent.com/QuietClubGames/ReSho64/main/docs/images/compare_43_wide.png" alt="The same moment in arcade 4:3 and in widescreen" width="720"></p>

### The menu

Press **Tab** or **Esc** on the keyboard, or **Back + Start** together on a controller (View + Menu on newer
Xbox pads). The game pauses while it is open. Move with the D-pad, stick or arrow keys; choose with **A** or
**Enter**; go back with **B** or **Esc**; switch pages with **LB / RB** or **Q / E**; close with **Start** or
**Tab**.

### Controls

Insert a coin, then press Start (with **Free play** on, in the menu's Game page, Start alone is enough). The
cabinet has a stick and four buttons: **A** weak slash, **B** strong slash, **C** kick, and **D**, which moves
your fighter around the arena when held with the stick.

| | Controller (Standard) | Keyboard, player 1 | Keyboard, player 2 |
|---|---|---|---|
| Move | D-pad or left stick | Arrow keys | R F D G |
| A weak slash | X | Z | A |
| B strong slash | Y | X | S |
| C kick | A | C | Q |
| D move around | B or RB | V | W |
| Start | Start | 1 | 2 |
| Insert coin | Back | 5 | 6 |
| Menu | Back + Start | Tab or Esc | |

There is also a **Neo Geo pad** layout (A B X Y = A B C D), and every key and button can be changed in the
menu's Controls page. **Alt+Enter** or **F11**: window / full screen. **F9**: enhanced graphics on / off.
**F2**: the arcade's Test button (operator menu).

### Known gaps

- Not yet compared frame by frame with the arcade board.
- Online play is for two players and connects directly: over the internet the host needs UDP port 7600
  forwarded on their router, or both players use a virtual-LAN tool. No lobby or matchmaking.
- The sound chip's echo effect is not reproduced.
- Setup is not code-signed. Windows only.

If something goes wrong, please open an issue and attach `sams64.log` from the install folder (the run before
it is `sams64.old.log`), and `setup.log` if the problem was with installing.

<sub>An unofficial fan project, not affiliated with or endorsed by SNK. Samurai Shodown and Hyper Neo Geo 64
are trademarks of their owners.</sub>
