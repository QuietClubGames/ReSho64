// Shared between the front-end files (window, Direct3D 11 presenter, overlay renderer, menu host, input).
//
// Parts adapted from ReLayer (port/pc/d3d11_internal.h, d3d11_present.h, video.h, menu_host.h),
// Copyright (c) 2026 The ReLayer project, MIT License (see LICENSE-ReLayer.txt in this folder).
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <stdint.h>
#include <string>
#include "../product.h"     // PICTURE_H

typedef HRESULT(WINAPI* D3DCompileFn)(LPCVOID, SIZE_T, LPCSTR, const void*, void*, LPCSTR, LPCSTR, UINT, UINT,
                                      ID3DBlob**, ID3DBlob**);

void fe_log(const char* fmt, ...);
std::string fe_path(const char* name);          // a file next to the exe

// ---- Direct3D 11 presenter (fe_d3d11.cpp) ----
int  d3d_init(HWND hwnd, int refresh_hz, int gpu);   // gpu: 0 automatic, else 1-based adapter. 0 = failed (use GDI)
void d3d_shutdown(void);
int  d3d_set_exclusive(int on, HMONITOR monitor);    // exclusive full screen on that monitor; 0 if refused
int  d3d_gpu_count(void);
const char* d3d_gpu_name(int index);
int  d3d_present(const uint32_t* rgb, int w, int h); // 0 on failure (caller restarts Direct3D or falls back to GDI)
void d3d_set_sync(int interval);                     // 0 = don't wait for the display, k = every k-th refresh
int  d3d_vsync(void);                                // 1 if d3d_present() waits for the display
void d3d_request_backbuffer_save(const char* path);
ID3D11Device*        d3d_dev(void);
ID3D11DeviceContext* d3d_ctx(void);
D3DCompileFn         d3d_compiler(void);

extern float g_blit_dim, g_blit_blur, g_blit_scan;   // backdrop behind the menu, scanline strength
extern int g_blit_smooth;                            // bilinear instead of sharp pixels
extern int g_blit_crt;                               // CRT filter: 0 off, 1 flat, 2 curved (fe_d3d11.cpp's shader)
extern int g_aspect_mode;                            // ASPECT_*

// Where the picture goes inside a cw x ch client area: the arcade monitor is 4:3, so keep that shape and
// leave black bars on the sides (or top/bottom) instead of stretching.
static inline void picture_rect(int cw, int ch, int* x, int* y, int* w, int* h) {
    if (g_aspect_mode == 1) { *x = 0; *y = 0; *w = cw; *h = ch; return; }      // stretch to fill
    if (cw * 3 >= ch * 4) { *h = ch; *w = ch * 4 / 3; }
    else { *w = cw; *h = cw * 3 / 4; }
    if (g_aspect_mode == 2 && *h >= PICTURE_H) {     // 4:3 at a whole-number multiple of the picture's lines
        *h = (*h / PICTURE_H) * PICTURE_H;
        *w = *h * 4 / 3;
    }
    *x = (cw - *w) / 2;
    *y = (ch - *h) / 2;
}

// Widescreen (ASPECT_WIDE): the area handed to the high-resolution renderer. As tall as the 4:3 picture and
// as wide as the window allows, up to 21:9. (picture_rect() still gives the 4:3 area for everything else.)
static inline void picture_rect_wide(int cw, int ch, int* x, int* y, int* w, int* h) {
    picture_rect(cw, ch, x, y, w, h);
    int ww = *h * 64 / 27;                           // 21:9
    if (ww > cw) ww = cw;
    if (ww > *w) { *w = ww; *x = (cw - ww) / 2; }
}

// ---- overlay renderer (fe_ui_d3d11.cpp) ----
void ui_d3d_render(int w, int h);
// The filter preview card (uip_preview): the size in pixels the menu drew it at last frame (0 x 0 when it
// didn't), and the picture made for it (fe_d3d11.cpp, before the overlay is drawn).
void ui_d3d_preview_size(int* w, int* h);
ID3D11ShaderResourceView* d3d_preview_srv(void);
void ui_d3d_release(void);
int  ui_d3d_failed(void);
extern float g_ui_fps;

// ---- window (fe_window.cpp) ----
void video_apply_display(int mode, int window_size, int monitor);   // DISPLAY_*
void video_window_size(int index, int* w, int* h);                 // client size of a window-size choice, for the picture shape in use
int  video_monitor_count(void);
const char* video_monitor_name(int index);
bool video_pop_mouse(int* ev, float* x, float* y);   // next queued mouse event over the menu (ui.h UI_MOUSE_*)
void video_pointer_refresh(void);   // show or hide the pointer when the menu's need for it changes
int  video_pop_key(void);              // next queued key press: VK code, | KEY_REPEAT for auto-repeat; 0 if none
int  video_menu_drawable(void);        // 0: no Direct3D, the menu can't be shown
void video_set_pacing(int pacing);     // PACING_*
bool video_focused(void);
#define KEY_REPEAT 0x10000

// ---- controls (fe_input.cpp) ----
// A player's controls, as on the cabinet: the stick's four directions, the buttons A B C D, Start, coin.
enum { FB_UP, FB_DOWN, FB_LEFT, FB_RIGHT, FB_B1, FB_B2, FB_B3, FB_B4, FB_START, FB_COIN, FB_COUNT };
// Controller inputs a control can take: an Xbox-style (XInput) controller's buttons, then buttons 1-32 of
// any other game controller (DirectInput: USB pads and adapters, arcade sticks). A hat switch on those
// counts as the D-pad. Sets of them are uint64_t masks of SRC_BIT()s.
enum { SRC_NONE = 0, SRC_DUP, SRC_DDOWN, SRC_DLEFT, SRC_DRIGHT, SRC_START, SRC_BACK, SRC_LS, SRC_RS,
       SRC_LB, SRC_RB, SRC_A, SRC_B, SRC_X, SRC_Y, SRC_LT, SRC_RT, SRC_J1, SRC_COUNT = SRC_J1 + 32 };
