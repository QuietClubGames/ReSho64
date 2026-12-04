// Direct3D 11 backend for the overlay UI (ui.h): rounded rectangles drawn as signed-distance shapes in the
// pixel shader (crisp at any size, soft shadows for free) and text from a glyph atlas rasterised with GDI at
// the exact pixel size of the current window, so it is always sharp.
//
// Adapted from ReLayer (port/pc/ui_d3d11.c), Copyright (c) 2026 The ReLayer project, MIT License
// (see LICENSE-ReLayer.txt in this folder). Converted to C++; the menu art is looked for next to the exe.
#include "fe_internal.h"
#include "ui.h"
#include <wincodec.h>
#include "../menu_art.h"
#include <algorithm>
#include <random>
#include <vector>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>

struct UVtx {
    float x, y;          // pixels
    float u, v;
    uint32_t col;        // RGBA8
    float lx, ly;        // position relative to the rectangle centre, pixels
    float hx, hy;        // half size
    float radius, border, feather, mode;   // mode 0 = shape, 1 = text, 2 = art, 3 = save picture,
                                           // 4 = art in two colours, cut off outside a slanted shape,
                                           // 5 = a widescreen preview, 6 = the filter preview card (slanted)
    uint32_t bcol;
};

template <class T> static void rel(T*& p) { if (p) { p->Release(); p = nullptr; } }

// ---------------------------------------------------------------- fonts
struct Glyph { float u0, v0, u1, v1, w, h, xoff, adv; };
struct Font { Glyph g[128 + 32]; float line_h, ascent; int extra_cp[32]; int nextra; };

static const int k_extra[] = {0x00D7, 0x203A, 0x2039, 0x2022, 0x25CF, 0x2014, 0x00B7, 0x2026, 0x2190, 0x2192,
                              0x2191, 0x2193, 0x2713,
                              // the menu's section symbols (UI_FONT_ICON): play, slots, picture, note, cross, star,
                              // arrows both ways, power
                              0x25B6, 0x25E7, 0x25A3, 0x266A, 0x271A, 0x2605, 0x21C4, 0x23FB};
static Font g_fonts[UI_FONT_COUNT];
static float g_font_scale;               // pixels per virtual unit the atlas was built for
static ID3D11Texture2D* atlas_tex;
static ID3D11ShaderResourceView* atlas_srv;

struct FontSpec { const char *face, *fallback; int weight; float size; int italic = 0; };
static const FontSpec k_font_spec[UI_FONT_COUNT] = {
    {"Segoe UI Semibold", "Segoe UI", FW_SEMIBOLD, 25},          // UI_FONT_BODY
    {"Segoe UI", "Segoe UI", FW_NORMAL, 23},                     // UI_FONT_VALUE
    {"Segoe UI Semibold", "Segoe UI", FW_SEMIBOLD, 19},          // UI_FONT_SMALL
    {"Bahnschrift SemiBold", "Segoe UI Semibold", FW_SEMIBOLD, 25},   // UI_FONT_HEAD
    {"Bahnschrift Bold", "Segoe UI Black", FW_BOLD, 50},         // UI_FONT_TITLE
    {"Bahnschrift Bold", "Segoe UI Black", FW_BOLD, 38, 1},      // UI_FONT_CAT
    {"Bahnschrift Bold", "Segoe UI Black", FW_BOLD, 96, 1},      // UI_FONT_HUGE
    {"Segoe UI Symbol", "Segoe UI", FW_NORMAL, 28},              // UI_FONT_ICON
    {"HGGyoshotai", "Yu Gothic UI", FW_BOLD, 100, 1},             // UI_FONT_JP (k_jp_faces)
};
// UI_FONT_JP: the first of these the PC has with the characters (brush, then Mincho, then Gothic: every
// Windows 10 / 11 has Yu Gothic UI). It holds only the title's characters.
static const char* const k_jp_faces[] = {"HGGyoshotai", "HGPGyoshotai", "HGSeikaishotaiPRO", "HGKyokashotai",
                                         "Yu Mincho", "MS Mincho", "Yu Gothic UI", "Yu Gothic", "MS Gothic", "Meiryo"};
static const int k_jp[] = {0x4E00, 0x6642, 0x505C, 0x6B62};
static int g_has_jp;
int uip_has_jp(void) { return g_has_jp; }

static Glyph* glyph_for(Font* f, int cp) {
    if (cp >= 32 && cp < 127) return &f->g[cp];
    for (int i = 0; i < f->nextra; i++) if (f->extra_cp[i] == cp) return &f->g[128 + i];
    return &f->g[(int)'?'];
}

