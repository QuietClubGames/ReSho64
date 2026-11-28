// Hand-written replacements for functions that use CPU control instructions.
// N64Recomp skips these (see [patches] ignored in sams64.toml), so the runtime provides them
// (runtime/kernel.cpp). tools/find_kernel_funcs.py lists which functions need this.
#ifndef SAMS64_KERNEL_H
#define SAMS64_KERNEL_H

#include "recomp.h"

#ifdef __cplusplus
extern "C" {
#endif

// Game code
void func_800C9F90(uint8_t* rdram, recomp_context* ctx); // write a TLB entry from a table row
void func_800CA018(uint8_t* rdram, recomp_context* ctx); // set cache mode
void func_800CA03C(uint8_t* rdram, recomp_context* ctx); // invalidate caches + set cache mode
void func_800CA09C(uint8_t* rdram, recomp_context* ctx); // flush data cache
void func_800CA0E0(uint8_t* rdram, recomp_context* ctx); // flush instruction cache
void func_800CA124(uint8_t* rdram, recomp_context* ctx); // flush caches + set cache mode

// Wrapped, not replaced (sams64.toml: renamed): the original is func_800C709C_recomp.
void func_800C709C(uint8_t* rdram, recomp_context* ctx); // is this bounding box on screen? (stage pieces)
void func_800C709C_recomp(uint8_t* rdram, recomp_context* ctx);

// BIOS service routines
void func_9FC08100(uint8_t* rdram, recomp_context* ctx); // write a TLB entry
void func_9FC09300(uint8_t* rdram, recomp_context* ctx); // cache mode + TLB setup + fb control
void func_9FC09B04(uint8_t* rdram, recomp_context* ctx); // set cache mode
void func_9FC09B24(uint8_t* rdram, recomp_context* ctx); // flush caches + set cache mode

#ifdef __cplusplus
}
#endif

#endif
