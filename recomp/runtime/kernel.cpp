// Hand-written versions of the functions that use CPU control instructions N64Recomp can't
// translate (listed as "ignored" in sams64.toml). Each one mirrors the original MIPS code.
// Addresses are for Samurai Shodown 64 (MAME set sams64).
#include <cstdio>
#include "kernel.h"
#include "hw.h"
#include "netplay.h"
#include <cstring>
#include <cstdlib>

extern "C" {

// 800C9F90: write one TLB entry from a table row at a0:
//   [0] flag bits added to both EntryLo values, [4] index, [8] page mask, [0xC] virtual address
//   (EntryHi, masked to 0xFFFFE000), [0x10] / [0x14] physical address of the even / odd page.
//   EntryLo = ((phys >> 6) & 0x07FFFFC0) + flags.
// It saves t0-t3 but "restores" t3 and t2 from a0+0x2C / a0+0x28 rather than the stack; kept as is.
void func_800C9F90(uint8_t* rdram, recomp_context* ctx) {
    (void)rdram;
    const gpr t0 = ctx->r8, t1 = ctx->r9;
    const uint32_t index = (uint32_t)MEM_W(0x04, ctx->r4);
    const uint32_t mask  = (uint32_t)MEM_W(0x08, ctx->r4);
    const uint32_t va    = (uint32_t)MEM_W(0x0C, ctx->r4) & 0xFFFFE000u;
    const uint32_t phys0 = (uint32_t)MEM_W(0x10, ctx->r4) & 0xFFFFF000u;
    const uint32_t phys1 = (uint32_t)MEM_W(0x14, ctx->r4) & 0xFFFFF000u;
    hw_tlb_write(index, mask, va, phys0, phys1);
    ctx->r11 = MEM_W(0x2C, ctx->r4);
    ctx->r10 = MEM_W(0x28, ctx->r4);
    ctx->r9 = t1;
    ctx->r8 = t0;
}

// 800CA018: set the cache mode in Config. Caches don't exist in the recomp: nothing to do
// (the original leaves the new Config value in a0).
void func_800CA018(uint8_t* rdram, recomp_context* ctx) { (void)rdram; (void)ctx; }

// 800CA03C: invalidate both caches and set the cache mode. Leaves a0 = a1 = 0x80002000, a2 = 0x10.
void func_800CA03C(uint8_t* rdram, recomp_context* ctx) {
    (void)rdram;
    ctx->r4 = (gpr)(int32_t)0x80002000u;
    ctx->r5 = (gpr)(int32_t)0x80002000u;
    ctx->r6 = 0x10;
}

// 800CA09C, 800CA0E0, 800CA124: flush the data cache / the instruction cache / both with the
// cache mode set. They save and restore the registers they use. Nothing to do.
void func_800CA09C(uint8_t* rdram, recomp_context* ctx) { (void)rdram; (void)ctx; }
void func_800CA0E0(uint8_t* rdram, recomp_context* ctx) { (void)rdram; (void)ctx; }
void func_800CA124(uint8_t* rdram, recomp_context* ctx) { (void)rdram; (void)ctx; }

// 800C709C: is a bounding box on screen? The stage is drawn piece by piece (func_800CCF70), and each piece is
// left out unless this says its box reaches into the screen. The screen's edges for that test are four
// floats in the game's view record ([gp + 0xF50]): +0x154 and +0x158 the top and bottom, +0x15C and +0x160
// the left and right (in a fight about -239 and +239: the 512-pixel screen, less the camera's zoom).
// In widescreen the picture shows more at the sides than the arcade screen did, so pieces there were
// missing until the camera turned far enough to bring them inside those arcade edges. Here the left and
// right edges are moved out by the same factor as the picture for the length of the test, and put back:
// the game's own camera set-up reads the same four values and must not see the change.
// Online play: what gets drawn changes memory (the display lists), and the two players' memories must be
// the same whatever screens they have. So in an online game both copies use one fixed factor, wide enough
// for a 21:9 picture, instead of their own.
// SAMS64_WIDE_CULL=<factor> forces a factor (tests: an ordinary run to compare with an online one).
extern "C++" float video_wide_factor(void);
constexpr float NETPLAY_WIDE_CULL = 1.75f;      // (21:9) / (4:3)
void func_800C709C(uint8_t* rdram, recomp_context* ctx) {
    static const float forced = getenv("SAMS64_WIDE_CULL") ? (float)atof(getenv("SAMS64_WIDE_CULL")) : 0.0f;
    const float k = forced > 0.0f ? forced : netplay_active() ? NETPLAY_WIDE_CULL : video_wide_factor();
    if (k <= 1.001f) { func_800C709C_recomp(rdram, ctx); return; }
    const gpr view = (gpr)(int32_t)MEM_W(0xF50, ctx->r28);
    const uint32_t l0 = (uint32_t)MEM_W(0x15C, view), r0 = (uint32_t)MEM_W(0x160, view);
    float l, r;
    memcpy(&l, &l0, 4); memcpy(&r, &r0, 4);
    l *= k; r *= k;
    uint32_t l1, r1;
    memcpy(&l1, &l, 4); memcpy(&r1, &r, 4);
    MEM_W(0x15C, view) = l1; MEM_W(0x160, view) = r1;
    func_800C709C_recomp(rdram, ctx);
    MEM_W(0x15C, view) = l0; MEM_W(0x160, view) = r0;
}

// ---- BIOS service routines (BIOS 0x8000+) ----

// 9FC08100: write a TLB entry. a0 = virtual address (EntryHi), a1 = physical address of the
// even page (odd page = a1 + 16 MB), a2 = index, a3 = page mask.
//   EntryLo0 = (a1 >> 6) | 0x17 ; EntryLo1 = EntryLo0 + 0x40000
void func_9FC08100(uint8_t* rdram, recomp_context* ctx) {
    (void)rdram;
    uint32_t phys0 = (uint32_t)ctx->r5 & ~0xFFFu;
    ctx->r8 = (gpr)(int32_t)(uint32_t)ctx->r4;      // leaves t0 = a0, as the original does
    ctx->r10 = 0x40000;                              // t2
    hw_tlb_write((uint32_t)ctx->r6, (uint32_t)ctx->r7, (uint32_t)ctx->r4, phys0, phys0 + 0x01000000u);
}

// 9FC09300: turn caches on (Config, no-op here), map 4 TLB pairs, then write the
// framebuffer control bytes at 0xD0000000 = 01, [2] = 00, [3] = 02. Returns via t1 = ra.
void func_9FC09300(uint8_t* rdram, recomp_context* ctx) {
    gpr ra = ctx->r31;
    ctx->r9 = ra;                                    // t1
    ctx->r23 = 8;                                    // s7
    struct { uint32_t va, pa, index; } maps[] = {
        {0xC0000000u, 0x20000000u, 0}, {0xD0000000u, 0x30000000u, 1},
        {0xE0000000u, 0x60000000u, 4}, {0x60000000u, 0xC0000000u, 7},
    };
    for (auto& m : maps) {
        ctx->r4 = (gpr)(int32_t)m.va; ctx->r5 = (gpr)(int32_t)m.pa;
        ctx->r6 = m.index;            ctx->r7 = 0x01FFE000;
        func_9FC08100(rdram, ctx);
    }
    ctx->r12 = 2; ctx->r10 = (gpr)(int32_t)0xD0000000u; ctx->r11 = 1;
    MEM_B(0, ctx->r10) = 1;
    MEM_B(2, ctx->r10) = 0;
    MEM_B(3, ctx->r10) = 2;
    ctx->r31 = ra;
}

// 9FC09B04: set the cache mode in Config. Caches don't exist in the recomp: nothing to do.
void func_9FC09B04(uint8_t* rdram, recomp_context* ctx) { (void)rdram; (void)ctx; }

// 9FC09B24: invalidate/write back both caches, set the cache mode. Nothing to do.
void func_9FC09B24(uint8_t* rdram, recomp_context* ctx) { (void)rdram; (void)ctx; }

} // extern "C"