static int build_atlas(float scale) {
    const int AW = 2048, AH = 2048;
    uint8_t* pix = (uint8_t*)calloc((size_t)AW * AH, 1);
    HDC dc = CreateCompatibleDC(nullptr);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = 256; bi.bmiHeader.biHeight = -256; bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ oldbmp = SelectObject(dc, bmp);
    SetTextColor(dc, RGB(255, 255, 255));
    SetBkColor(dc, RGB(0, 0, 0));
    SetBkMode(dc, OPAQUE);
    int pen_x = 1, pen_y = 1, row_h = 0;
    const int nextra = (int)(sizeof k_extra / sizeof k_extra[0]);
    for (int fi = 0; fi < UI_FONT_COUNT; fi++) {
        Font* f = &g_fonts[fi];
        memset(f, 0, sizeof *f);
        int px = (int)lroundf(k_font_spec[fi].size * scale);
        if (px < 8) px = 8;
        const DWORD it = (DWORD)k_font_spec[fi].italic;
        HFONT font = CreateFontA(-px, 0, 0, 0, k_font_spec[fi].weight, it, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS,
                                 CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, k_font_spec[fi].face);
        HGDIOBJ oldf = SelectObject(dc, font);
        char got[64] = {0};
        GetTextFaceA(dc, sizeof got, got);
        if (fi == UI_FONT_JP) {                                  // the first face with all the title's characters
            g_has_jp = 0;
            for (const char* face : k_jp_faces) {
                SelectObject(dc, oldf);
                DeleteObject(font);
                font = CreateFontA(-px, 0, 0, 0, k_font_spec[fi].weight, it, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS,
                                   CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, face);
                oldf = SelectObject(dc, font);
                WCHAR w[4] = {(WCHAR)k_jp[0], (WCHAR)k_jp[1], (WCHAR)k_jp[2], (WCHAR)k_jp[3]};
                WORD idx[4];
                if (GetGlyphIndicesW(dc, w, 4, idx, GGI_MARK_NONEXISTING_GLYPHS) == 4 &&
                    idx[0] != 0xFFFF && idx[1] != 0xFFFF && idx[2] != 0xFFFF && idx[3] != 0xFFFF) { g_has_jp = 1; break; }
            }
        } else if (_stricmp(got, k_font_spec[fi].face) != 0) {   // not installed: fall back
            SelectObject(dc, oldf);
            DeleteObject(font);
            font = CreateFontA(-px, 0, 0, 0, k_font_spec[fi].weight, it, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS,
                               CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, k_font_spec[fi].fallback);
            oldf = SelectObject(dc, font);
        }
        TEXTMETRICA tm;
        GetTextMetricsA(dc, &tm);
        f->line_h = (float)tm.tmHeight;
        f->ascent = (float)tm.tmAscent;
        const int* extra = fi == UI_FONT_JP ? k_jp : k_extra;
        f->nextra = fi == UI_FONT_JP ? 4 : nextra;
        for (int i = 0; i < f->nextra; i++) f->extra_cp[i] = extra[i];
        int total = 95 + f->nextra;
        for (int gi = 0; gi < total; gi++) {
            int cp = gi < 95 ? 32 + gi : extra[gi - 95];
            Glyph* g = gi < 95 ? &f->g[cp] : &f->g[128 + (gi - 95)];
            WCHAR wc = (WCHAR)cp;
            ABC abc;
            if (!GetCharABCWidthsW(dc, (UINT)cp, (UINT)cp, &abc)) { SIZE sz; GetTextExtentPoint32W(dc, &wc, 1, &sz); abc.abcA = 0; abc.abcB = (UINT)sz.cx; abc.abcC = 0; }
            int pad = 2, left = abc.abcA < 0 ? -abc.abcA : 0;
            int cw = left + (int)abc.abcB + (abc.abcA > 0 ? abc.abcA : 0) + 2 * pad + (it ? tm.tmHeight / 5 : 0), ch = tm.tmHeight;
            if (cw > 250) cw = 250;
            memset(bits, 0, 256 * 256 * 4);
            TextOutW(dc, pad + left, 0, &wc, 1);
            GdiFlush();
            if (pen_x + cw >= AW) { pen_x = 1; pen_y += row_h + 1; row_h = 0; }
            if (pen_y + ch >= AH) break;
            for (int y = 0; y < ch && y < 256; y++)
                for (int x = 0; x < cw; x++)
                    pix[(size_t)(pen_y + y) * AW + pen_x + x] = ((uint8_t*)bits)[(y * 256 + x) * 4 + 1];
            g->u0 = (float)pen_x / AW; g->v0 = (float)pen_y / AH;
            g->u1 = (float)(pen_x + cw) / AW; g->v1 = (float)(pen_y + ch) / AH;
            g->w = (float)cw; g->h = (float)ch;
            g->xoff = (float)(-pad - left);
            g->adv = (float)(abc.abcA + (int)abc.abcB + abc.abcC);
            pen_x += cw + 1;
            if (ch > row_h) row_h = ch;
        }
        SelectObject(dc, oldf);
        DeleteObject(font);
    }
    SelectObject(dc, oldbmp);
    DeleteObject(bmp);
    DeleteDC(dc);

    rel(atlas_srv);
    rel(atlas_tex);
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = AW; td.Height = AH; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_R8_UNORM;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd = {pix, AW, 0};
    HRESULT hr = d3d_dev()->CreateTexture2D(&td, &sd, &atlas_tex);
    free(pix);
    if (FAILED(hr)) return 0;
    d3d_dev()->CreateShaderResourceView(atlas_tex, nullptr, &atlas_srv);
    g_font_scale = scale;
    return atlas_srv != nullptr;
}

// ---------------------------------------------------------------- draw list
static UVtx* uv_list;
static int uv_n, uv_cap;
static float g_scale, g_ox, g_oy;        // virtual -> pixels

static UVtx* push(int n) {
    if (uv_n + n > uv_cap) { uv_cap = (uv_n + n) * 2; uv_list = (UVtx*)realloc(uv_list, sizeof(UVtx) * (size_t)uv_cap); }
    UVtx* v = &uv_list[uv_n];
    uv_n += n;
    return v;
}

static uint32_t rgba_to_abgr(uint32_t c) {     // 0xRRGGBBAA -> bytes R,G,B,A in memory (R8G8B8A8)
    return ((c >> 24) & 0xFF) | (((c >> 16) & 0xFF) << 8) | (((c >> 8) & 0xFF) << 16) | ((c & 0xFF) << 24);
}

static const int k_quad[6][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 0}, {1, 1}, {0, 1}};

