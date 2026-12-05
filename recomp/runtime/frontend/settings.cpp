// Player settings (settings.ini).
//
// Adapted from ReLayer (port/ui/settings.c), Copyright (c) 2026 The ReLayer project, MIT License
// (see LICENSE-ReLayer.txt in this folder).
#include "../product.h"
#include "settings.h"
#include <cstddef>
#include <cstdio>
#include <cstring>

Settings g_settings;

void settings_defaults(Settings* s) {
    memset(s, 0, sizeof *s);
    s->window_size = 2;            // 1195x896: two screen lines per arcade line
    s->enhanced = 1;
    s->wide_2d = 4;                // widescreen pictures: As drawn (the game's own art, placed, nothing drawn in)
    for (int& k : s->wide_2d_kind) k = 4;
    s->wide_2d_kind[4] = 1;        // match decided (the red screen): stretched, the user's choice
    s->wide_2d_kind[5] = 1;        // end-of-match close-up: stretched, the user's choice
    s->wide_2d_kind[1] = 3;        // sword clash: each face moved out to its own edge, the middle left clear
    s->hud_edges = 1;              // widescreen: health bars out at the screen edges
    s->volume = 100;
    s->bg_sound = 1;               // as before: the sound carries on behind other windows
    s->bg_pause = 0;               // off: the owner does not want the game stopping by itself (System page to turn on)
    s->region = REGION_USA;        // English by default; Japanese stays selectable
    s->menu_game_buttons = 1;      // the owner's promise on ReSho64 issue #3 (arcade cabinets)
    s->menu_style = 2;             // Tabs: the owner's choice (2026-12-04)
    s->save_slot = 1;
    s->online_delay = 2;
    s->online_port = 7600;
}

int settings_quality_scale(int q) {
    static const int k[] = {0, 2, 3, 4, 6, 8, 1};
    return q >= 0 && q < 7 ? k[q] : 0;
}

const char* settings_region_bios(int region) {
    switch (region) {
    case REGION_JAPAN: return "brom1.bin";
    case REGION_WORLD: return "bios_export.bin";
    case REGION_KOREA: return "bios_korea.bin";
    default: return "bios_us.bin";
    }
}

static const struct { const char* key; size_t ofs; int lo, hi; } k_fields[] = {
    {"display_mode", offsetof(Settings, display_mode), 0, 2},
    {"window_size", offsetof(Settings, window_size), 0, 5},
    {"monitor", offsetof(Settings, monitor), 0, 16},
    {"picture_shape", offsetof(Settings, aspect), 0, 3},
    {"widescreen_hud_edges", offsetof(Settings, hud_edges), 0, 1},
    {"widescreen_2d", offsetof(Settings, wide_2d), 0, 4},
    {"widescreen_sides_outside_fights", offsetof(Settings, wide_sides), 0, 1},
    {"widescreen_2d_sword_clash", offsetof(Settings, wide_2d_kind) + 1 * sizeof(int), 0, 3},
    {"widescreen_2d_round_won", offsetof(Settings, wide_2d_kind) + 2 * sizeof(int), 0, 4},
    {"widescreen_2d_super_move", offsetof(Settings, wide_2d_kind) + 3 * sizeof(int), 0, 4},
    {"widescreen_2d_match_decided", offsetof(Settings, wide_2d_kind) + 4 * sizeof(int), 0, 4},
    {"widescreen_2d_end_of_match", offsetof(Settings, wide_2d_kind) + 5 * sizeof(int), 0, 4},
    {"widescreen_2d_background_change", offsetof(Settings, wide_2d_kind) + 6 * sizeof(int), 0, 4},
    {"enhanced_graphics", offsetof(Settings, enhanced), 0, 1},
    {"quality", offsetof(Settings, quality), 0, 6},
    {"screen_filter", offsetof(Settings, filter), 0, 4},
    {"frame_pacing", offsetof(Settings, pacing), 0, 1},
    {"graphics_card", offsetof(Settings, gpu), 0, 16},
    {"show_fps", offsetof(Settings, show_fps), 0, 1},
    {"volume", offsetof(Settings, volume), 0, 100},
    {"mute", offsetof(Settings, mute), 0, 1},
    {"sound_in_background", offsetof(Settings, bg_sound), 0, 1},
    {"pause_in_background", offsetof(Settings, bg_pause), 0, 1},
    {"region", offsetof(Settings, region), 0, REGION_COUNT - 1},
    // (renamed from "menu_style" when Tabs became the default: an old install's saved Two steps is passed over once)
    {"pause_menu_style", offsetof(Settings, menu_style), 0, 2},
    {"menu_mouse", offsetof(Settings, menu_mouse), 0, 1},
    {"menu_game_buttons", offsetof(Settings, menu_game_buttons), 0, 1},
    {"save_slot", offsetof(Settings, save_slot), 1, 8},
    {"online_delay", offsetof(Settings, online_delay), 0, 6},
    {"online_port", offsetof(Settings, online_port), 1024, 65535},
};

