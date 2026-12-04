// High-resolution renderer (Direct3D 11). Redraws the 3D triangles the hardware drew this frame
// (recorded by video3d.cpp) at the output resolution, then composites them with the 2D layers.
//
// It follows the software renderer's rules exactly: the same texture page/wrap/scroll maths, the
// same 16-bit colour value (palette offset + texel, 16 brightness palettes, blend bit), the same
// depth test, the same "colour 0 is see-through" rule and the same 50% blend against the 2D
// picture behind. Only the resolution changes, plus optional texture smoothing and anti-aliasing.
#include "hd3d.h"
#include "video_layers.h"
#include "frontend/hd_hook.h"
#include "hw.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {

template <class T> void release(T*& p) { if (p) { p->Release(); p = nullptr; } }

ID3D11Device* g_dev = nullptr;
ID3D11DeviceContext* g_ctx = nullptr;
bool g_failed = false;

ID3D11Texture2D* g_tex_rom = nullptr;        ID3D11ShaderResourceView* g_srv_rom = nullptr;
ID3D11Texture2D* g_tex_pal = nullptr;        ID3D11ShaderResourceView* g_srv_pal = nullptr;
ID3D11Texture2D* g_tex_below = nullptr;      ID3D11ShaderResourceView* g_srv_below = nullptr;
ID3D11Texture2D* g_tex_over = nullptr;       ID3D11ShaderResourceView* g_srv_over = nullptr;
ID3D11Texture2D* g_rt_ms = nullptr;          ID3D11RenderTargetView* g_rtv_ms = nullptr;
ID3D11Texture2D* g_ds_ms = nullptr;          ID3D11DepthStencilView* g_dsv_ms = nullptr;
ID3D11Texture2D* g_rt_res = nullptr;         ID3D11ShaderResourceView* g_srv_res = nullptr;
// Where a 3D polygon lies, whatever its texture shows (see fill_crack in the composite)
ID3D11Texture2D* g_rt_st_ms = nullptr;       ID3D11RenderTargetView* g_rtv_st_ms = nullptr;
ID3D11Texture2D* g_rt_st = nullptr;          ID3D11ShaderResourceView* g_srv_st = nullptr;   // the stage (not a fighter) is shown here
ID3D11Texture2D* g_rt_ext = nullptr;         ID3D11RenderTargetView* g_rtv_ext = nullptr;   ID3D11ShaderResourceView* g_srv_ext = nullptr;
ID3D11Texture2D* g_rt_extd = nullptr;        ID3D11RenderTargetView* g_rtv_extd = nullptr;  ID3D11ShaderResourceView* g_srv_extd = nullptr;
ID3D11Texture2D* g_ds_ext = nullptr;         ID3D11DepthStencilView* g_dsv_ext = nullptr;   // the stage carried on (extend_stage)
ID3D11Texture2D* g_rt_cov = nullptr;         ID3D11RenderTargetView* g_rtv_cov = nullptr;   ID3D11ShaderResourceView* g_srv_cov = nullptr;
int g_rt_w = 0, g_rt_h = 0, g_rt_samples = 0;

ID3D11VertexShader* g_vs3d = nullptr;  ID3D11PixelShader* g_ps3d = nullptr;  ID3D11PixelShader* g_pscov = nullptr;  ID3D11PixelShader* g_psext = nullptr;  ID3D11InputLayout* g_il3d = nullptr;
ID3D11VertexShader* g_vsfs = nullptr;  ID3D11PixelShader* g_pscomp = nullptr;
ID3D11Buffer* g_vb = nullptr; size_t g_vb_cap = 0;
ID3D11Buffer* g_cb = nullptr;
ID3D11RasterizerState* g_rs = nullptr;
ID3D11DepthStencilState* g_dss_3d = nullptr;  ID3D11DepthStencilState* g_dss_off = nullptr;
ID3D11BlendState* g_bs_off = nullptr;
ID3D11SamplerState* g_samp_point = nullptr;  ID3D11SamplerState* g_samp_linear = nullptr;
ID3D11SamplerState* g_samp_linear_clamp = nullptr;

struct GpuVert {
    float x, y, z, w;          // buffer px, depth, clip w
    float s, t, light, ext;    // ext 1: x, y, z, w are x*w, y*w, z*w, w (a stage polygon carried on: extend_stage)
    uint32_t p0, p1, p2, p3;   // packed per-triangle parameters (see shader)
    float smin, smax, tmin, tmax;
};

struct Consts {
    float out_w, out_h, xscroll, enable3d;
    uint32_t palbase, smooth_tex, smooth_2d;
    float wide;                // 1 = the arcade's 4:3 view; 4/3 = 16:9 (more of the scene at the sides)
    float lay_m, lay_w, pad0, pad1;   // 2D layer textures: column of screen x = 0, texture width
    float ztol, pad2, pad3, pad4;
};