void uip_rect(float x, float y, float w, float h, float radius, uint32_t top, uint32_t bottom,
              float border, uint32_t border_col, float feather) {
    if (w <= 0 || h <= 0) return;
    float s = g_scale;
    float X = g_ox + x * s, Y = g_oy + y * s, Wp = w * s, Hp = h * s;
    float R = radius * s, B = border * s, F = feather * s;
    if (R > Wp / 2) R = Wp / 2;
    if (R > Hp / 2) R = Hp / 2;
    float grow = F + 1.5f;
    float cx = X + Wp / 2, cy = Y + Hp / 2;
    float xs[2] = {X - grow, X + Wp + grow}, ys[2] = {Y - grow, Y + Hp + grow};
    uint32_t ct = rgba_to_abgr(top), cb = rgba_to_abgr(bottom), bc = rgba_to_abgr(border_col);
    UVtx* v = push(6);
    for (int k = 0; k < 6; k++) {
        UVtx* q = &v[k];
        q->x = xs[k_quad[k][0]]; q->y = ys[k_quad[k][1]];
        q->u = q->v = 0;
        q->col = k_quad[k][1] ? cb : ct;
        q->lx = q->x - cx; q->ly = q->y - cy;
        q->hx = Wp / 2; q->hy = Hp / 2;
        q->radius = R; q->border = B; q->feather = F; q->mode = 0;
        q->bcol = bc;
    }
}

// A parallelogram: the shape's distance is measured in "unslanted" coordinates (x moved back by the slant at
// that height), which are still linear across the quad, so the shader needs nothing new.
void uip_skew(float x, float y, float w, float h, float skew, uint32_t top, uint32_t bottom, float border,
              uint32_t border_col, float feather) {
    if (w <= 0 || h <= 0) return;
    const float s = g_scale;
    const float X = g_ox + x * s, Y = g_oy + y * s, Wp = w * s, Hp = h * s, B = border * s, F = feather * s;
    const float k = skew / h;                          // x moved right per unit up
    const float grow = F + 1.5f, cx = X + Wp / 2, cy = Y + Hp / 2;
    const float ys[2] = {Y - grow, Y + Hp + grow};
    const uint32_t ct = rgba_to_abgr(top), cb = rgba_to_abgr(bottom), bc = rgba_to_abgr(border_col);
    UVtx* v = push(6);
    for (int n = 0; n < 6; n++) {
        UVtx* q = &v[n];
        const int xi = k_quad[n][0], yi = k_quad[n][1];
        q->y = ys[yi];
        const float shift = k * (cy - q->y);           // this height's slant
        q->x = (xi ? X + Wp + grow * 1.5f : X - grow * 1.5f) + shift;
        q->u = q->v = 0;
        q->col = yi ? cb : ct;
        q->lx = q->x - shift - cx; q->ly = q->y - cy;
        q->hx = Wp / 2; q->hy = Hp / 2;
        q->radius = 0; q->border = B; q->feather = F; q->mode = 0;
        q->bcol = bc;
    }
}

static void rect_common(float x, float y, float w, float h, float radius, uint32_t c00, uint32_t c10,
                        uint32_t c01, uint32_t c11, float mode, float u0, float v0, float u1, float v1) {
    float s = g_scale;
    float X = g_ox + x * s, Y = g_oy + y * s, Wp = w * s, Hp = h * s, R = radius * s;
    if (R > Wp / 2) R = Wp / 2;
    if (R > Hp / 2) R = Hp / 2;
    float cx = X + Wp / 2, cy = Y + Hp / 2;
    float xs[2] = {X - 1.5f, X + Wp + 1.5f}, ys[2] = {Y - 1.5f, Y + Hp + 1.5f};
    float us[2] = {u0, u1}, vs[2] = {v0, v1};
    uint32_t cols[2][2] = {{rgba_to_abgr(c00), rgba_to_abgr(c01)}, {rgba_to_abgr(c10), rgba_to_abgr(c11)}};
    UVtx* v = push(6);
    for (int k = 0; k < 6; k++) {
        UVtx* q = &v[k];
        memset(q, 0, sizeof *q);
        q->x = xs[k_quad[k][0]]; q->y = ys[k_quad[k][1]];
        q->u = us[k_quad[k][0]]; q->v = vs[k_quad[k][1]];
        q->col = cols[k_quad[k][0]][k_quad[k][1]];
        q->lx = q->x - cx; q->ly = q->y - cy;
        q->hx = Wp / 2; q->hy = Hp / 2;
        q->radius = R; q->mode = mode;
    }
}

void uip_rect_hgrad(float x, float y, float w, float h, float radius, uint32_t left, uint32_t right) {
    if (w > 0 && h > 0) rect_common(x, y, w, h, radius, left, right, left, right, 0, 0, 0, 0, 0);
}

// ---- menu art ----
// The character illustrations built at start-up from the player's own sprite ROMs (menu_art.cpp); a
// different one each time the menu opens. menu_art.png (or .jpg) next to the exe replaces them.
struct ArtTex { ID3D11Texture2D* tex; ID3D11ShaderResourceView* srv; int w, h; };
static std::vector<ArtTex> arts;
static ID3D11ShaderResourceView* art_srv;    // the one being shown
static int art_w, art_h, art_tried, art_fit, art_cur = -1;
static std::vector<int> art_bag;              // shuffled order still to show
static const GUID k_CLSID_WICImagingFactory = {0xcacaf262, 0x9370, 0x4615, {0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a}};
static const GUID k_IID_IWICImagingFactory = {0xec5ec8a9, 0xc395, 0x4314, {0x9c, 0x77, 0x54, 0xd7, 0xa9, 0x35, 0xff, 0x70}};
static const GUID k_GUID_WICPixelFormat32bppPBGRA = {0x6fddc324, 0x4e03, 0x4bfe, {0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x10}};

