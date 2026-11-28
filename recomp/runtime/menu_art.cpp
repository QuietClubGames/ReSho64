// Menu art: the fighters' illustrations from the game's character select screen, built at start-up from the
// player's own sprite ROMs. Only the recipe is stored here (where the game's own table is), never any artwork.
//
// How they were found (2026-11-12): SAMS64_SPRITES=<frame> on the select screen shows each big illustration
// as chained sprite blocks of sequential 16x16 tiles, 256 colours, e.g. Haohmaru 16 x 19 tiles from tile
// 0x180E8 with palette bank 0x0B. Those numbers come from a table in the program ROM at 0x3C47E8: 22 entries
// of 8 bytes, { 02, 05, columns - 1, rows - 1, tile (32 bits) }, two per fighter (the Shura and the Rasetsu
// version), fighter by fighter in the select screen's own order. Each fighter's 256 colours are at program
// ROM 0xF84C00 + fighter * 0x400 (found by looking the select screen's palette up in the ROM).
// The table is read from the player's ROM at start-up and checked, so nothing here depends on the tile
// numbers themselves.
#include "menu_art.h"
#include "hw.h"
#include "video.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace {

constexpr uint32_t kTableCartOffset = 0x3C47E8;     // 22 x { 02 05 cols-1 rows-1, tile }
constexpr uint32_t kPaletteCartOffset = 0xF84C00;   // 11 x 256 colours, one set per fighter
constexpr int kFighters = 11, kPictures = kFighters * 2;

// The select screen's order (picture = fighter * 2 + version). The names are the game's own (its list at
// program ROM 0x1DDC90), matched to the pictures by eye.
const char* const kFighterNames[kFighters] = {
    "Haohmaru", "Nakoruru", "Rimururu", "Galford", "Hanzo", "Ukyo", "Genjuro", "Kazuki", "Sogetsu", "Shiki", "Hanma",
};

std::vector<MenuArt> g_art;

// Trim fully transparent borders so the picture fills its frame.
void trim(MenuArt& a) {
    int x0 = a.w, y0 = a.h, x1 = -1, y1 = -1;
    for (int y = 0; y < a.h; y++)
        for (int x = 0; x < a.w; x++)
            if (a.pixels[(size_t)y * a.w + x] >> 24) { x0 = std::min(x0, x); x1 = std::max(x1, x); y0 = std::min(y0, y); y1 = std::max(y1, y); }
    if (x1 < 0) return;
    std::vector<uint32_t> t((size_t)(x1 - x0 + 1) * (y1 - y0 + 1));
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) t[(size_t)(y - y0) * (x1 - x0 + 1) + (x - x0)] = a.pixels[(size_t)y * a.w + x];
    a.pixels.swap(t);
    a.w = x1 - x0 + 1; a.h = y1 - y0 + 1;
}

void save_bmp(const MenuArt& a, const std::string& path) {
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return;
    const uint32_t img = (uint32_t)(a.w * a.h * 4);
    uint8_t h[54] = {'B', 'M'};
    auto put32 = [&](int at, uint32_t v) { for (int i = 0; i < 4; i++) h[at + i] = (uint8_t)(v >> (8 * i)); };
    put32(2, 54 + img); put32(10, 54); put32(14, 40); put32(18, (uint32_t)a.w); put32(22, (uint32_t)-a.h);
    h[26] = 1; h[28] = 32; put32(34, img);
    fwrite(h, 1, 54, f);
    fwrite(a.pixels.data(), 1, img, f);
    fclose(f);
}

// The pause menu's look for a picture: nearly an ink drawing. Most of the colour is taken out and the whole
// is dimmed, so the menu's text reads easily over it and the art sits behind the settings instead of
// competing with them. (The game's own how-to-play demo is drawn the same way.)
void tone_for_menu(MenuArt& a) {
    constexpr float keep_colour = 0.22f, brightness = 0.70f;
    for (uint32_t& p : a.pixels) {
        if (!(p >> 24)) continue;
        const float r = (float)((p >> 16) & 0xFF), g = (float)((p >> 8) & 0xFF), b = (float)(p & 0xFF);
        const float grey = 0.299f * r + 0.587f * g + 0.114f * b;
        auto ch = [&](float c) { return (uint32_t)std::clamp((grey + (c - grey) * keep_colour) * brightness + 0.5f, 0.0f, 255.0f); };
        p = (p & 0xFF000000u) | ch(r) << 16 | ch(g) << 8 | ch(b);
    }
}

// One picture, from the game's own table. False if the table isn't what this was written for.
bool build(int picture, MenuArt& a) {
    const uint32_t head = hw_cart_read32(kTableCartOffset + picture * 8);
    const uint32_t tile = hw_cart_read32(kTableCartOffset + picture * 8 + 4);
    const int cols = (int)((head >> 8) & 0xFF) + 1, rows = (int)(head & 0xFF) + 1;
    if ((head >> 16) != 0x0205 || cols > 32 || rows > 32 || tile >= 0x80000) return false;
    uint32_t pal[256];
    for (int i = 0; i < 256; i++) pal[i] = hw_cart_read32(kPaletteCartOffset + (uint32_t)(picture / 2) * 0x400 + i * 4);

    // A sprite block is at most 16 x 16 tiles, so the game draws a picture as blocks, each a run of
    // sequential tiles: 16 rows at a time, and within those rows 16 columns at a time.
    SpritePiece pieces[8];
    int n = 0;
    uint32_t next = tile;
    for (int y = 0; y < rows; y += 16)
        for (int x = 0; x < cols; x += 16) {
            const int w = std::min(16, cols - x), h = std::min(16, rows - y);
            pieces[n++] = {next, x * 16, y * 16, w, h};
            next += (uint32_t)(w * h * 2);
        }
    char name[64];
    snprintf(name, sizeof name, "%s (%s)", kFighterNames[picture / 2], picture & 1 ? "Rasetsu" : "Shura");
    a.name = name;
    if (!video_build_sprite_picture(pieces, n, pal, a.pixels, a.w, a.h)) return false;
    trim(a);
    return a.w > 0 && a.h > 0;
}

} // namespace

void menu_art_build(void) {
    g_art.clear();
    const char* dump = getenv("SAMS64_DUMP_ART");        // diagnostics: save all 22 as .bmp, in full colour
    for (int i = 0; i < kPictures; i++) {
        MenuArt a;
        if (!build(i, a)) { fprintf(stderr, "[menu art] picture %d: the table entry is not as expected\n", i); continue; }
        if (dump) {
            char name[64];
            snprintf(name, sizeof(name), "/picture_%02d.bmp", i);
            save_bmp(a, std::string(dump) + name);
        }
        tone_for_menu(a);
        g_art.push_back(std::move(a));
    }
    fprintf(stderr, "[menu art] built %zu picture(s) from the sprite ROMs\n", g_art.size());
}

const std::vector<MenuArt>& menu_art_all(void) { return g_art; }
