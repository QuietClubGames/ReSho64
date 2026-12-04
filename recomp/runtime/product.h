// The names this PC version goes by, in one place. tools/install/product.py holds the same names for the
// installer; keep the two in step.
#pragma once

#define GAME_NAME      "Samurai Shodown 64"        // the arcade game: window title, error boxes, file headers
#define GAME_NAME_CAPS "SAMURAI SHODOWN 64"        // the line under the pause menu's title
#define PRODUCT_NAME   "ReSho 64"                  // this PC version (the name its owner chose)
#define ROM_SET        "sams64"                    // the MAME set, and the folder its ROMs sit in under roms/
#define LOG_NAME       "sams64.log"                // next to the exe; the run before is kept as LOG_OLD_NAME
#define LOG_OLD_NAME   "sams64.old.log"

// The pause menu's colours (design A, as the other recomps): the strip down the left, the accent (the chosen
// section's bar, the edges, the values), a darker accent for its gradients, and the ink on the accent.
// ReSho: an ink-black strip and a vermilion accent.
#define MENU_STRIP     0x16131AFFu
#define MENU_ACCENT    0xD23A24FFu
#define MENU_ACCENT2   0x9E2414FFu
#define MENU_INK       0x160806FFu

// The part of the board's 512x448 picture that is shown (Samurai Shodown 64: all of it), and the board's frame
// rate (the HNG64's 59.43 Hz, MAME tcram_w). Named as in ReFury, whose shared code uses them.
#define PICTURE_TOP    0
#define PICTURE_H      448
#define FRAME_HZ       59.430077
#define FRAME_HZ_TEXT  "59.43"