static void add_art(const void* px, int w, int h) {   // premultiplied BGRA
    ArtTex a = {nullptr, nullptr, w, h};
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = (UINT)w; td.Height = (UINT)h; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd = {px, (UINT)w * 4, 0};
    if (SUCCEEDED(d3d_dev()->CreateTexture2D(&td, &sd, &a.tex)) &&
        SUCCEEDED(d3d_dev()->CreateShaderResourceView(a.tex, nullptr, &a.srv)))
        arts.push_back(a);
    else rel(a.tex);
}

static void load_art_file() {
    static const char* names[] = {"menu_art.png", "menu_art.jpg", "menu_art.jpeg"};
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IWICImagingFactory* wic = nullptr;
    if (FAILED(CoCreateInstance(k_CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, k_IID_IWICImagingFactory, (void**)&wic)))
        return;
    for (const char* name : names) {
        if (!arts.empty()) break;
        std::string p = fe_path(name);
        if (GetFileAttributesA(p.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        wchar_t wpath[MAX_PATH * 2];
        MultiByteToWideChar(CP_ACP, 0, p.c_str(), -1, wpath, MAX_PATH * 2);
        IWICBitmapDecoder* dec = nullptr;
        IWICBitmapFrameDecode* frame = nullptr;
        IWICFormatConverter* conv = nullptr;
        if (FAILED(wic->CreateDecoderFromFilename(wpath, nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &dec)))
            continue;
        UINT w = 0, h = 0;
        if (SUCCEEDED(dec->GetFrame(0, &frame)) && SUCCEEDED(wic->CreateFormatConverter(&conv)) &&
            SUCCEEDED(conv->Initialize(frame, k_GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                       WICBitmapPaletteTypeCustom)) &&
            SUCCEEDED(conv->GetSize(&w, &h)) && w > 0 && h > 0 && w <= 8192 && h <= 8192) {
            uint8_t* px = (uint8_t*)malloc((size_t)w * h * 4);
            if (px && SUCCEEDED(conv->CopyPixels(nullptr, w * 4, w * h * 4, px))) {
                add_art(px, (int)w, (int)h);
                if (!arts.empty()) fe_log("ui: menu art %s (%ux%u)", p.c_str(), w, h);
            }
            free(px);
        }
        rel(conv); rel(frame); rel(dec);
    }
    wic->Release();
}

static void show_art(int i) {
    art_cur = i;
    art_srv = arts[i].srv; art_w = arts[i].w; art_h = arts[i].h;
}

static void load_art() {
    art_tried = 1;
    load_art_file();
    art_fit = arts.empty();     // a picture of the player's own covers the panel; the portraits sit on the right
    if (arts.empty()) {
        for (const MenuArt& m : menu_art_all()) {
            // (the illustrations come with their own see-through background; black in them is real black)
            add_art(m.pixels.data(), m.w, m.h);
        }
        if (!arts.empty()) fe_log("ui: menu art: %zu character illustration(s)", arts.size());
    }
    if (arts.empty()) return;
    if (art_cur >= 0 && art_cur < (int)arts.size()) show_art(art_cur);   // after a device reset: keep it
    else uip_art_next();
}

void uip_art_next(void) {
    if (!art_tried) { if (d3d_dev()) load_art(); return; }
    if (arts.empty()) return;
    if (const char* e = getenv("SAMS64_MENU_ART")) { show_art(atoi(e) % (int)arts.size()); return; }   // (tests: the contact sheet)
    static std::mt19937 rng(GetTickCount());
    if (art_bag.empty()) {       // a new shuffled round, never starting with the one just shown
        for (int i = 0; i < (int)arts.size(); i++) art_bag.push_back(i);
        std::shuffle(art_bag.begin(), art_bag.end(), rng);
        if (art_bag.size() > 1 && art_bag.back() == art_cur) std::swap(art_bag.front(), art_bag.back());
    }
    int i = art_bag.back();
    art_bag.pop_back();
    show_art(i);
}

int uip_art_available(void) {
    if (!art_tried && d3d_dev()) load_art();
    return !art_srv ? 0 : art_fit ? 2 : 1;
}

void uip_art(float x, float y, float w, float h, float radius, float alpha) {
    if (!art_srv || w <= 0 || h <= 0) return;
    uint32_t c = 0xFFFFFF00u | (uint32_t)(alpha * 255.0f + 0.5f);
    float ra = w / h, ia = (float)art_w / (float)art_h;
    if (art_fit) {
        // a portrait: whole, full height, against the right-hand edge (cropped on the left if wider)
        float pw = h * ia;
        if (pw <= w) rect_common(x + w - pw, y, pw, h, radius, c, c, c, c, 2, 0, 0, 1, 1);
        else rect_common(x, y, w, h, radius, c, c, c, c, 2, 1 - w / pw, 0, 1, 1);
        return;
    }
    // cover: crop the image to the rectangle's shape, keeping the right-hand side (where the subject is)
    float u0 = 0, u1 = 1, v0 = 0, v1 = 1;
    if (ia > ra) { float keep = ra / ia; u0 = 1 - keep; }
    else { float keep = ia / ra; v0 = (1 - keep) / 2; v1 = v0 + keep; }
    rect_common(x, y, w, h, radius, c, c, c, c, 2, u0, v0, u1, v1);
}

// ---- widescreen previews ----
// previews/<name>.bmp, loaded the first time each is shown and kept; one is drawn per frame (texture slot t2).
#include <map>
static std::map<std::string, ArtTex> prevs;     // tex == nullptr: tried, not there
static ID3D11ShaderResourceView* prev_srv;

static ArtTex load_preview(const std::string& name) {
    ArtTex a = {nullptr, nullptr, 0, 0};
    std::string p = fe_path(("previews\\" + name + ".bmp").c_str());
    if (GetFileAttributesA(p.c_str()) == INVALID_FILE_ATTRIBUTES) return a;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IWICImagingFactory* wic = nullptr;
    if (FAILED(CoCreateInstance(k_CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, k_IID_IWICImagingFactory, (void**)&wic)))
        return a;
    wchar_t wpath[MAX_PATH * 2];
    MultiByteToWideChar(CP_ACP, 0, p.c_str(), -1, wpath, MAX_PATH * 2);
    IWICBitmapDecoder* dec = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* conv = nullptr;
    UINT w = 0, h = 0;
    if (SUCCEEDED(wic->CreateDecoderFromFilename(wpath, nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &dec)) &&
        SUCCEEDED(dec->GetFrame(0, &frame)) && SUCCEEDED(wic->CreateFormatConverter(&conv)) &&
        SUCCEEDED(conv->Initialize(frame, k_GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                   WICBitmapPaletteTypeCustom)) &&
        SUCCEEDED(conv->GetSize(&w, &h)) && w > 0 && h > 0 && w <= 4096 && h <= 4096) {
        std::vector<uint8_t> px((size_t)w * h * 4);
        if (SUCCEEDED(conv->CopyPixels(nullptr, w * 4, w * h * 4, px.data()))) {
            for (size_t i = 3; i < px.size(); i += 4) px[i] = 0xFF;     // (the saved alpha byte means nothing)
            D3D11_TEXTURE2D_DESC td = {};
            td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA sd = {px.data(), w * 4, 0};
            if (SUCCEEDED(d3d_dev()->CreateTexture2D(&td, &sd, &a.tex)) &&
                SUCCEEDED(d3d_dev()->CreateShaderResourceView(a.tex, nullptr, &a.srv))) { a.w = (int)w; a.h = (int)h; }
            else { rel(a.tex); a.srv = nullptr; }
        }
    }
    rel(conv); rel(frame); rel(dec);
    wic->Release();
    return a;
}

int uip_preview(const char* name, float x, float y, float w, float h, float radius, float alpha) {
    if (!d3d_dev() || w <= 0 || h <= 0) return 0;
    auto it = prevs.find(name);
    if (it == prevs.end()) it = prevs.emplace(name, load_preview(name)).first;
    if (!it->second.srv) return 0;
    prev_srv = it->second.srv;
    const uint32_t c = 0xFFFFFF00u | (uint32_t)(alpha * 255.0f + 0.5f);
    rect_common(x, y, w, h, radius, c, c, c, c, 5, 0, 0, 1, 1);
    return 1;
}

float uip_art_w(float h) { return art_srv && art_h > 0 ? h * (float)art_w / (float)art_h : 0; }

float uip_art_faded(float x, float y, float h, float alpha) {
    if (!art_srv || h <= 0) return 0;
    const float w = h * (float)art_w / (float)art_h;
    // a 3 x 2 grid of quads: see-through at the left and right ends and along the bottom
    const float xs[4] = {0, 0.32f, 0.72f, 1}, xa[4] = {0, 1, 1, 0};
    const float ys[3] = {0, 0.80f, 1}, ya[3] = {1, 1, 0};
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 2; j++) {
            uint32_t c[2][2];
            for (int a = 0; a < 2; a++)
                for (int b = 0; b < 2; b++)
                    c[a][b] = 0xFFFFFF00u | (uint32_t)(alpha * xa[i + a] * ya[j + b] * 255.0f + 0.5f);
            rect_common(x + xs[i] * w, y + ys[j] * h, (xs[i + 1] - xs[i]) * w, (ys[j + 1] - ys[j]) * h, 0,
                        c[0][0], c[1][0], c[0][1], c[1][1], 2, xs[i], ys[j], xs[i + 1], ys[j + 1]);
        }
    return w;
}

void uip_art_toned(float x, float y, float h, float alpha, uint32_t dark, uint32_t light,
                   float cx, float cy, float cw, float ch, float cskew) {
    if (!art_srv || h <= 0 || cw <= 0 || ch <= 0) return;
    const float w = h * (float)art_w / (float)art_h, s = g_scale;
    // the cut-off shape, in pixels: distances are measured as for uip_skew (mode 4 uses the same shape test)
    const float CX = g_ox + (cx + cw / 2) * s, CY = g_oy + (cy + ch / 2) * s, HX = cw * s / 2, HY = ch * s / 2;
    const float k = cskew / ch;
    const float xs[3] = {0, 0.40f, 1}, xa[3] = {0, 1, 1};          // see-through at the left end
    // and along the bottom; also a short way in from the top, as Buriki's portraits end there in a straight line
    // where the game's sprite blocks end
    const float ys[4] = {0, 0.07f, 0.78f, 1}, ya[4] = {0, 1, 1, 0};
    const uint32_t dk = rgba_to_abgr(dark | 0xFFu), lt = rgba_to_abgr(light | 0xFFu);
    for (int i = 0; i < 2; i++)
        for (int j = 0; j < 3; j++) {
            UVtx* v = push(6);
            for (int n = 0; n < 6; n++) {
                UVtx* q = &v[n];
                const int a = k_quad[n][0], b = k_quad[n][1];
                const float fx = xs[i + a], fy = ys[j + b];
                q->x = g_ox + (x + fx * w) * s; q->y = g_oy + (y + fy * h) * s;
                q->u = fx; q->v = fy;
                const uint32_t al = (uint32_t)(alpha * xa[i + a] * ya[j + b] * 255.0f + 0.5f);
                q->col = (dk & 0x00FFFFFFu) | (al << 24);
                q->bcol = lt;
                q->lx = q->x - k * (CY - q->y) - CX; q->ly = q->y - CY;
                q->hx = HX; q->hy = HY;
                q->radius = 0; q->border = 0; q->feather = 0; q->mode = 4;
            }
        }
}

// ---- the filter preview card ----
// An upright picture (made by fe_d3d11.cpp at exactly the card's size in pixels) cut off along the card's
// slanted outline, as uip_art_toned is (mode 6: the same shape test, the picture as it is).
static int g_prev_w, g_prev_h, g_prev_drawn_w, g_prev_drawn_h;

void uip_preview_card(float x, float y, float w, float h, float skew, float alpha) {
    if (w <= 0 || h <= 0) return;
    const float s = g_scale;
    const float X0 = g_ox + (x - fabsf(skew) / 2) * s, X1 = g_ox + (x + w + fabsf(skew) / 2) * s;
    const float Y0 = g_oy + y * s, Y1 = g_oy + (y + h) * s;
    g_prev_drawn_w = (int)(X1 - X0 + 0.5f); g_prev_drawn_h = (int)(Y1 - Y0 + 0.5f);
    const float CX = g_ox + (x + w / 2) * s, CY = g_oy + (y + h / 2) * s, HX = w * s / 2, HY = h * s / 2, k = skew / h;
    const uint32_t c = 0xFFFFFF00u | (uint32_t)(alpha * 255.0f + 0.5f);
    const float xs[2] = {X0 - 1.5f, X1 + 1.5f}, ys[2] = {Y0 - 1.5f, Y1 + 1.5f};
    UVtx* v = push(6);
    for (int n = 0; n < 6; n++) {
        UVtx* q = &v[n];
        memset(q, 0, sizeof *q);
        q->x = xs[k_quad[n][0]]; q->y = ys[k_quad[n][1]];
        q->u = (q->x - X0) / (X1 - X0); q->v = (q->y - Y0) / (Y1 - Y0);
        q->col = rgba_to_abgr(c);
        q->lx = q->x - k * (CY - q->y) - CX; q->ly = q->y - CY;
        q->hx = HX; q->hy = HY;
        q->mode = 6;
    }
}

void ui_d3d_preview_size(int* w, int* h) { *w = g_prev_w; *h = g_prev_h; }

// ---- save state pictures ----
// One texture holds them all (THUMB_CELLS cells of THUMB_W x THUMB_H, 3 across), kept on the CPU as well so a
// device reset only has to upload it again.
static std::vector<uint8_t> thumb_px(THUMB_ATLAS_W * THUMB_ATLAS_H * 4);
static int thumb_w[THUMB_CELLS], thumb_h[THUMB_CELLS], thumb_dirty = 1;
static ID3D11Texture2D* thumb_tex;
static ID3D11ShaderResourceView* thumb_srv;

void uip_thumb_set(int cell, const uint8_t* bgr, int w, int h) {
    if (cell < 0 || cell >= THUMB_CELLS) return;
    if (!bgr || w <= 0 || h <= 0) { thumb_w[cell] = thumb_h[cell] = 0; return; }
    if (w > THUMB_W) w = THUMB_W;
    if (h > THUMB_H) h = THUMB_H;
    const int cx = (cell % 3) * THUMB_W, cy = (cell / 3) * THUMB_H;
    for (int y = 0; y < h; y++) {
        uint8_t* d = &thumb_px[((size_t)(cy + y) * THUMB_ATLAS_W + cx) * 4];
        const uint8_t* src = bgr + (size_t)y * w * 3;
        for (int x = 0; x < w; x++) { d[x * 4] = src[x * 3]; d[x * 4 + 1] = src[x * 3 + 1]; d[x * 4 + 2] = src[x * 3 + 2]; d[x * 4 + 3] = 255; }
    }
    thumb_w[cell] = w; thumb_h[cell] = h;
    thumb_dirty = 1;
}

int uip_thumb_aspect_x1000(int cell) {
    return cell >= 0 && cell < THUMB_CELLS && thumb_h[cell] ? thumb_w[cell] * 1000 / thumb_h[cell] : 0;
}

void uip_thumb(int cell, float x, float y, float w, float h, float radius, float alpha) {
    if (cell < 0 || cell >= THUMB_CELLS || !thumb_w[cell] || w <= 0 || h <= 0) return;
    const uint32_t c = 0xFFFFFF00u | (uint32_t)(alpha * 255.0f + 0.5f);
    // (half a texel in from the cell's edges, so the linear filter doesn't pick up the next cell)
    const float u0 = ((cell % 3) * THUMB_W + 0.5f) / THUMB_ATLAS_W, v0 = ((cell / 3) * THUMB_H + 0.5f) / THUMB_ATLAS_H;
    const float u1 = u0 + (thumb_w[cell] - 1.0f) / THUMB_ATLAS_W, v1 = v0 + (thumb_h[cell] - 1.0f) / THUMB_ATLAS_H;
    rect_common(x, y, w, h, radius, c, c, c, c, 3, u0, v0, u1, v1);
}

static void thumb_upload() {
    if (!thumb_tex) {
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = THUMB_ATLAS_W; td.Height = THUMB_ATLAS_H; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(d3d_dev()->CreateTexture2D(&td, nullptr, &thumb_tex)) ||
            FAILED(d3d_dev()->CreateShaderResourceView(thumb_tex, nullptr, &thumb_srv))) { rel(thumb_tex); return; }
        thumb_dirty = 1;
    }
    if (thumb_dirty) {
        d3d_ctx()->UpdateSubresource(thumb_tex, 0, nullptr, thumb_px.data(), THUMB_ATLAS_W * 4, 0);
        thumb_dirty = 0;
    }
}