const char* kShader3D = R"(
Texture2DArray<uint> rom : register(t0);
Texture2D<float4> pal : register(t1);
cbuffer C : register(b0) { float out_w, out_h, xscroll, enable3d; uint palbase, smooth_tex, smooth_2d; float wide; float lay_m, lay_w, cpad0, cpad1; float ztol, cpad2, cpad3, cpad4; };
struct VI { float4 p : POS; float4 a : ATTR; uint4 q : PARAMS; float4 b : BOUNDS; };
struct VO { float4 pos : SV_Position; float3 a : ATTR; nointerpolation uint4 q : PARAMS; float lw : DIST; nointerpolation float4 b : BOUNDS; };
VO vs(VI i) {
    VO o;
    float w = i.p.w;
    float nx = (i.p.x / 256.0 - 1.0) / wide, ny = 1.0 - i.p.y / 256.0;
    o.pos = float4(nx * w, ny * w, i.p.z * w, w);
    if (i.a.w > 0.5) o.pos = float4((i.p.x / 256.0 - w) / wide, w - i.p.y / 256.0, i.p.z, w);   // already x*w, y*w, z*w
    o.b = i.b;
    o.a = i.a.xyz;
    o.q = i.q;
    o.lw = w;
    return o;
}
// q.x: palOffset(16) | colorIndex<<16     q.y: texPageSmall(16) | texIndex<<16 | flags<<24 (1 flat, 2 4bpp, 4 blend, 8 stage, 16 a floor with a crack)
// q.z: texscrollx | texscrolly<<16         q.w: tex_mask_x | tex_mask_y<<16
uint texel(uint page, bool bpp4, int ti, int si) {
    ti &= 1023; si &= 1023;
    if (bpp4) {
        uint idx = (uint)si * 512u + ((uint)ti >> 1);
        uint b = rom.Load(int4(idx & 1023u, idx >> 10, page, 0));
        return (ti & 1) ? ((b >> 4) & 15u) : (b & 15u);
    }
    return rom.Load(int4(ti, si, page, 0));
}
float4 resolve(uint c16) {
    // MAME composite: colour 0 (low 11 bits) is see-through; bit 11 = 50% blend.
    if ((c16 & 0x7ffu) == 0u) return float4(0, 0, 0, 0);
    float4 c = pal.Load(int3(((c16 & 0xf7ffu) | palbase) & 255u, (((c16 & 0xf7ffu) | palbase) >> 8) & 255u, 0));
    return float4(c.rgb, (c16 & 0x800u) ? 0.5 : 1.0);
}
// The 3D target holds colour multiplied by alpha (premultiplied). At a polygon's edge the anti-aliasing
// resolve averages the covered samples with the empty ones (0,0,0,0), so the edge pixel comes out as
// colour x coverage with alpha = coverage; the composite then adds it over the 2D picture with
// 3D + below x (1 - alpha). With straight alpha the colour was multiplied by the coverage twice,
// which drew a dark line round every 3D shape and along the edges of big polygons (plain to see on the
// white of the Hyper Neo Geo 64 logo).
float4 premul(float4 c) { return float4(c.rgb * c.a, c.a); }
float4 pscov(VO i) : SV_Target { return 1; }   // the polygon's area, see-through texels and all
float4 shade(VO i) {
    uint palOffset = i.q.x & 0xffffu, colorIndex = i.q.x >> 16;
    uint flags = i.q.y >> 24;
    if (flags & 1u) return premul(resolve((palOffset + colorIndex) & 0xffffu));
    // perspective-correct s, t, light (the GPU did the divide)
    float sC = i.a.x, tC = i.a.y, rC = i.a.z;
    uint page = (i.q.y >> 16) & 15u, pageSmall = i.q.y & 0xffffu;
    bool bpp4 = (flags & 2u) != 0u, blend = (flags & 4u) != 0u;
    float S = sC * 1024.0 + (float)(((i.q.z >> 16) & 0x3fffu) >> 5);
    float T = tC * 1024.0 + (float)((i.q.z & 0x3fffu) >> 5);
    uint sub = (pageSmall & 0xc000u) >> 14;
    float hoff = (float)((pageSmall & 0x3f80u) >> 7), voff = (float)(pageSmall & 0x7fu);
    float maskx = (float)(i.q.w & 0xffffu), masky = (float)(i.q.w >> 16);
    uint lightval = (uint)(rC / 16.0);
    uint lightbits = (lightval & 15u) << 12;
    if (!smooth_tex) {
        if (sub & 2u) { T = fmod(T, maskx) + 8.0 * hoff; S = fmod(S, masky) + 8.0 * voff; }
        uint e = texel(page, bpp4, (int)T, (int)S);
        if (e == 0u) discard;                       // texel 0: nothing drawn, no depth write
        return premul(resolve(((palOffset + e) & 0x7ffu) | lightbits | (blend ? 0x800u : 0u)));
    }
    // Smooth textures: bilinear over the 4 nearest texels, each resolved through the palette,
    // with transparent texels weighted out. Keeps the same page/wrap rules per texel.
    float fT = T - 0.5, fS = S - 0.5;
    float bT = floor(fT), bS = floor(fS);
    float wT = fT - bT, wS = fS - bS;
    float4 acc = 0; float cov = 0;
    [unroll] for (int k = 0; k < 4; k++) {
        float tt = bT + (k & 1), ss = bS + (k >> 1);
        if (sub & 2u) { tt = fmod(fmod(tt, maskx) + maskx, maskx) + 8.0 * hoff; ss = fmod(fmod(ss, masky) + masky, masky) + 8.0 * voff; }
        float wk = ((k & 1) ? wT : 1.0 - wT) * ((k >> 1) ? wS : 1.0 - wS);
        uint e = texel(page, bpp4, (int)tt, (int)ss);
        if (e != 0u) {
            float4 c = resolve(((palOffset + e) & 0x7ffu) | lightbits | (blend ? 0x800u : 0u));
            if (c.a > 0) { acc += float4(c.rgb, 1) * wk; cov += wk; }
            else { acc.w += 0; }
        }
    }
    if (cov < 0.5) discard;
    return premul(float4(acc.rgb / cov, blend ? 0.5 : 1.0));
}
// Target 1: where the pixel shows the stage (not a fighter), its distance from the camera (else 0), for
// fill_crack in the composite.
struct PO { float4 c : SV_Target0; float2 stage : SV_Target1; };
// A stage polygon carried on past its edges (extend_stage, video3d.cpp): its texture mirrored past its own span.
float mirror(float x, float lo, float hi) {
    float L = hi - lo;
    if (L <= 1e-6) return lo;
    float f = fmod(abs(x - lo) / L, 2.0);
    return lo + L * (f > 1.0 ? 2.0 - f : f);
}
struct PE { float4 c : SV_Target0; float dist : SV_Target1; };
PE psext(VO i) {
    i.a.x = mirror(i.a.x, i.b.x, i.b.y);
    i.a.y = mirror(i.a.y, i.b.z, i.b.w);
    i.a.z = clamp(i.a.z, 0.0, 255.0);
    PE o;
    o.c = shade(i);
    o.dist = max(i.lw, 1e-4);
    return o;
}
PO ps(VO i) {
    PO o;
    o.c = shade(i);
    // (y 1: a floor with a crack: see the composite)
    o.stage = ((i.q.y >> 24) & 8u) ? float2(max(i.lw, 1e-4), ((i.q.y >> 24) & 16u) ? 1.0 : 0.0) : float2(0, 0);
    return o;
}
)";

