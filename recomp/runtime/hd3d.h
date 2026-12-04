// High-resolution 3D: the triangles the 3D hardware drew this frame, recorded by video3d.cpp
// in full precision so hd3d.cpp can redraw them on the GPU at any resolution.
#pragma once
#include <stddef.h>
#include <stdint.h>

struct HdVert {
    float x, y;     // window position in the 512x512 3D buffer (fractional, as MAME computes it);
                    // x can lie outside 0..512: polygons are kept for a view up to 4x wider (widescreen)
    float z;        // depth 0..1 (MAME window z; smaller = nearer, depth test is "less")
    float w;        // clip-space w (> 0 after clipping), for perspective-correct interpolation
    float s, t;     // texture coordinates (0..1 per 1024 texels, before scroll/page math)
    float light;    // lighting value 0..255 (selects one of 16 brightness palettes: light / 16)
};

struct HdTri {
    HdVert v[3];
    uint8_t flat;          // 1 = flat shaded (no texture, no light): colour = palOffset + colorIndex
    uint8_t tex4bpp, texIndex, blend;
    uint8_t lit;           // 1 = lit by the scene's light (the fighters); the stage isn't (see fill_crack, hd3d.cpp)
    uint8_t cracked;       // a piece of a floor with a crack (kCrackedFloors, video3d.cpp: carried on over it)
    uint8_t floor;         // lies flat in the world (a floor)
    uint32_t model;        // the model (display list) it came from
    uint8_t ext;           // 1 = a stage polygon carried on past its edges (v[] then holds x*w, y*w, z*w, w): see extend_stage
    float smin, smax, tmin, tmax;   // the polygon's texture coordinates span (ext: mirrored beyond it)
    uint16_t texPageSmall, colorIndex;
    uint32_t palOffset;
    uint16_t texscrollx, texscrolly, tex_mask_x, tex_mask_y;
    int16_t clip_l, clip_t, clip_r, clip_b;   // inclusive scissor in buffer pixels (MAME cliprect)
};

// Copy the triangles drawn since the 3D buffer was last cleared (= this frame's 3D picture)
// for display. Called when a frame is finished, before the vblank clear.
void video3d_hd_snapshot(void);
bool hd3d_drew_last_frame(void);
// Whether the 3D is also drawn the old way (into the buffer the normal picture is made from); video.cpp decides.
void video3d_set_software(bool on);
bool video3d_software(void);   // the high-resolution renderer drew the last frame shown
// Triangles drawn since the last 3D clear (diagnostics).
void video3d_live_tri_count(size_t* n);
// The last snapshot, in draw order. Stays valid while the game is paused.
const HdTri* video3d_hd_tris(size_t* count);
// The 3D texture ROM (16 pages of 1024x1024 bytes) for uploading to the GPU.
const uint8_t* video3d_texture_rom(size_t* size);