static int utf8_next(const char** p) {
    // never steps past the terminating zero, even in a sequence cut short
    const unsigned char* s = (const unsigned char*)*p;
    int c = *s++, more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    if (more) c &= more == 3 ? 7 : more == 2 ? 15 : 31;
    for (; more > 0; more--) {
        if ((*s & 0xC0) != 0x80) { c = '?'; break; }
        c = (c << 6) | (*s++ & 63);
    }
    *p = (const char*)s;
    return c;
}

float uip_text_w(int font, const char* s) {
    Font* f = &g_fonts[font];
    float w = 0;
    while (*s) w += glyph_for(f, utf8_next(&s))->adv;
    return w / g_font_scale;
}

float uip_line_h(int font) { return g_fonts[font].line_h / g_font_scale; }

void uip_text(float x, float y, int font, uint32_t col, const char* s) {
    Font* f = &g_fonts[font];
    float px = floorf(g_ox + x * g_scale + 0.5f), py = floorf(g_oy + y * g_scale + 0.5f);
    uint32_t c = rgba_to_abgr(col);
    while (*s) {
        Glyph* g = glyph_for(f, utf8_next(&s));
        if (g->w > 0) {
            float x0 = px + g->xoff, y0 = py, x1 = x0 + g->w, y1 = y0 + g->h;
            float xs[2] = {x0, x1}, ys[2] = {y0, y1}, us[2] = {g->u0, g->u1}, vs[2] = {g->v0, g->v1};
            UVtx* v = push(6);
            for (int k = 0; k < 6; k++) {
                memset(&v[k], 0, sizeof v[k]);
                v[k].x = xs[k_quad[k][0]]; v[k].y = ys[k_quad[k][1]];
                v[k].u = us[k_quad[k][0]]; v[k].v = vs[k_quad[k][1]];
                v[k].col = c; v[k].mode = 1;
            }
        }
        px += g->adv;
    }
}