const char* kShaderComp = R"(
Texture2D<float4> below : register(t0);
Texture2D<float4> over : register(t1);
Texture2D<float4> hd : register(t2);
Texture2D<float> cov : register(t3);
Texture2D<float2> stage : register(t4);   // the stage's distance from the camera (0: not the stage), and 1 on a floor with a crack
Texture2D<float4> ext : register(t5);
Texture2D<float> extd : register(t6);
SamplerState sp : register(s0);
SamplerState sl : register(s1);
SamplerState slc : register(s2);
cbuffer C : register(b0) { float out_w, out_h, xscroll, enable3d; uint palbase, smooth_tex, smooth_2d; float wide; float lay_m, lay_w, cpad0, cpad1; float ztol, cpad2, cpad3, cpad4; };
struct VO { float4 pos : SV_Position; float2 uv : UV; };
VO vs(uint id : SV_VertexID) {
    VO o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.uv = uv;
    o.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
// The 3D picture at output position iuv (0..1 over the output).
// MAME: 3D buffer row = picture line * 512/448, column = x + xscroll (wrapping at 512)
float2 hd_uv(float2 iuv) {
    if (wide > 1.001) return float2(iuv.x + xscroll / (512.0 * wide), iuv.y);
    float ux = (iuv.x - 0.5) * wide + 0.5;
    return float2(frac((ux * 512.0 + xscroll) / 512.0), iuv.y);
}
// A hole in the floor with a crack (see ps), not the scenery past its edge: going left, right, up and down
// across what lies under the floor carried on, at least two ways reach the floor itself (not the green beam round its edge,
// a post, a fighter or nothing). Up to 64 pixels across, 32 up and down.
bool hole_at(float2 hu) {
    float2 s = stage.SampleLevel(sp, hu, 0);
    float ze = extd.SampleLevel(sp, hu, 0);
    return s.y < 0.5 && s.x > 0 && (ze == 0 || ze * 1.03 < s.x);   // (ze 0: a seam between the floor's pieces carried on)
}
bool floor_round(float2 hu, float2 px) {
    const float2 dir[4] = { float2(-2 * px.x, 0), float2(2 * px.x, 0), float2(0, -px.y), float2(0, px.y) };
    int n = 0;
    [loop] for (int k = 0; k < 4; k++) {
        [loop] for (int j = 1; j <= 32; j++) {
            float2 h = hu + dir[k] * j;
            if (stage.SampleLevel(sp, h, 0).y > 0.01) { n++; break; }   // (its anti-aliased edge too)
            if (!hole_at(h)) break;
        }
    }
    return n >= 2;
}
// The stage's distance from the camera here, if not the floor with a crack (else 0).
float under(float2 hu) { float2 s = stage.SampleLevel(sp, hu, 0); return s.y < 0.5 ? s.x : 0.0; }
float4 hd_at(float2 iuv) {
    if (wide > 1.001) return hd.SampleLevel(slc, hd_uv(iuv), 0);
    return hd.SampleLevel(sl, hd_uv(iuv), 0);
}
// Solid stage there (not a fighter, not part-covered): the 3D colour and its distance, else all 0.
float4 stage_at(float2 iuv) {
    float4 c = hd_at(iuv);
    float z = stage.SampleLevel(sp, hd_uv(iuv), 0).x;
    return (c.a > 0.99 && z != 0) ? float4(c.rgb, z) : float4(0, 0, 0, 0);
}
// Cracks: the stages are built from separate pieces, and some neighbouring pieces in the game's data
// miss each other by a pixel or two of the arcade's picture, so a hairline of the backdrop showed
// through the floor (in the arcade's own picture too, but plain to see at high resolution and in the
// corners of the widescreen view). Where a pixel has no 3D (or only part), and across, down or
// diagonally there is solid stage on both sides of it with at most 6 arcade pixels between them (the
// gaps widen towards the camera: the one at the back of Hanma's clockwork floor is over 4), it takes
// the colour of the nearer side, so the piece next to the crack carries on over it.
// Only where no polygon lies at all: the see-through parts of a texture (sparks, smoke, railings) stay so.
// And only between pieces of the stage: the fighters (drawn lit by the scene's light, which the stage
// isn't) keep the gaps between the spikes of their hair, a sword and an arm, and so on.
// Real gaps are wider than that, and an edge against the backdrop has 3D on one side only.
float4 fill_crack(float4 c, float2 iuv) {
    if (c.a > 0.99) return c;
    // A see-through texel (a polygon there, but nothing drawn) among the four the smoothed picture mixes
    // here: stays so (the gaps between the maple leaves on Nakoruru's and Rimururu's stage, say).
    float2 huv = hd_uv(iuv);
    float4 ca = cov.Gather(sp, huv), ha = hd.GatherAlpha(sp, huv);
    if (any(ca > 0.5 && ha < 0.01)) return c;
    float2 px = float2(1.0 / (512.0 * max(wide, 1.0)), 1.0 / 448.0);
    float2 dirs[4] = { float2(1, 0), float2(0, 1), float2(0.7071, 0.7071), float2(0.7071, -0.7071) };
    // (most such pixels are open backdrop with no 3D anywhere near: a quick look first)
    bool near3d = false;
    [unroll] for (int n = 0; n < 4; n++)
        near3d = near3d || stage_at(iuv + dirs[n] * px * 3.0).a > 0 || stage_at(iuv - dirs[n] * px * 3.0).a > 0;
    if (!near3d) return c;
    // a crack is narrow across it and along both diagonals; the inside corner of a real opening (where
    // a gap between two railings meets the floor) only along one diagonal: two directions needed
    int narrow = 0; float best = 99; float3 col = 0;
    [unroll] for (int k = 0; k < 4; k++) {
        float da = 9, db = 9; float4 sa = 0, sb = 0;
        [unroll] for (int j = 10; j >= 1; j--) {
            float d = 0.5 * j;
            float4 a = stage_at(iuv + dirs[k] * px * d), b = stage_at(iuv - dirs[k] * px * d);
            if (a.a > 0) { da = d; sa = a; }
            if (b.a > 0) { db = d; sb = b; }
        }
        if (da + db <= 6.0 && abs(sa.a - sb.a) <= ztol * min(sa.a, sb.a)) {
            narrow++;
            if (da + db < best) { best = da + db; col = da <= db ? sa.rgb : sb.rgb; }
        }
    }
    if (narrow >= 2) return float4(col, 1.0);
    return c;
}
float4 ps(VO i) : SV_Target {
    // i.uv: 0..1 over the output. uv: 0..1 over the arcade's 512x448 picture, which is the middle
    // of the output in widescreen. The 2D layer textures hold lay_m extra columns on each side.
    float2 uv = float2((i.uv.x - 0.5) * wide + 0.5, i.uv.y);
    float2 uvc = float2((clamp(uv.x * 512.0, 0.5 - lay_m, 511.5 + lay_m) + lay_m) / lay_w, uv.y);
    float3 b = smooth_2d ? below.Sample(sl, uvc).rgb : below.Sample(sp, uvc).rgb;
    float3 col = b;
    if (enable3d > 0.5) {
        float4 c = hd_at(i.uv);
        if (cpad1 < 0.5) c = fill_crack(c, i.uv);   // (test switch SAMS64_NO_CRACK_FILL: as before)
        // Just outside the 4:3 picture some floors have a crack between their pieces (Hanma's clockwork room:
        // the black triangles in the front corners, the pillar bases under the floor showing through). In
        // widescreen (4:3 stays as the game drew it), where the scenery shows from under such a floor carried
        // on (extend_stage, video3d.cpp), with the floor on both sides of it (a hole in it, not past its
        // edge), the floor carries on over it. The fighters stay in front.
        if (wide > 1.001 && cpad2 < 0.5) {
            float2 hu = hd_uv(i.uv);
            // (the scenery under the floor here or next to it, for its anti-aliased edge)
            float2 hpx = float2(1.0 / (512.0 * max(wide, 1.0)), 1.0 / 448.0) * 0.75;
            float ze = extd.SampleLevel(sp, hu, 0);
            float zs = 0;
            if (ze > 0)   // (only where such a floor carried on is: no work elsewhere)
                zs = max(max(under(hu), under(hu + float2(hpx.x, 0))),
                         max(max(under(hu - float2(hpx.x, 0)), under(hu + float2(0, hpx.y))), under(hu - float2(0, hpx.y))));
            if (zs > 0 && ze * 1.03 < zs && stage.SampleLevel(sp, hu, 0).x != 0 && floor_round(hu, hpx / 0.75)) {
                float4 e = (wide > 1.001) ? ext.SampleLevel(slc, hu, 0) : ext.SampleLevel(sl, hu, 0);
                if (e.a > 0.99) c = e;
                if (cpad3 > 0.5) c = float4(1, 0, 1, 1);   // (test switch SAMS64_CRACK_SHOW: magenta)
            } else if (cpad3 > 0.5 && zs > 0 && ze * 1.03 < zs && stage.SampleLevel(sp, hu, 0).x != 0)
                c = float4(0, 0.6, 1, 1);   // (and blue: under the floor carried on, but not taken for a hole)
        }
        col = c.rgb + col * (1.0 - c.a);       // premultiplied (see the polygon shader)
        if (cpad0 > 0.5 && c.a < 0.5)   // test switch SAMS64_SHOW_NO3D: where no 3D is drawn (cyan: a see-through texel)
            col = cov.SampleLevel(sp, hd_uv(i.uv), 0) > 0.5 ? float3(0, 1, 1) : float3(1, 0, 1);
    }
    // In-front 2D layer: alpha encodes how it combines with what's behind:
    // 1 = opaque, 0.75 = 50% blend, 0.5 = additive, 0 = nothing.
    float4 o = over.Sample(sp, uvc);
    float3 oc = smooth_2d ? over.Sample(sl, uvc).rgb : o.rgb;
    if (o.a > 0.875) col = oc;
    else if (o.a > 0.625) col = lerp(col, oc, 0.5);
    else if (o.a > 0.25) col = saturate(col + oc);
    return float4(col, 1);
}
)";

typedef HRESULT(WINAPI* D3DCompileFn)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
D3DCompileFn g_compile = nullptr;