#define SRC_BIT(s) ((uint64_t)1 << (s))
#define SRC_J(n) SRC_BIT(SRC_J1 + (n) - 1)       // button n (1-32) of a DirectInput controller
void pad_init(void);
void pad_poll(void);                       // once per displayed frame
void pad_devices_changed(void);            // Windows says a device came or went (WM_DEVICECHANGE)
int  pad_player_connected(int player);
const char* pad_player_name(int player);   // the controller's name, NULL when none
uint64_t pad_held_all(void);               // SRC_* bits held on any connected pad
int  pad_stick_dir(void);                  // left stick on any pad: bit0 up, 1 down, 2 left, 3 right
uint64_t bind_menu_start_bits(void);       // the controller buttons on either player's Start / coin: held
uint64_t bind_menu_coin_bits(void);        //   together, they open the menu (like Back + Start)
bool bind_take_menu_chord(void);           // Coin + Start was pressed on the keyboard: open the menu
bool bind_key_coin_held(void);             // a player's coin key is down (its Start is then the chord's)
// System > Game buttons in the menu: which of the game's controls (FB_*) a key is on for either player (-1: none),
// and the FB_* bits the players hold on their controllers' buttons that have no menu job of their own (*numbered:
// the numbered buttons that are on a game control, which then lose their fixed menu job)
int  bind_key_game_control(int vk);
unsigned bind_pad_game_controls(uint64_t* numbered);
int  bind_swap(void);                      // 1: the first controller is player 2, the second player 1
void bind_set_swap(int on);
// remappable actions: player * 16 + FB_*
const char* bind_pad_name(int action);     // the first controller button on it
int  bind_pad_count(int action);           // how many controller buttons it has
const char* bind_pad_at(int action, int i);
const char* bind_key_name(int action);
int  bind_toggle_pad(int action, int src); // 1 added, 0 taken off, -1 no room for another
void bind_set_pad(int action, int src);    // just this button (replaces the ones it had)
void bind_clear_pad(int action);
int  bind_set_key(int action, int vk);     // 0 if that key can't be used
int  bind_stick(int index);                // index = player * 2 + (0 left, 1 right): 0 the arcade stick, 1 off
void bind_set_stick(int index, int v);
int  bind_scheme(int player);              // 0 Standard, 1 Neo Geo pad, 2 Saturn / Mega Drive, 3 Custom
void bind_set_scheme(int player, int v);
void bind_defaults(void);
int  bind_deadzone_percent(void);
void bind_set_deadzone_percent(int p);
void bind_save(void);
const char* pad_src_name(int src);
bool keys_bound_held(void);                // any key a player uses is held (for the after-menu block)
// The save state buttons, remappable too (Controls > Show: Save states). Action numbers SS_ACTION + SS_*; each has
// one key and, on the controller, a button on its own or held button + button (hold = SRC_NONE: on its own).
enum { SS_SAVE, SS_LOAD, SS_PREV, SS_NEXT, SS_UNDO, SS_PAGE, SS_COUNT };
enum { SS_ACTION = 32 };                   // (after the two players' 0-31)
int  bind_ss_key(int ss);                  // VK code, 0 none
void bind_ss_pad(int ss, int* hold, int* btn);
const char* bind_ss_text(int ss, int pad); // "VIEW + RB" / "F5" (for hints), "" if nothing
int  bind_set_ss_pad(int ss, int hold, int btn);   // returns a warning bit set: 1 the game also uses btn, 2 the game uses hold
int  bind_ss_hold(void);                   // the hold button most save state buttons use: SRC_*
void bind_set_ss_hold(int src);            // every save state button that has a hold button gets this one

// ---- menu host (fe_menu_host.cpp) ----
void menu_host_init(void);
void menu_host_frame(float dt);            // once per displayed frame (also while paused)
int  menu_host_input_blocked(void);        // 1 while the game must not see controller input
void menu_host_apply(void);
int  menu_host_capturing(void);
void menu_host_cancel_capture(void);
extern int g_test_pulse;                   // frames left of a simulated operator Test-button press
extern bool g_no_save;                     // tests: don't write settings.ini / controls.ini

// ---- save states for the player (fe_slots.cpp) ----
enum { NUM_SLOTS = 8 };
void slots_init(void);
void slots_frame(void);                     // once per displayed frame: what the last save or load did
bool slots_picture_wanted(void);            // the presenter hands the next frame drawn to slots_take_picture
void slots_take_picture(const uint8_t* bgra, int pitch, int w, int h, float aspect);
int  slots_allowed(void);                   // not during online play
int  slots_selected(void);                  // the quick slot, 1-8
void slots_step(int dir);                   // the next or previous slot becomes the quick slot
void slots_quick_save(void);
void slots_quick_load(void);
void slots_undo(void);
int  slot_state(int n);                     // SAVEFILE_* (savefile.h)
const char* slot_when(int n);
int  slot_has_picture(int n);
void slot_save(int n);
void slot_load(int n);
void slot_delete(int n);
void fe_settings_changed(void);             // apply g_settings and save them (fe_menu_host.cpp)
void fe_hold_paused(void);                  // the menu's pause loop, until it closes or asks for a save or load