// ---------------------------------------------------------------- GPU objects
static ID3D11VertexShader* uvs;
static ID3D11PixelShader* ups;
static ID3D11InputLayout* ulayout;
static ID3D11Buffer *ubuf, *ucb;
static int ubuf_cap;
static ID3D11BlendState* ublend;
static ID3D11SamplerState* usamp;
static int g_ui_failed;
int ui_d3d_failed(void) { return g_ui_failed; }

static const char k_ui_shader[] =
    "cbuffer C : register(b0) { float2 screen; float2 pad; };\n"
    "Texture2D<float> atlas : register(t0); SamplerState s0 : register(s0); Texture2D art : register(t1);\n"
    "Texture2D thumbs : register(t2); Texture2D prev : register(t3);\n"
    "struct VI { float2 pos : POSITION; float2 uv : TEXCOORD0; float4 col : COLOR0; float2 lp : TEXCOORD1;\n"
    "            float2 hs : TEXCOORD2; float4 prm : TEXCOORD3; float4 bcol : COLOR1; };\n"
    "struct VO { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 col : COLOR0; float2 lp : TEXCOORD1;\n"
    "            nointerpolation float2 hs : TEXCOORD2; nointerpolation float4 prm : TEXCOORD3; nointerpolation float4 bcol : COLOR1; };\n"
    "VO vs(VI i) { VO o; o.pos = float4(i.pos.x / screen.x * 2 - 1, 1 - i.pos.y / screen.y * 2, 0, 1);\n"
    "  o.uv = i.uv; o.col = i.col; o.lp = i.lp; o.hs = i.hs; o.prm = i.prm; o.bcol = i.bcol; return o; }\n"
    "float sdbox(float2 p, float2 b, float r) { float2 q = abs(p) - b + r; return length(max(q, 0)) + min(max(q.x, q.y), 0) - r; }\n"
    "float4 ps(VO i) : SV_Target {\n"
    "  if (i.prm.w > 0.5 && i.prm.w < 1.5) { float a = atlas.Sample(s0, i.uv) * i.col.a; return float4(i.col.rgb * a, a); }\n"
    "  if (i.prm.w > 5.5) { float d6 = sdbox(i.lp, i.hs, 0); float cv6 = (1 - smoothstep(-0.7, 0.7, d6)) * i.col.a;\n"
    "    return float4(prev.Sample(s0, i.uv).rgb * cv6, cv6); }\n"
    "  if (i.prm.w > 3.5 && i.prm.w < 4.5) { float d4 = sdbox(i.lp, i.hs, 0); float cv = 1 - smoothstep(-0.7, 0.7, d4);\n"
    "    float4 t = art.Sample(s0, i.uv); float L = dot(t.rgb / max(t.a, 0.0001), float3(0.299, 0.587, 0.114));\n"
    "    float a4 = cv * i.col.a * t.a; return float4(lerp(i.col.rgb, i.bcol.rgb, saturate(L * 1.15)) * a4, a4); }\n"
    "  if (i.prm.w > 1.5) { float d2 = sdbox(i.lp, i.hs, i.prm.x); float cov = 1 - smoothstep(-0.7, 0.7, d2);\n"
    "    float4 t = i.prm.w > 4.5 ? prev.Sample(s0, i.uv) : i.prm.w > 2.5 ? thumbs.Sample(s0, i.uv) : art.Sample(s0, i.uv); float a = cov * i.col.a; return t * a; }\n"
    "  float d = sdbox(i.lp, i.hs, i.prm.x);\n"
    "  float aa = max(i.prm.z, 0.7);\n"
    "  float cover = 1 - smoothstep(-aa, aa, d);\n"
    "  float4 c = i.col;\n"
    "  if (i.prm.y > 0) {\n"
    "    float bd = abs(d + i.prm.y * 0.5) - i.prm.y * 0.5;\n"
    "    float bm = (1 - smoothstep(-0.7, 0.7, bd)) * i.bcol.a;\n"
    "    c.rgb = lerp(c.rgb * c.a, i.bcol.rgb, bm); c.a = bm + c.a * (1 - bm);\n"
    "    if (c.a > 0) c.rgb /= c.a;\n"
    "  }\n"
    "  float a = c.a * cover; return float4(c.rgb * a, a); }\n";