ID3DBlob* compile(const char* src, const char* entry, const char* target) {
    if (!g_compile) {
        HMODULE m = LoadLibraryA("d3dcompiler_47.dll");
        if (m) g_compile = (D3DCompileFn)GetProcAddress(m, "D3DCompile");
        if (!g_compile) { fprintf(stderr, "[hd] d3dcompiler_47.dll not available\n"); return nullptr; }
    }
    ID3DBlob *code = nullptr, *err = nullptr;
    HRESULT hr = g_compile(src, strlen(src), "hd3d", nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (FAILED(hr)) {
        fprintf(stderr, "[hd] shader %s failed: %s\n", entry, err ? (const char*)err->GetBufferPointer() : "?");
        release(err);
        return nullptr;
    }
    release(err);
    return code;
}

bool make_tex(int w, int h, DXGI_FORMAT fmt, bool dynamic, ID3D11Texture2D** tex, ID3D11ShaderResourceView** srv, const void* init = nullptr, int pitch = 0) {
    D3D11_TEXTURE2D_DESC d = {};
    d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.Format = fmt; d.SampleDesc.Count = 1;
    d.Usage = dynamic ? D3D11_USAGE_DYNAMIC : D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    d.CPUAccessFlags = dynamic ? D3D11_CPU_ACCESS_WRITE : 0;
    D3D11_SUBRESOURCE_DATA sd = {init, (UINT)pitch, 0};
    if (FAILED(g_dev->CreateTexture2D(&d, init ? &sd : nullptr, tex))) return false;
    return SUCCEEDED(g_dev->CreateShaderResourceView(*tex, nullptr, srv));
}

void upload(ID3D11Texture2D* tex, const void* data, int row_bytes, int rows) {
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(g_ctx->Map(tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    for (int y = 0; y < rows; y++) memcpy((uint8_t*)m.pData + y * m.RowPitch, (const uint8_t*)data + y * row_bytes, row_bytes);
    g_ctx->Unmap(tex, 0);
}

void timers_release();
void release_all() {
    timers_release();
    release(g_srv_rom); release(g_tex_rom); release(g_srv_pal); release(g_tex_pal);
    release(g_srv_below); release(g_tex_below); release(g_srv_over); release(g_tex_over);
    release(g_rtv_ms); release(g_rt_ms); release(g_dsv_ms); release(g_ds_ms); release(g_srv_res); release(g_rt_res); release(g_rtv_cov); release(g_srv_cov); release(g_rt_cov); release(g_rtv_st_ms); release(g_rt_st_ms); release(g_srv_st); release(g_rt_st); release(g_rtv_ext); release(g_srv_ext); release(g_rt_ext); release(g_dsv_ext); release(g_ds_ext); release(g_rtv_extd); release(g_srv_extd); release(g_rt_extd);
    g_rt_w = g_rt_h = g_rt_samples = 0;
    release(g_vs3d); release(g_ps3d); release(g_pscov); release(g_psext); release(g_il3d); release(g_vsfs); release(g_pscomp);
    release(g_vb); g_vb_cap = 0; release(g_cb); release(g_rs); release(g_dss_3d); release(g_dss_off);
    release(g_bs_off); release(g_samp_point); release(g_samp_linear); release(g_samp_linear_clamp);
    g_dev = nullptr; g_ctx = nullptr;
}

bool init_once() {
    // The front end may restart Direct3D (device loss): rebuild on a new device.
    if (g_dev && g_dev != fe_d3d_device()) { release_all(); g_failed = false; }
    if (g_dev) return true;
    if (g_failed) return false;
    g_failed = true;   // until everything below succeeds
    g_dev = fe_d3d_device();
    g_ctx = fe_d3d_context();
    if (!g_dev || !g_ctx) return false;

    // Texture ROM: 16 pages of 1024x1024 bytes, as an R8_UINT array.
    size_t rom_size = 0;
    const uint8_t* rom = video3d_texture_rom(&rom_size);
    if (!rom || rom_size < 16u * 1024 * 1024) return false;
    {
        D3D11_TEXTURE2D_DESC d = {};
        d.Width = 1024; d.Height = 1024; d.MipLevels = 1; d.ArraySize = 16; d.Format = DXGI_FORMAT_R8_UINT;
        d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_IMMUTABLE; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA sd[16];
        for (int i = 0; i < 16; i++) sd[i] = {rom + (size_t)i * 1024 * 1024, 1024, 0};
        if (FAILED(g_dev->CreateTexture2D(&d, sd, &g_tex_rom))) return false;
        if (FAILED(g_dev->CreateShaderResourceView(g_tex_rom, nullptr, &g_srv_rom))) return false;
    }
    if (!make_tex(256, 256, DXGI_FORMAT_B8G8R8A8_UNORM, true, &g_tex_pal, &g_srv_pal)) return false;
    if (!make_tex(HD_LAYER_MAX_W, 448, DXGI_FORMAT_B8G8R8A8_UNORM, true, &g_tex_below, &g_srv_below)) return false;
    if (!make_tex(HD_LAYER_MAX_W, 448, DXGI_FORMAT_B8G8R8A8_UNORM, true, &g_tex_over, &g_srv_over)) return false;

    ID3DBlob* b = compile(kShader3D, "vs", "vs_5_0");
    if (!b || FAILED(g_dev->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &g_vs3d))) return false;
    D3D11_INPUT_ELEMENT_DESC il[] = {
        {"POS", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"ATTR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"PARAMS", 0, DXGI_FORMAT_R32G32B32A32_UINT, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"BOUNDS", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 48, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    if (FAILED(g_dev->CreateInputLayout(il, 4, b->GetBufferPointer(), b->GetBufferSize(), &g_il3d))) return false;
    release(b);
    b = compile(kShader3D, "ps", "ps_5_0");
    if (!b || FAILED(g_dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &g_ps3d))) return false;
    release(b);
    b = compile(kShader3D, "pscov", "ps_5_0");
    if (!b || FAILED(g_dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &g_pscov))) return false;
    release(b);
    b = compile(kShader3D, "psext", "ps_5_0");
    if (!b || FAILED(g_dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &g_psext))) return false;
    release(b);
    b = compile(kShaderComp, "vs", "vs_5_0");
    if (!b || FAILED(g_dev->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &g_vsfs))) return false;
    release(b);
    b = compile(kShaderComp, "ps", "ps_5_0");
    if (!b || FAILED(g_dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &g_pscomp))) return false;
    release(b);

    D3D11_BUFFER_DESC cbd = {sizeof(Consts), D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
    if (FAILED(g_dev->CreateBuffer(&cbd, nullptr, &g_cb))) return false;

    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE;
    rd.ScissorEnable = TRUE; rd.MultisampleEnable = TRUE;
    if (FAILED(g_dev->CreateRasterizerState(&rd, &g_rs))) return false;
    D3D11_DEPTH_STENCIL_DESC dd = {};
    dd.DepthEnable = TRUE; dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL; dd.DepthFunc = D3D11_COMPARISON_LESS;
    if (FAILED(g_dev->CreateDepthStencilState(&dd, &g_dss_3d))) return false;
    dd.DepthEnable = FALSE;
    if (FAILED(g_dev->CreateDepthStencilState(&dd, &g_dss_off))) return false;
    D3D11_BLEND_DESC bd = {};
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(g_dev->CreateBlendState(&bd, &g_bs_off))) return false;
    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(g_dev->CreateSamplerState(&sd, &g_samp_point))) return false;
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = D3D11_TEXTURE_ADDRESS_BORDER; // widescreen: nothing beyond the 3D picture (border = 0,0,0,0)
    if (FAILED(g_dev->CreateSamplerState(&sd, &g_samp_linear_clamp))) return false;
    sd.AddressU = D3D11_TEXTURE_ADDRESS_WRAP;   // 3D buffer wraps horizontally (xscroll)
    if (FAILED(g_dev->CreateSamplerState(&sd, &g_samp_linear))) return false;

    g_failed = false;
    fprintf(stderr, "[hd] high-resolution renderer ready\n");
    return true;
}

