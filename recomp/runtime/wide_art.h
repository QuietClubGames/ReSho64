// Widescreen replacement art for the game's full-screen 2D pictures (the player's own pictures).
//
// A folder "widescreen_art" next to the exe holds pictures named after the arcade picture they replace:
// <16 hex digits>.png. The name is wide_art_key() of the original 512x448 picture (one tilemap layer by
// itself, or the big front sprites by themselves), so it matches exactly one frame of one animation.
// tools/apply_art.py makes these files from a picture the player has drawn; nothing in this folder is
// ever part of the project or the release.
//
// File format: an RGBA PNG 448 lines high and any width, centred on the screen. The alpha byte says how
// a pixel is drawn: 255 solid, 128 50% blend, 64 added to what is behind, 0 nothing.
#pragma once
#include <stdint.h>

// The key of a picture: pixels in the renderer's "over" format (0xAARRGGBB, A = FF solid, C0 half, 80 add,
// 0 nothing), 512 wide and 448 high, `stride` pixels from one line to the next. The pixels are first turned
// into the bytes tools/extract_art.py saves as PNG (R, G, B, alpha: 255 solid, 128 half, an added pixel's
// brightness) and the key is the CRC-32 of the top half, then of the bottom half.
uint64_t wide_art_key(const uint32_t* px, int stride);

// true once the folder has been found with at least one picture in it.
bool wide_art_active(void);

// The replacement for a key, in the "over" format, or nullptr. *w = its width (its height is 448).
const uint32_t* wide_art_find(uint64_t key, int* w);