static int ui_init_gpu() {
    ID3D11Device* dev = d3d_dev();
    D3DCompileFn compile = d3d_compiler();
    if (!dev || !compile) return 0;
    ID3DBlob *vb = nullptr, *pb = nullptr, *err = nullptr;
    if (FAILED(compile(k_ui_shader, sizeof k_ui_shader - 1, "ui", nullptr, nullptr, "vs", "vs_4_0", 0, 0, &vb, &err)) ||
        FAILED(compile(k_ui_shader, sizeof k_ui_shader - 1, "ui", nullptr, nullptr, "ps", "ps_4_0", 0, 0, &pb, &err))) {
        if (err) { fe_log("ui: shader: %s", (const char*)err->GetBufferPointer()); err->Release(); }
        rel(vb);
        return 0;
    }
    dev->CreateVertexShader(vb->GetBufferPointer(), vb->GetBufferSize(), nullptr, &uvs);
    dev->CreatePixelShader(pb->GetBufferPointer(), pb->GetBufferSize(), nullptr, &ups);
    D3D11_INPUT_ELEMENT_DESC el[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 1, DXGI_FORMAT_R32G32_FLOAT, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 2, DXGI_FORMAT_R32G32_FLOAT, 0, 28, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 3, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 36, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 52, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    dev->CreateInputLayout(el, 7, vb->GetBufferPointer(), vb->GetBufferSize(), &ulayout);
    rel(vb); rel(pb);
    D3D11_BUFFER_DESC bd = {};
    bd.ByteWidth = 16; bd.Usage = D3D11_USAGE_DYNAMIC; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    dev->CreateBuffer(&bd, nullptr, &ucb);
    D3D11_BLEND_DESC b = {};
    b.RenderTarget[0].BlendEnable = TRUE;
    b.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE; b.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    b.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    b.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE; b.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    b.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    b.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    dev->CreateBlendState(&b, &ublend);
    D3D11_SAMPLER_DESC sm = {};
    sm.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sm.AddressU = sm.AddressV = sm.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sm.MaxLOD = D3D11_FLOAT32_MAX;
    dev->CreateSamplerState(&sm, &usamp);
    return uvs && ups && ulayout && ucb && ublend && usamp;
}

void ui_d3d_release(void) {
    rel(uvs); rel(ups); rel(ulayout); rel(ubuf); rel(ucb); rel(ublend); rel(usamp);
    rel(atlas_srv); rel(atlas_tex);
    rel(thumb_srv); rel(thumb_tex);
    for (ArtTex& t : arts) { rel(t.srv); rel(t.tex); }
    for (auto& kv : prevs) { rel(kv.second.srv); rel(kv.second.tex); }
    prevs.clear();
    prev_srv = nullptr;
    arts.clear();
    art_bag.clear();
    art_srv = nullptr;
    art_tried = 0;
    ubuf_cap = 0;
    g_font_scale = 0;
}

// Draw the overlay UI on top of the current render target (the window's back buffer).
void ui_d3d_render(int w, int h) {
    if (g_ui_failed || w <= 0 || h <= 0) return;
    if (!uvs && !ui_init_gpu()) { g_ui_failed = 1; fe_log("ui: overlay unavailable"); return; }
    float scale = (float)h / 1080.0f;
    if (fabsf(scale - g_font_scale) > 0.001f && !build_atlas(scale)) { g_ui_failed = 1; return; }
    g_scale = scale; g_ox = 0; g_oy = 0;
    uv_n = 0;
    prev_srv = nullptr;
    g_prev_drawn_w = g_prev_drawn_h = 0;
    ui_draw((float)w / scale, 1080.0f, g_ui_fps);
    g_prev_w = g_prev_drawn_w; g_prev_h = g_prev_drawn_h;     // (for the next frame's picture)
    if (!uv_n) return;
    ID3D11DeviceContext* ctx = d3d_ctx();
    if (uv_n > ubuf_cap) {
        rel(ubuf);
        ubuf_cap = uv_n * 2;
        D3D11_BUFFER_DESC bd = {};
        bd.ByteWidth = (UINT)(sizeof(UVtx) * (size_t)ubuf_cap); bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_VERTEX_BUFFER; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(d3d_dev()->CreateBuffer(&bd, nullptr, &ubuf))) { ubuf = nullptr; ubuf_cap = 0; return; }
    }
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ctx->Map(ubuf, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    memcpy(m.pData, uv_list, sizeof(UVtx) * (size_t)uv_n);
    ctx->Unmap(ubuf, 0);
    if (SUCCEEDED(ctx->Map(ucb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        float* f = (float*)m.pData;
        f[0] = (float)w; f[1] = (float)h; f[2] = f[3] = 0;
        ctx->Unmap(ucb, 0);
    }
    D3D11_VIEWPORT vp = {0, 0, (FLOAT)w, (FLOAT)h, 0, 1};
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetState(nullptr);
    UINT stride = sizeof(UVtx), offset = 0;
    ctx->IASetVertexBuffers(0, 1, &ubuf, &stride, &offset);
    ctx->IASetInputLayout(ulayout);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(uvs, nullptr, 0);
    ctx->PSSetShader(ups, nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, &ucb);
    thumb_upload();
    ID3D11ShaderResourceView* srvs[4] = {atlas_srv, art_srv, thumb_srv, prev_srv ? prev_srv : d3d_preview_srv()};   // (a widescreen preview or the filter card: never both)
    ctx->PSSetShaderResources(0, 4, srvs);
    ctx->PSSetSamplers(0, 1, &usamp);
    ctx->OMSetBlendState(ublend, nullptr, 0xFFFFFFFF);
    ctx->Draw((UINT)uv_n, 0);
    ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    ID3D11ShaderResourceView* none[4] = {};
    ctx->PSSetShaderResources(0, 4, none);         // (the preview's picture is drawn into next frame)
}