// Can this frame be shown wider than 4:3? Only the arena scenes (fights, style intros): a
// perspective floor is on screen and every 3D polygon uses the whole screen as its window. Menus,
// the title and the other flat screens were drawn for 4:3 and stay that shape.
// Env SAMS64_WIDE_ALWAYS=1 widens everything (diagnostics).
// How many times wider than the arcade picture the 3D view is being shown: 1 normally, up to 1.78 in
// widescreen fights. The game's own "is this stage piece on screen" test is widened by it (kernel.cpp).
float g_wide_factor = 1.0f;

bool wide_scene(const HdLayers& L, const HdTri* tris, size_t ntri) {
    static const bool force = getenv("SAMS64_WIDE_ALWAYS") != nullptr;
    if (force) return true;
    if (!L.arena) return false;
    for (size_t i = 0; i < ntri; i++)
        if (tris[i].clip_l > 0 || tris[i].clip_r < 512) return false;
    return true;
}

// A flash: no 3D, and the 2D picture (and the widescreen sides the game draws next to it) one colour on 90% of
// the screen, like the white flash just before round one. Shown wide, so it covers the whole screen instead of
// a 4:3 box with black sides between two wide scenes.
bool plain_flash(const HdLayers& L) {
    if (L.margin <= 0) return false;
    const int x0 = L.margin - 80, x1 = L.margin + 512 + 80;    // the arcade's columns and some of each side
    std::vector<uint32_t> v;
    for (int y = 8; y < 448; y += 8)
        for (int x = x0; x < x1; x += 8) {
            const uint32_t o = L.over[y * L.width + x];
            v.push_back((o >> 24) == 0xFF ? (o & 0xFFFFFF) : (L.below[y * L.width + x] & 0xFFFFFF));
        }
    std::sort(v.begin(), v.end());
    size_t best = 0;
    uint32_t col = 0;
    for (size_t i = 0, j; i < v.size(); i = j) {
        for (j = i; j < v.size() && v[j] == v[i]; j++) {}
        if (j - i > best) { best = j - i; col = v[i]; }
    }
    return best * 10 >= v.size() * 9 && col != 0;             // (not black: a black screen looks the same 4:3)
}

// ---- graphics-card timing, and Auto quality ----
// Two timestamps around this renderer's work each frame, read back a few frames later (never waited for: a
// ring of 4, since the card runs up to a couple of frames behind). Used for Auto quality and the log's
// performance lines.
struct GpuTimer { ID3D11Query* disjoint = nullptr; ID3D11Query* t0 = nullptr; ID3D11Query* t1 = nullptr; bool pending = false; };
GpuTimer g_timer[4];
int g_timer_next = 0;
bool g_timer_ok = true;
float g_last_gpu_ms = -1.0f;      // the latest finished measurement this frame, or -1

void timers_release() {
    for (GpuTimer& t : g_timer) { release(t.disjoint); release(t.t0); release(t.t1); t.pending = false; }
    g_timer_next = 0;
    g_timer_ok = true;
}