// The one setting that is text: an address for online play. Only the characters an address can have are kept.
static void set_address(Settings* s, const char* v) {
    size_t n = 0;
    for (; *v && n + 1 < sizeof s->online_address; v++) {
        const char c = *v;
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == ':' || c == '-') s->online_address[n++] = c;
        else if (c >= 'A' && c <= 'Z') s->online_address[n++] = (char)(c + 32);
    }
    s->online_address[n] = 0;
}
void settings_set_address(Settings* s, const char* v) { set_address(s, v); }

// Sound output: a device name (spaces and all; control characters and the line's end left out).
void settings_set_audio_device(Settings* s, const char* v) {
    size_t n = 0;
    for (; *v && *v != '\r' && *v != '\n' && n + 1 < sizeof s->audio_device; v++)
        if ((unsigned char)*v >= 32) s->audio_device[n++] = *v;
    while (n && s->audio_device[n - 1] == ' ') n--;
    s->audio_device[n] = 0;
}

static int set_field(Settings* s, const char* key, int v) {
    for (auto& f : k_fields)
        if (!strcmp(key, f.key)) {
            if (v < f.lo) v = f.lo;
            if (v > f.hi) v = f.hi;
            *(int*)((char*)s + f.ofs) = v;
            return 1;
        }
    return 0;
}

int settings_set(Settings* s, const char* kv) {
    char key[64];
    int v;
    char text[128];
    if (sscanf(kv, " %63[^= ] = %127s", key, text) == 2 && !strcmp(key, "online_address")) { set_address(s, text); return 1; }
    if (sscanf(kv, " %63[^= ] =", key) == 1 && !strcmp(key, "sound_output")) {
        const char* v = strchr(kv, '=') + 1;
        while (*v == ' ') v++;
        settings_set_audio_device(s, v);
        return 1;
    }
    if (sscanf(kv, " %63[^= ] = %d", key, &v) != 2) return 0;
    return set_field(s, key, v);
}

int settings_load(Settings* s, const char* path) {
    FILE* f = fopen(path, "r");
    if (!f) return 0;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        if (line[0] == '#') continue;
        settings_set(s, line);
    }
    fclose(f);
    return 1;
}

int settings_save(const Settings* s, const char* path) {
    FILE* f = fopen(path, "w");
    if (!f) return 0;
    fprintf(f, "# " GAME_NAME " settings (written by the in-game menu: Tab / Esc, or Back + Start on a pad)\n"
               "# region: 0 Japan (Japanese), 1 USA (English), 2 World (English)\n");
    for (auto& k : k_fields) fprintf(f, "%s = %d\n", k.key, *(const int*)((const char*)s + k.ofs));
    if (s->online_address[0]) fprintf(f, "online_address = %s\n", s->online_address);
    if (s->audio_device[0]) fprintf(f, "sound_output = %s\n", s->audio_device);
    fclose(f);
    return 1;
}
