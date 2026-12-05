// Player settings, saved to settings.ini next to the exe. Platform independent.
//
// Adapted from ReLayer (port/ui/settings.h), Copyright (c) 2026 The ReLayer project, MIT License
// (see LICENSE-ReLayer.txt in this folder).
#pragma once

enum { DISPLAY_WINDOW, DISPLAY_BORDERLESS, DISPLAY_EXCLUSIVE };
enum { ASPECT_ARCADE, ASPECT_STRETCH, ASPECT_INTEGER, ASPECT_WIDE };
enum { QUALITY_AUTO, QUALITY_PERFORMANCE, QUALITY_BALANCED, QUALITY_HIGH, QUALITY_ULTRA, QUALITY_EXTREME,
       QUALITY_LOW };   // (Low came later: stored as 6 so older settings.ini files keep their choice; the menu lists it second)
enum { FILTER_SHARP, FILTER_SMOOTH, FILTER_SCANLINES, FILTER_CRT, FILTER_CRT_CURVED };
enum { PACING_ARCADE, PACING_VSYNC };
enum { REGION_JAPAN, REGION_USA, REGION_WORLD, REGION_KOREA, REGION_COUNT };

struct Settings {
    int display_mode;     // DISPLAY_*
    int window_size;      // index into the window sizes (fe_window.cpp)
    int monitor;          // 0 = the monitor the window is on / primary, else 1-based display number
    int aspect;           // ASPECT_*
    int hud_edges;        // widescreen: 1 = the fight display (health bars, boxes) sits at the screen edges, 0 = arcade position
    int wide_2d;          // widescreen: full-screen 2D pictures (flashes, flames, portraits): 0 = 4:3 as the arcade, 1 = stretched, 2 = only their outer parts stretched, 4 = as drawn (video.cpp as_drawn).
                          // This one is for the pictures not in wide_2d_kind (everything else).
    int wide_sides;       // widescreen, screens the game shows 4:3 (title, select...): 0 black sides, 1 the picture blurred
    int wide_2d_kind[7];  // the same (sword clash also 3 = each face moved out to its own edge), per kind of picture (video.cpp WIDE_KIND_*: special move [unused: the game draws those whole], sword clash, round won,
                          // super move, match decided, end-of-match close-up, background change)
    int enhanced;         // 1 = high-resolution renderer (when one is plugged in, see hd_hook.h), 0 = original picture
    int quality;          // QUALITY_* (render scale for the high-resolution renderer; Auto adapts)
    int filter;           // FILTER_*
    int pacing;           // PACING_*: the arcade's 59.43 Hz, or the display's vsync when it runs at ~60 Hz
    int gpu;              // 0 = automatic (most video memory), else 1-based adapter number; changes straight away
    int show_fps;
    int volume;           // 0-100
    int mute;
    int bg_sound;         // 1 = the sound carries on while another window is in front, 0 = quiet then
    int bg_pause;         // 1 = the game stops while another window is in front (not online, not in test runs)
    int menu_style;       // the pause menu: 0 two steps (choose a section, A to go in, B back), 1 quick (LB / RB sections, rows at once), 2 tabs (as quick, with the sections as tabs across the top)
    int menu_mouse;       // 1 = the pointer shows over the open pause menu and works it
    int menu_game_buttons;  // 1 = the open menu also answers to the players' own game controls (stick, A choose, B back, C / D tabs)
    int region;           // REGION_*: which BIOS the board boots with (the game's language); applies after restart
    int online_delay;     // online play: frames between pressing a button and the game seeing it (the host's is used)
    int online_port;      // online play: the UDP port a hosted game listens on
    int save_slot;        // save states: the slot the quick save and quick load use (1-8)
    char online_address[64];   // online play: the address last typed for Join (letters, digits, . : -)
    char audio_device[160];     // Sound output: the device's name as Windows gives it, "" = Automatic (Windows' default)
};

extern Settings g_settings;

void settings_defaults(Settings* s);
int  settings_load(Settings* s, const char* path);     // 0 if the file doesn't exist
int  settings_save(const Settings* s, const char* path);
int  settings_set(Settings* s, const char* key_eq_value);   // "key=value" (command line --set); 0 if unknown
int  settings_quality_scale(int quality);              // render scale for a preset, 0 = auto
const char* settings_region_bios(int region);          // BIOS file name in hng64/
void settings_set_address(Settings* s, const char* text);   // online_address, keeping only what an address can hold
void settings_set_audio_device(Settings* s, const char* name);   // audio_device ("" = Automatic)