void timers_collect() {
    g_last_gpu_ms = -1.0f;
    for (int k = 0; k < 4; k++) {
        GpuTimer& t = g_timer[(g_timer_next + k) % 4];
        if (!t.pending) continue;
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj;
        UINT64 a, b;
        if (g_ctx->GetData(t.disjoint, &dj, sizeof dj, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
        if (g_ctx->GetData(t.t0, &a, sizeof a, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
        if (g_ctx->GetData(t.t1, &b, sizeof b, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
        t.pending = false;
        if (!dj.Disjoint && dj.Frequency && b >= a) g_last_gpu_ms = (float)((double)(b - a) * 1000.0 / (double)dj.Frequency);
    }
}

GpuTimer* timer_begin() {
    if (!g_timer_ok) return nullptr;
    GpuTimer& t = g_timer[g_timer_next];
    if (t.pending) return nullptr;                  // the card is far behind: don't measure this frame
    if (!t.disjoint) {
        D3D11_QUERY_DESC d = {D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
        D3D11_QUERY_DESC s = {D3D11_QUERY_TIMESTAMP, 0};
        if (FAILED(g_dev->CreateQuery(&d, &t.disjoint)) || FAILED(g_dev->CreateQuery(&s, &t.t0)) ||
            FAILED(g_dev->CreateQuery(&s, &t.t1))) { g_timer_ok = false; return nullptr; }
    }
    g_ctx->Begin(t.disjoint);
    g_ctx->End(t.t0);
    return &t;
}

void timer_end(GpuTimer* t) {
    if (!t) return;
    g_ctx->End(t->t1);
    g_ctx->End(t->disjoint);
    t->pending = true;
    g_timer_next = (g_timer_next + 1) % 4;
}

// Auto quality's steps, sharpest first: share of the window's resolution, anti-aliasing samples.
struct AutoStep { float size; int samples; };
const AutoStep k_auto_steps[] = {{1.0f, 4}, {1.0f, 2}, {1.0f, 1}, {0.75f, 1}, {0.5f, 1}};
const int k_auto_count = (int)(sizeof k_auto_steps / sizeof k_auto_steps[0]);
int g_auto_step = 0;
struct { int frames, late, gpu_n; double gpu; LARGE_INTEGER last; } g_auto;

void auto_step_down(const char* why) {
    if (g_auto_step + 1 >= k_auto_count) return;
    g_auto_step++;
    const AutoStep& a = k_auto_steps[g_auto_step];
    fprintf(stderr, "[hd] Auto quality: %s; now %d%% of the screen's resolution, %s\n", why, (int)(a.size * 100 + 0.5f),
            a.samples > 1 ? (a.samples == 2 ? "2x anti-aliasing" : "4x anti-aliasing") : "no anti-aliasing");
    memset(&g_auto, 0, sizeof g_auto);
}

// Once per drawn frame with Auto quality: every 2 seconds, step down if the graphics card is the reason the game
// can't keep its 59.43 frames a second (16.8 ms each). The card's time measured here is this renderer's work
// only; the menu, filters and Present need some too, so more than 12.5 ms is too much. A slow processor makes
// frames late too, but a lower resolution wouldn't help that, so lateness alone counts only when the card's
// time can't be measured. Never steps back up while the game runs (no see-sawing between two settings).
void auto_step_tick() {
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    const double ms = g_auto.last.QuadPart ? (double)(now.QuadPart - g_auto.last.QuadPart) * 1000.0 / (double)freq.QuadPart : 0;
    g_auto.last = now;
    if (ms > 1000.0) { memset(&g_auto, 0, sizeof g_auto); g_auto.last = now; return; }   // paused, dragged...
    if (++g_auto.frames <= 60) return;            // settle first (start, or just after a step)
    if (ms > 25.0) g_auto.late++;                 // shown for two refreshes or more
    if (g_last_gpu_ms >= 0) { g_auto.gpu += g_last_gpu_ms; g_auto.gpu_n++; }
    if (g_auto.frames < 60 + 120) return;
    const double gpu = g_auto.gpu_n ? g_auto.gpu / g_auto.gpu_n : -1.0;
    char why[160];
    if (gpu > 12.5 || (gpu > 8.0 && g_auto.late >= 6)) {
        snprintf(why, sizeof why, "the graphics card needed %.1f ms a frame (%d of 120 frames late)", gpu, g_auto.late);
        auto_step_down(why);
    } else if (gpu < 0 && g_auto.late >= 12) {
        snprintf(why, sizeof why, "%d of 120 frames late", g_auto.late);
        auto_step_down(why);
    } else {
        const LARGE_INTEGER keep = g_auto.last;
        memset(&g_auto, 0, sizeof g_auto);
        g_auto.last = keep;
        g_auto.frames = 60;                       // already settled
    }
}

// The average brightness (0-255) of the 2D picture behind the 3D, the arcade's columns, every 8th pixel.
float picture_brightness(const HdLayers& L) {
    double sum = 0;
    int n = 0;
    for (int y = 16; y < 432; y += 8)
        for (int x = L.margin; x < L.margin + 512; x += 8) {
            const uint32_t c = L.below[y * L.width + x];
            sum += ((c >> 16) & 255) + ((c >> 8) & 255) + (c & 255);
            n++;
        }
    return n ? (float)(sum / (n * 3)) : 0.0f;
}

bool ensure_targets(int w, int h, int samples) {
    if (w == g_rt_w && h == g_rt_h && samples == g_rt_samples && g_rtv_ms && g_dsv_ms && g_srv_res && g_srv_cov && g_srv_st && g_rtv_st_ms && g_srv_ext && g_dsv_ext && g_srv_extd) return true;
    release(g_rtv_ms); release(g_rt_ms); release(g_dsv_ms); release(g_ds_ms); release(g_srv_res); release(g_rt_res); release(g_rtv_cov); release(g_srv_cov); release(g_rt_cov); release(g_rtv_st_ms); release(g_rt_st_ms); release(g_srv_st); release(g_rt_st); release(g_rtv_ext); release(g_srv_ext); release(g_rt_ext); release(g_dsv_ext); release(g_ds_ext); release(g_rtv_extd); release(g_srv_extd); release(g_rt_extd);
    g_rt_w = g_rt_h = g_rt_samples = 0;       // nothing usable until all three are made again
    UINT q = 0;
    if (samples > 1 && (FAILED(g_dev->CheckMultisampleQualityLevels(DXGI_FORMAT_B8G8R8A8_UNORM, samples, &q)) || q == 0)) samples = 1;
    D3D11_TEXTURE2D_DESC d = {};
    d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = samples; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_RENDER_TARGET;
    if (FAILED(g_dev->CreateTexture2D(&d, nullptr, &g_rt_ms)) || FAILED(g_dev->CreateRenderTargetView(g_rt_ms, nullptr, &g_rtv_ms))) return false;
    d.Format = DXGI_FORMAT_D32_FLOAT; d.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    if (FAILED(g_dev->CreateTexture2D(&d, nullptr, &g_ds_ms)) || FAILED(g_dev->CreateDepthStencilView(g_ds_ms, nullptr, &g_dsv_ms))) return false;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM; d.SampleDesc.Count = 1; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(g_dev->CreateTexture2D(&d, nullptr, &g_rt_res)) || FAILED(g_dev->CreateShaderResourceView(g_rt_res, nullptr, &g_srv_res))) return false;
    d.Format = DXGI_FORMAT_R8_UNORM; d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(g_dev->CreateTexture2D(&d, nullptr, &g_rt_cov)) || FAILED(g_dev->CreateRenderTargetView(g_rt_cov, nullptr, &g_rtv_cov)) ||
        FAILED(g_dev->CreateShaderResourceView(g_rt_cov, nullptr, &g_srv_cov))) return false;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    if (FAILED(g_dev->CreateTexture2D(&d, nullptr, &g_rt_ext)) || FAILED(g_dev->CreateRenderTargetView(g_rt_ext, nullptr, &g_rtv_ext)) ||
        FAILED(g_dev->CreateShaderResourceView(g_rt_ext, nullptr, &g_srv_ext))) return false;
    d.Format = DXGI_FORMAT_D32_FLOAT; d.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    if (FAILED(g_dev->CreateTexture2D(&d, nullptr, &g_ds_ext)) || FAILED(g_dev->CreateDepthStencilView(g_ds_ext, nullptr, &g_dsv_ext))) return false;
    d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    d.Format = DXGI_FORMAT_R32_FLOAT;         // the carried-on stage's distance from the camera
    if (FAILED(g_dev->CreateTexture2D(&d, nullptr, &g_rt_extd)) || FAILED(g_dev->CreateRenderTargetView(g_rt_extd, nullptr, &g_rtv_extd)) ||
        FAILED(g_dev->CreateShaderResourceView(g_rt_extd, nullptr, &g_srv_extd))) return false;
    d.Format = DXGI_FORMAT_R32G32_FLOAT;      // the stage's distance from the camera (fill_crack), floor with a crack
    if (FAILED(g_dev->CreateTexture2D(&d, nullptr, &g_rt_st)) || FAILED(g_dev->CreateShaderResourceView(g_rt_st, nullptr, &g_srv_st))) return false;
    d.SampleDesc.Count = samples; d.BindFlags = D3D11_BIND_RENDER_TARGET;
    if (FAILED(g_dev->CreateTexture2D(&d, nullptr, &g_rt_st_ms)) || FAILED(g_dev->CreateRenderTargetView(g_rt_st_ms, nullptr, &g_rtv_st_ms))) return false;
    g_rt_w = w; g_rt_h = h; g_rt_samples = samples;
    return true;
}

bool hd_draw_frame(ID3D11RenderTargetView* target, int vx, int vy, int vw, int vh) {
    if (!init_once()) return false;
    HdLayers L;
    if (!video_hd_layers(&L)) return false;   // e.g. screen disabled: use the normal picture

    size_t ntri = 0;
    const HdTri* tris = video3d_hd_tris(&ntri);

    // Widescreen (Picture shape): the front end hands over an area wider than 4:3. `wide` is how
    // many times wider than the arcade picture the 3D view becomes; the 2D layers stay in the
    // middle. Screens that aren't a full-screen 3D scene keep the arcade shape, centred.
    float wide = 1.0f;
    if (fe_setting_aspect() == 3 && vh > 0) {
        const float k = ((float)vw / (float)vh) / (4.0f / 3.0f);
        // A fight's last frames before a fade (the continue screen, the next fight) have no 3D left, only the
        // stage's 2D backdrop and the win text: still shown wide, for up to half a second, so the picture
        // doesn't drop to 4:3 for a moment and widen again. A screen with 3D that isn't a fight goes 4:3 at once.
        // A scene fading out after a fight-shaped one (the end of the how-to-play demo: the game stops sending its
        // 3D camera, so the arena signal goes, while the stage dims to black before the demo fight): kept wide
        // while the picture keeps getting darker. The high-score screen after a demo fight dims too, but only once
        // it is already up, so it still switches to 4:3 on its first frame, as before.
        static int hold = 0;
        static bool was_wide = false, last_scene = false;
        static float luma1 = -1.0f, luma2 = -1.0f;      // the picture's brightness 1 and 2 frames ago
        static uint32_t last_frame = 0xFFFFFFFFu;
        const uint32_t frame = hw_frame_number();
        bool scene;
        if (frame == last_frame) scene = last_scene;   // (the pause menu draws the same frame again and again)
        else {
            const float luma = picture_brightness(L);
            bool clipped = false;
            for (size_t i = 0; i < ntri; i++) if (tris[i].clip_l > 0 || tris[i].clip_r < 512) { clipped = true; break; }
            const bool fading = was_wide && ntri > 0 && !clipped && luma2 >= 0.0f && (luma < luma2 - 0.5f || luma < 1.0f);
            scene = wide_scene(L, tris, ntri);
            if (scene) hold = 30;
            else if (ntri == 0 && hold > 0) { hold--; scene = true; }
            else if (fading) scene = true;
            else if (ntri == 0 && plain_flash(L)) scene = true;
            else hold = 0;
            was_wide = scene;
            luma2 = luma1; luma1 = luma;
            last_frame = frame; last_scene = scene;
        }
        if (k > 1.001f && L.margin > 0 && scene) wide = std::min(k, 1.0f + L.margin / 256.0f);
        // (while the pause menu is open this frame is drawn again and again: keep what it was made with)
        else {                                   // 4:3 in the middle of the wide area
            const int w43 = vh * 4 / 3;
            if (w43 < vw) { vx += (vw - w43) / 2; vw = w43; }
        }
    }

    g_wide_factor = wide;
    // For the next frame the game draws: wide 2D layers when the picture shape is Widescreen, and,
    // with "HUD at the screen edges", how far out to draw the fight display's side parts: the
    // width of the extra picture on each side, in arcade pixels. Only when this frame went wide,
    // so the display isn't pushed out of a 4:3 picture.
    {
        const bool widescreen = fe_setting_aspect() == 3;
        const int shift = (widescreen && wide > 1.001f && fe_setting_hud_edges()) ? (int)((wide - 1.0f) * 256.0f + 0.5f) : 0;
        video_set_wide_layers(widescreen, shift);
        static const bool force2d = getenv("SAMS64_WIDE2D_OFF") == nullptr;
        int modes[8];
        for (int i = 0; i < 8; i++) modes[i] = fe_setting_wide_2d_kind(i);
        video_set_widen_2d(widescreen && force2d, modes);
    }

    // 3D target: the 512x512 buffer covers the picture width and 512/448 of its height.
    // Quality Auto = the output resolution; presets = a fixed multiple of the arcade's 512 lines.
    // If the graphics card can't provide a target that big (Extreme in widescreen is over a gigabyte with
    // anti-aliasing), step down a preset at a time and remember the limit, instead of dropping to the
    // original picture or asking again every frame.
    // Auto starts at the window's resolution with 4x anti-aliasing and steps down by itself when the graphics
    // card can't keep up (auto_step_tick): 2x, then none, then 3/4 and 1/2 of the resolution (never below the
    // arcade's own 512 lines). Low is the arcade's own resolution without anti-aliasing.
    static int scale_limit = 8;
    int q = fe_setting_quality_scale();
    if (q > scale_limit) q = scale_limit;
    const bool automatic = q == 0;
    if (automatic) auto_step_tick();
    else g_auto_step = 0;
    const int samples = automatic ? k_auto_steps[g_auto_step].samples : (q == 1 ? 1 : 4);
    int rw, rh;
    for (;;) {
        if (automatic) {
            const int full_h = (int)(vh * 512.0f / 448.0f + 0.5f);
            const float size = k_auto_steps[g_auto_step].size;
            rh = std::max(std::min(full_h, 512), (int)(full_h * size + 0.5f));
            rw = (int)((float)vw * rh / full_h + 0.5f);
        } else {
            rw = (int)(512 * q * wide + 0.5f);
            rh = 512 * q;
        }
        if (rw < 64 || rh < 64) return false;
        if (ensure_targets(rw, rh, samples)) break;
        if (automatic && g_auto_step + 1 < k_auto_count) { auto_step_down("not enough video memory"); continue; }
        if (q <= 2) return false;             // Auto (the window's own size) or the smallest preset failed
        q = q > 4 ? q - 2 : q - 1;            // presets are 8, 6, 4, 3, 2
        scale_limit = q;
        fprintf(stderr, "[hd] not enough video memory for that quality; using %dx\n", q);
    }

    timers_collect();
    GpuTimer* timer = timer_begin();
    upload(g_tex_pal, L.pal_3d, 256 * 4, 256);
    upload(g_tex_below, L.below, L.width * 4, 448);
    upload(g_tex_over, L.over, L.width * 4, 448);

    // Enhanced mode smooths 3D textures; the 2D layers follow the screen filter (Smooth = bilinear).
    static const float show_no3d = getenv("SAMS64_SHOW_NO3D") ? 1.0f : 0.0f;   // (tests: holes in the 3D)
    static const float no_fill = getenv("SAMS64_NO_CRACK_FILL") ? 1.0f : 0.0f;   // (tests: the cracks as they were)
    static const float no_ext = getenv("SAMS64_NO_EXTEND_SHOW") ? 1.0f : 0.0f;   // (tests: the sides as they were)
    static const float crack_show = getenv("SAMS64_CRACK_SHOW") ? 1.0f : 0.0f;   // (tests: the cracks filled, magenta)
    static const float ztol = getenv("SAMS64_CRACK_ZTOL") ? (float)atof(getenv("SAMS64_CRACK_ZTOL")) : 0.1f;
    Consts c = {(float)vw, (float)vh, (float)L.xscroll, L.enable3d ? 1.0f : 0.0f, L.palbase, 1u, (uint32_t)(fe_setting_filter() == 1), wide,
                (float)L.margin, (float)HD_LAYER_MAX_W, show_no3d, no_fill, ztol, no_ext, crack_show};
    D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(g_ctx->Map(g_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) { memcpy(m.pData, &c, sizeof(c)); g_ctx->Unmap(g_cb, 0); }

    // ---- 3D pass ----
    const float clear0[4] = {0, 0, 0, 0};
    g_ctx->ClearRenderTargetView(g_rtv_ms, clear0);
    g_ctx->ClearDepthStencilView(g_dsv_ms, D3D11_CLEAR_DEPTH, 1.0f, 0);
    g_ctx->ClearRenderTargetView(g_rtv_cov, clear0);
    g_ctx->ClearRenderTargetView(g_rtv_st_ms, clear0);
    g_ctx->ClearRenderTargetView(g_rtv_ext, clear0);
    g_ctx->ClearDepthStencilView(g_dsv_ext, D3D11_CLEAR_DEPTH, 1.0f, 0);
    g_ctx->ClearRenderTargetView(g_rtv_extd, clear0);
    if (L.enable3d && ntri) {
        // the game's own polygons first, in order; the stage carried on (extend_stage) after them
        std::vector<const HdTri*> order; order.reserve(ntri);
        for (size_t i = 0; i < ntri; i++) if (!tris[i].ext) order.push_back(&tris[i]);
        const size_t nmain = order.size();
        for (size_t i = 0; i < ntri; i++) if (tris[i].ext) order.push_back(&tris[i]);
        std::vector<GpuVert> verts(ntri * 3);
        for (size_t i = 0; i < ntri; i++) {
            const HdTri& t = *order[i];
            const uint32_t flags = (t.flat ? 1u : 0u) | (t.tex4bpp ? 2u : 0u) | (t.blend ? 4u : 0u) | (t.lit ? 0u : 8u) | (t.cracked ? 16u : 0u);
            const uint32_t p0 = (t.palOffset & 0xffff) | ((uint32_t)t.colorIndex << 16);
            const uint32_t p1 = t.texPageSmall | ((uint32_t)(t.texIndex & 15) << 16) | (flags << 24);
            const uint32_t p2 = t.texscrollx | ((uint32_t)t.texscrolly << 16);
            const uint32_t p3 = t.tex_mask_x | ((uint32_t)t.tex_mask_y << 16);
            for (int k = 0; k < 3; k++) {
                const HdVert& v = t.v[k];
                // Flat polygons interpolate z linearly in screen space (MAME): use w = 1.
                const float w = t.ext ? v.w : t.flat ? 1.0f : (v.w > 1e-6f ? v.w : 1e-6f);
                verts[i * 3 + k] = {v.x, v.y, v.z, w, v.s, v.t, v.light, t.ext ? 1.0f : 0.0f, p0, p1, p2, p3, t.smin, t.smax, t.tmin, t.tmax};
            }
        }
        const size_t bytes = verts.size() * sizeof(GpuVert);
        if (bytes > g_vb_cap) {
            release(g_vb);
            g_vb_cap = bytes * 2;
            D3D11_BUFFER_DESC vbd = {(UINT)g_vb_cap, D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
            if (FAILED(g_dev->CreateBuffer(&vbd, nullptr, &g_vb))) { g_vb_cap = 0; timer_end(timer); return false; }
        }
        if (SUCCEEDED(g_ctx->Map(g_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) { memcpy(m.pData, verts.data(), bytes); g_ctx->Unmap(g_vb, 0); }

        D3D11_VIEWPORT vp = {0, 0, (float)rw, (float)rh, 0, 1};
        g_ctx->RSSetViewports(1, &vp);
        g_ctx->RSSetState(g_rs);
        ID3D11RenderTargetView* rtvs[2] = {g_rtv_ms, g_rtv_st_ms};
        g_ctx->OMSetRenderTargets(2, rtvs, g_dsv_ms);
        g_ctx->OMSetDepthStencilState(g_dss_3d, 0);
        g_ctx->OMSetBlendState(g_bs_off, nullptr, 0xffffffff);
        g_ctx->IASetInputLayout(g_il3d);
        g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        UINT stride = sizeof(GpuVert), off = 0;
        g_ctx->IASetVertexBuffers(0, 1, &g_vb, &stride, &off);
        g_ctx->VSSetShader(g_vs3d, nullptr, 0);
        g_ctx->PSSetShader(g_ps3d, nullptr, 0);
        ID3D11ShaderResourceView* srvs[2] = {g_srv_rom, g_srv_pal};
        g_ctx->PSSetShaderResources(0, 2, srvs);
        g_ctx->PSSetConstantBuffers(0, 1, &g_cb);
        g_ctx->VSSetConstantBuffers(0, 1, &g_cb);

        // Draw in order, one call per run of triangles sharing a clip rectangle.
        // buffer x 256 is the middle of the target; 512 buffer pixels span rw / wide
        const float sx = rw / (512.0f * wide), sy = rh / 512.0f, x0 = rw * 0.5f - 256.0f * sx;
        auto draw_all = [&]() {
        size_t start = 0;
        while (start < nmain) {
            size_t end = start + 1;
            const HdTri& a = *order[start];
            while (end < nmain && order[end]->clip_l == a.clip_l && order[end]->clip_r == a.clip_r &&
                   order[end]->clip_t == a.clip_t && order[end]->clip_b == a.clip_b) end++;
            D3D11_RECT r = {(LONG)(x0 + a.clip_l * sx), (LONG)(a.clip_t * sy), (LONG)(x0 + (a.clip_r + 1) * sx), (LONG)((a.clip_b + 1) * sy)};
            if (a.clip_l <= 0 && a.clip_r >= 512) { r.left = 0; r.right = rw; }   // full-screen view: the whole width
            g_ctx->RSSetScissorRects(1, &r);
            g_ctx->Draw((UINT)((end - start) * 3), (UINT)(start * 3));
            start = end;
        }
        };
        draw_all();
        // the same polygons again, into the coverage target: no depth test, no texture
        g_ctx->OMSetRenderTargets(1, &g_rtv_cov, nullptr);
        g_ctx->OMSetDepthStencilState(g_dss_off, 0);
        g_ctx->PSSetShader(g_pscov, nullptr, 0);
        draw_all();
        // the stage carried on, into its own picture (no anti-aliasing: it only shows where nothing else is)
        if (ntri > nmain) {
            D3D11_RECT all = {0, 0, (LONG)rw, (LONG)rh};
            g_ctx->RSSetScissorRects(1, &all);
            ID3D11RenderTargetView* ertv[2] = {g_rtv_ext, g_rtv_extd};
            g_ctx->OMSetRenderTargets(2, ertv, g_dsv_ext);
            g_ctx->OMSetDepthStencilState(g_dss_3d, 0);
            g_ctx->PSSetShader(g_psext, nullptr, 0);
            g_ctx->Draw((UINT)((ntri - nmain) * 3), (UINT)(nmain * 3));
        }
        ID3D11ShaderResourceView* none[2] = {nullptr, nullptr};
        g_ctx->PSSetShaderResources(0, 2, none);
    }
    if (g_rt_samples > 1) {
        g_ctx->ResolveSubresource(g_rt_res, 0, g_rt_ms, 0, DXGI_FORMAT_B8G8R8A8_UNORM);
        g_ctx->ResolveSubresource(g_rt_st, 0, g_rt_st_ms, 0, DXGI_FORMAT_R32G32_FLOAT);
    } else {
        g_ctx->CopyResource(g_rt_res, g_rt_ms);
        g_ctx->CopyResource(g_rt_st, g_rt_st_ms);
    }

    // ---- composite into the picture area of the back buffer ----
    D3D11_VIEWPORT vp = {(float)vx, (float)vy, (float)vw, (float)vh, 0, 1};
    g_ctx->RSSetViewports(1, &vp);
    D3D11_RECT full = {vx, vy, vx + vw, vy + vh};
    g_ctx->RSSetScissorRects(1, &full);
    g_ctx->OMSetRenderTargets(1, &target, nullptr);
    g_ctx->OMSetDepthStencilState(g_dss_off, 0);
    g_ctx->IASetInputLayout(nullptr);
    g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g_ctx->VSSetShader(g_vsfs, nullptr, 0);
    g_ctx->PSSetShader(g_pscomp, nullptr, 0);
    ID3D11ShaderResourceView* srvs[7] = {g_srv_below, g_srv_over, g_srv_res, g_srv_cov, g_srv_st, g_srv_ext, g_srv_extd};
    g_ctx->PSSetShaderResources(0, 7, srvs);
    ID3D11SamplerState* samps[3] = {g_samp_point, g_samp_linear, g_samp_linear_clamp};
    g_ctx->PSSetSamplers(0, 3, samps);
    g_ctx->PSSetConstantBuffers(0, 1, &g_cb);
    g_ctx->Draw(3, 0);
    ID3D11ShaderResourceView* none[7] = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
    g_ctx->PSSetShaderResources(0, 7, none);
    timer_end(timer);
    fe_perf_note_hd(g_rt_w, g_rt_h, g_rt_samples, g_last_gpu_ms);
    return true;
}

// Whether the last frame was drawn here: video.cpp then needn't draw the 3D the old way (see video3d_set_software).
bool g_hd_drew = false;
bool hd_draw(ID3D11RenderTargetView* target, int vx, int vy, int vw, int vh) {
    g_hd_drew = hd_draw_frame(target, vx, vy, vw, vh);
    return g_hd_drew;
}

} // namespace

bool hd3d_drew_last_frame(void) { return g_hd_drew; }

float video_wide_factor(void) { return g_wide_factor; }
void video_set_wide_factor(float k) { g_wide_factor = k; }

void hd3d_install(void) { fe_set_hd_draw(hd_draw); }
