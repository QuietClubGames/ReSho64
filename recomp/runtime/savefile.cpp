// Save states in files (savefile.h).
//
// What a file holds:
//   - a header: what it is, the game build it was made with (a fingerprint of the program's code: a state
//     only makes sense to the exact program that saved it), and where things were in that run;
//   - the PC side of the game: the registers and the native stack from run_game's frame down, as at the
//     moment of saving;
//   - the whole machine (savestate_machine).
// Loading puts the machine back, copies the native stack back into place and carries on from the saved
// registers: the program comes out of the save a second time, in the loading run, and the frame ends as it
// did when it was saved.
//
// Addresses. The native stack holds addresses: return addresses into the program, addresses on the stack
// itself, and addresses of the machine's memory. In another run those can all be elsewhere:
//   - the machine's memory is put at fixed addresses (pagestate.cpp), so it is normally in the same place;
//   - the program is linked to load at a fixed address (no ASLR), so it normally is too. (If Windows ever put
//     it elsewhere, a save is refused: the sound and I/O chips are kept as raw bytes, callbacks included.)
//   - the stack is wherever Windows (or Wine) puts it, so it usually moves.
// Whatever moved, every 8-byte word of the saved stack and registers that points into the old place is moved
// by the same distance. A stray number that happens to look like such an address is practically impossible
// (these are 64-bit addresses far above anything the game computes), and the stack is only ever moved as a
// whole, so the offsets inside it stay right.
//
// The capture is made in a function of its own (capture()), called from savefile_frame before anything that
// holds memory from the heap: what is on the stack at that point is the recompiled game, hw_events and the
// capture itself, none of which keeps heap pointers it uses after the capture.
#define NOMINMAX
#include <windows.h>

#include "savefile.h"
#include "savestate.h"
#include "netplay.h"
#include "pagestate.h"
#include "hw.h"
#include "frontend/frontend.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

extern "C" IMAGE_DOS_HEADER __ImageBase;

namespace {

constexpr char MAGIC[8] = {'R', 'E', 'S', 'H', 'O', '6', '4', 'S'};
constexpr uint32_t FORMAT = 1;

struct Header {
    char magic[8];
    uint32_t format, flags;          // flags: 1 = sound board left out (never, for files)
    uint64_t build;                  // fingerprint of the program's code
    uint64_t image_base, image_size;
    uint64_t stack_top, stack_lo;    // run_game's frame, and the lowest saved byte of the native stack
    uint32_t regions, stack_len;
    uint64_t machine_len;
    uint32_t extra_len, reserved;    // the front end's part (picture, date), stored as is right after this header
    uint64_t body_len, packed_len;   // the rest: regions table, registers, stack, machine; packed (lz_pack)
};

uintptr_t g_stack_top = 0;          // run_game's frame (savefile_set_stack_top)
void (*g_extra_fn)(std::vector<uint8_t>&) = nullptr;
bool (*g_hold_fn)(void) = nullptr;

// A small LZ77 packer (the LZ4 idea: literals and back-references with a 64 KB window). A state is mostly
// zeros and repeats: 25 MB packs to 1-3 MB in a fraction of a second.
std::vector<uint8_t> lz_pack(const uint8_t* src, size_t n) {
    std::vector<uint8_t> out;
    out.reserve(n / 4 + 64);
    std::vector<uint32_t> table(1 << 16, 0xFFFFFFFFu);
    auto hash = [&](size_t at) { uint32_t v; memcpy(&v, src + at, 4); return (v * 2654435761u) >> 16; };
    auto put_len = [&](size_t len) { for (; len >= 255; len -= 255) out.push_back(255); out.push_back((uint8_t)len); };
    size_t anchor = 0, i = 0;
    while (i + 12 <= n) {
        const uint32_t h = hash(i), cand = table[h];
        table[h] = (uint32_t)i;
        if (cand != 0xFFFFFFFFu && i - cand <= 65535 && !memcmp(src + cand, src + i, 4)) {
            size_t m = 4;
            while (i + m < n && src[cand + m] == src[i + m]) m++;
            const size_t lit = i - anchor;
            out.push_back((uint8_t)((lit < 15 ? lit : 15) << 4 | (m - 4 < 15 ? m - 4 : 15)));
            if (lit >= 15) put_len(lit - 15);
            out.insert(out.end(), src + anchor, src + i);
            const size_t off = i - cand;
            out.push_back((uint8_t)off); out.push_back((uint8_t)(off >> 8));
            if (m - 4 >= 15) put_len(m - 4 - 15);
            i += m;
            anchor = i;
        } else i++;
    }
    const size_t lit = n - anchor;
    out.push_back((uint8_t)((lit < 15 ? lit : 15) << 4));
    if (lit >= 15) put_len(lit - 15);
    out.insert(out.end(), src + anchor, src + n);
    return out;
}

bool lz_unpack(const uint8_t* in, size_t n, std::vector<uint8_t>& out, size_t want) {
    out.resize(want);
    size_t i = 0, o = 0;
    auto get_len = [&](size_t len) -> size_t {
        if (len != 15) return len;
        for (;;) { if (i >= n) return SIZE_MAX; const uint8_t b = in[i++]; len += b; if (b != 255) return len; }
    };
    while (i < n) {
        const uint8_t tok = in[i++];
        const size_t lit = get_len(tok >> 4);
        if (lit == SIZE_MAX || lit > n - i || lit > want - o) return false;
        memcpy(out.data() + o, in + i, lit);
        i += lit; o += lit;
        if (i == n) break;                           // the last sequence has no back-reference
        if (n - i < 2) return false;
        const size_t off = in[i] | (size_t)in[i + 1] << 8;
        i += 2;
        size_t m = get_len(tok & 15);
        if (m == SIZE_MAX || !off || off > o) return false;
        m += 4;
        if (m > want - o) return false;
        for (size_t k = 0; k < m; k++, o++) out[o] = out[o - off];
    }
    return o == want;
}

std::string g_save_path, g_load_path;
int g_result = 0;
uint32_t g_results = 0;
std::string g_message;

void finish(int result, const std::string& msg) {
    g_result = result; g_results++; g_message = msg;
    fprintf(stderr, "[statefile] %s\n", msg.c_str());
}

const IMAGE_NT_HEADERS* nt() { return (const IMAGE_NT_HEADERS*)((const uint8_t*)&__ImageBase + __ImageBase.e_lfanew); }

uint64_t build_fingerprint() {
    static uint64_t h = 0;
    if (h) return h;
    h = 1469598103934665603ull;
    const IMAGE_NT_HEADERS* n = nt();
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(n);
    for (int i = 0; i < n->FileHeader.NumberOfSections; i++) {
        if (!(sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        const uint8_t* p = (const uint8_t*)&__ImageBase + sec[i].VirtualAddress;
        const size_t len = sec[i].Misc.VirtualSize & ~(size_t)7;
        for (size_t j = 0; j < len; j += 8) { uint64_t w; memcpy(&w, p + j, 8); h ^= w; h *= 1099511628211ull; }
    }
    h ^= sizeof(CONTEXT);
    return h ? h : 1;
}

// ---- the native side ----
alignas(16) CONTEXT g_cap;                   // registers at the capture
std::vector<uint8_t> g_cap_stack;            // native stack at the capture, from Rsp to run_game's frame
alignas(16) CONTEXT g_resume;                // a load carries on here
volatile bool g_resuming = false;
const uint8_t* g_copy_from = nullptr;
uint8_t* g_copy_to = nullptr;
size_t g_copy_len = 0;
alignas(16) uint8_t g_scratch_stack[1 << 16];

// Returns false after capturing, true when a load has just come back out of it.
__attribute__((noinline)) bool capture() {
    RtlCaptureContext(&g_cap);
    if (g_resuming) { g_resuming = false; return true; }
    const uintptr_t lo = (uintptr_t)g_cap.Rsp;
    g_cap_stack.assign((const uint8_t*)lo, (const uint8_t*)g_stack_top);
    return false;
}

__attribute__((noinline, noreturn)) void put_stack_back() {
    memcpy(g_copy_to, g_copy_from, g_copy_len);
    RtlRestoreContext(&g_resume, nullptr);
    __builtin_unreachable();
}

// ---- files ----
bool write_file(const std::string& path, const std::vector<uint8_t>& data) {
    const std::string tmp = path + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f) return false;
    const bool ok = fwrite(data.data(), 1, data.size(), f) == data.size();
    if (fclose(f) != 0 || !ok) { remove(tmp.c_str()); return false; }
    if (!MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) { remove(tmp.c_str()); return false; }
    return true;
}

bool read_file(const std::string& path, std::vector<uint8_t>& out) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    out.resize(n > 0 ? (size_t)n : 0);
    const bool ok = n > 0 && fread(out.data(), 1, out.size(), f) == out.size();
    fclose(f);
    return ok;
}

template <class T> void put(std::vector<uint8_t>& b, const T& v) { const uint8_t* p = (const uint8_t*)&v; b.insert(b.end(), p, p + sizeof v); }

void do_save(void* ctx) {
    // capture() has just run (savefile_frame): g_cap and g_cap_stack are this frame's.
    std::vector<std::pair<uintptr_t, uintptr_t>> regions;
    hw_region_ranges(regions);
    std::vector<uint8_t> machine;
    StateIO io{machine, true};
    savestate_machine(io, ctx);
    machine.resize(io.pos);

    Header h = {};
    memcpy(h.magic, MAGIC, 8);
    h.format = FORMAT;
    h.build = build_fingerprint();
    h.image_base = (uintptr_t)&__ImageBase;
    h.image_size = nt()->OptionalHeader.SizeOfImage;
    h.stack_top = g_stack_top;
    h.stack_lo = (uintptr_t)g_cap.Rsp;
    h.regions = (uint32_t)regions.size();
    h.stack_len = (uint32_t)g_cap_stack.size();
    h.machine_len = machine.size();

    std::vector<uint8_t> body;
    body.reserve(regions.size() * 16 + sizeof(CONTEXT) + g_cap_stack.size() + machine.size());
    for (auto& r : regions) { put(body, (uint64_t)r.first); put(body, (uint64_t)r.second); }
    put(body, g_cap);
    body.insert(body.end(), g_cap_stack.begin(), g_cap_stack.end());
    body.insert(body.end(), machine.begin(), machine.end());
    machine.clear(); machine.shrink_to_fit();
    const std::vector<uint8_t> packed = lz_pack(body.data(), body.size());
    std::vector<uint8_t> extra;
    if (g_extra_fn) g_extra_fn(extra);
    h.extra_len = (uint32_t)extra.size();
    h.body_len = body.size();
    h.packed_len = packed.size();

    std::vector<uint8_t> out;
    out.reserve(sizeof h + extra.size() + packed.size());
    put(out, h);
    out.insert(out.end(), extra.begin(), extra.end());
    out.insert(out.end(), packed.begin(), packed.end());
    // (the log also says how much of the native stack the frame left: where in the recompiled code it ended)
    fprintf(stderr, "[statefile] frame %u: %u bytes of native stack, %zu KB in the file\n", hw_frame_number(),
            h.stack_len, out.size() / 1024);
    if (write_file(g_save_path, out)) finish(1, "Saved (frame " + std::to_string(hw_frame_number()) + ")");
    else finish(-1, "Could not write the save file");
}

// One address range that moved between the saving run and this one.
struct Move { uintptr_t lo, hi; intptr_t by; };

void relocate(uint64_t& v, const std::vector<Move>& moves) {
    for (const Move& m : moves)
        if (v >= m.lo && v < m.hi) { v += m.by; return; }
}

// Checks the file, puts the machine back and carries on in the saved frame. Returns only if the file can't be
// used (the game is then untouched).
void do_load(void* ctx) {
    std::vector<uint8_t> file;
    if (!read_file(g_load_path, file)) return finish(-1, "No save there");
    Header h;
    if (file.size() < sizeof h) return finish(-1, "The save file is damaged");
    memcpy(&h, file.data(), sizeof h);
    if (memcmp(h.magic, MAGIC, 8) || h.format != FORMAT) return finish(-1, "Not a save file for this game");
    if (h.build != build_fingerprint()) return finish(-1, "This save is from another version of the game");
    std::vector<std::pair<uintptr_t, uintptr_t>> regions;
    hw_region_ranges(regions);
    const size_t need = (size_t)h.regions * 16 + sizeof(CONTEXT) + h.stack_len + h.machine_len;
    if (h.regions != regions.size() || h.body_len != need || file.size() != sizeof h + h.extra_len + h.packed_len ||
        h.stack_lo + h.stack_len != h.stack_top || h.flags)
        return finish(-1, "The save file is damaged");
    {
        std::vector<uint8_t> body;
        if (!lz_unpack(file.data() + sizeof h + h.extra_len, h.packed_len, body, h.body_len)) return finish(-1, "The save file is damaged");
        file.swap(body);
    }
    const uint8_t* p = file.data();

    // What moved since the saving run. The stack: run_game's frame is the anchor; addresses a little above
    // it (the frames that called run_game) move with it too.
    std::vector<Move> moves;
    for (uint32_t i = 0; i < h.regions; i++) {
        uint64_t data, size;
        memcpy(&data, p + i * 16, 8); memcpy(&size, p + i * 16 + 8, 8);
        if (size != regions[i].second) return finish(-1, "The save file is damaged");
        if (data != regions[i].first) moves.push_back({(uintptr_t)data, (uintptr_t)(data + size + 1), (intptr_t)(regions[i].first - data)});
    }
    p += (size_t)h.regions * 16;
    const uintptr_t image = (uintptr_t)&__ImageBase;
    if (h.image_size != nt()->OptionalHeader.SizeOfImage) return finish(-1, "This save is from another version of the game");
    if (h.image_base != image) return finish(-1, "This save can't be loaded here (the program moved)");
    const uintptr_t top = g_stack_top;
    const intptr_t stack_by = (intptr_t)(top - h.stack_top);
    if (stack_by) moves.push_back({(uintptr_t)(h.stack_lo - 0x10000), (uintptr_t)(h.stack_top + 0x40000), stack_by});
    const uintptr_t new_lo = h.stack_lo + stack_by;

    // Room on this thread's stack: the saved frames must fit above its end (with some to spare), and the
    // pages are touched from the top down first so Windows commits them (a stack grows one guard page at a
    // time).
    const uintptr_t stack_end = *(const uintptr_t*)((const uint8_t*)NtCurrentTeb() + 0x1478);   // DeallocationStack
    if (!stack_end || new_lo < stack_end + 0x20000) return finish(-1, "This save can't be loaded here (stack)");
    {
        const uintptr_t here = (uintptr_t)__builtin_frame_address(0);
        for (uintptr_t a = (here & ~(uintptr_t)0xFFF) - 0x1000; a + 0x1000 > new_lo - 0x2000; a -= 0x1000) (void)*(volatile uint8_t*)a;
    }

    alignas(16) static CONTEXT c;
    memcpy(&c, p, sizeof c);
    p += sizeof c;
    static std::vector<uint8_t> stack;
    stack.assign(p, p + h.stack_len);
    p += h.stack_len;
    if (!moves.empty()) {
        for (size_t i = 0; i + 8 <= stack.size(); i += 8) { uint64_t v; memcpy(&v, &stack[i], 8); relocate(v, moves); memcpy(&stack[i], &v, 8); }
        for (DWORD64* r : {&c.Rax, &c.Rcx, &c.Rdx, &c.Rbx, &c.Rsp, &c.Rbp, &c.Rsi, &c.Rdi, &c.R8, &c.R9, &c.R10, &c.R11,
                           &c.R12, &c.R13, &c.R14, &c.R15, &c.Rip})
            relocate(*(uint64_t*)r, moves);
        M128A* x = &c.Xmm0;
        for (int i = 0; i < 16; i++) { relocate(*(uint64_t*)&x[i].Low, moves); relocate(*(uint64_t*)&x[i].High, moves); }
    }
    if ((uintptr_t)c.Rsp != new_lo) return finish(-1, "The save file is damaged");

    // From here on the game is replaced.
    std::vector<uint8_t> machine(p, p + h.machine_len);
    StateIO io{machine, false};
    savestate_machine(io, ctx);
    file.clear(); file.shrink_to_fit(); machine.clear(); machine.shrink_to_fit();   // (this frame is about to vanish)
    g_resume = c;
    g_copy_from = stack.data();
    g_copy_to = (uint8_t*)new_lo;
    g_copy_len = stack.size();
    g_resuming = true;
    g_load_path.clear();
    const uintptr_t stop = (((uintptr_t)(g_scratch_stack + sizeof g_scratch_stack)) & ~(uintptr_t)15) - 64;
    __asm__ volatile("movq %0, %%rsp\n\tcallq *%1" : : "r"(stop), "r"(&put_stack_back) : "memory");
    __builtin_unreachable();
}

// Tests: SAMS64_STATEFILE=save:N:path or load:N:path (several, separated by ';') at the end of frame N,
// each once, the first due one per frame.
void test_requests() {
    static std::vector<std::pair<uint32_t, std::string>> list;   // second = "s"/"l" + path
    static bool parsed = false;
    if (!parsed) {
        parsed = true;
        if (const char* e = getenv("SAMS64_STATEFILE")) {
            std::string s = e;
            size_t at = 0;
            while (at < s.size()) {
                size_t end = s.find(';', at);
                if (end == std::string::npos) end = s.size();
                const std::string item = s.substr(at, end - at);
                const size_t c1 = item.find(':'), c2 = c1 == std::string::npos ? c1 : item.find(':', c1 + 1);
                if (c2 != std::string::npos)
                    list.push_back({(uint32_t)strtoul(item.c_str() + c1 + 1, nullptr, 10), item.substr(0, 1) + item.substr(c2 + 1)});
                at = end + 1;
            }
        }
    }
    for (auto& [frame, what] : list)      // each one once (a load can bring frame N round again)
        if (frame == hw_frame_number() && !what.empty()) {
            if (what[0] == 's') savefile_request_save(what.substr(1));
            else savefile_request_load(what.substr(1));
            what.clear();
            break;
        }
}

} // namespace

void savefile_set_extra(void (*fn)(std::vector<uint8_t>& out)) { g_extra_fn = fn; }
void savefile_set_stack_top(void* top) { g_stack_top = (uintptr_t)top; }
void savefile_set_hold(bool (*fn)(void)) { g_hold_fn = fn; }

int savefile_peek(const std::string& path, std::vector<uint8_t>& extra) {
    extra.clear();
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return SAVEFILE_NONE;
    Header h;
    int r = SAVEFILE_DAMAGED;
    if (fread(&h, sizeof h, 1, f) == 1 && !memcmp(h.magic, MAGIC, 8) && h.format == FORMAT && h.extra_len < (16u << 20)) {
        extra.resize(h.extra_len);
        if (fread(extra.data(), 1, extra.size(), f) == extra.size()) r = h.build == build_fingerprint() ? SAVEFILE_OK : SAVEFILE_OTHER_VERSION;
        else extra.clear();
    }
    fclose(f);
    return r;
}

void savefile_request_save(const std::string& path) { g_save_path = path; }
void savefile_request_load(const std::string& path) { g_load_path = path; }
bool savefile_busy(void) { return !g_save_path.empty() || !g_load_path.empty(); }
int savefile_last_result(void) { return g_result; }
uint32_t savefile_result_count(void) { return g_results; }
const char* savefile_message(void) { return g_message.c_str(); }

void savefile_frame(void* ctx) {
    test_requests();
    if (g_save_path.empty() && g_load_path.empty()) return;
    if (netplay_active() || savestate_without_sound() || savestate_pages_separate()) {
        g_save_path.clear(); g_load_path.clear();
        return finish(-1, "Save states are off during online play");
    }
    // A save, then a load (both can be asked for at once: undo keeps the game from before a load). Then, if the
    // front end's menu is open, it carries on here (g_hold_fn) until it wants another save or load, or closes.
    do {
        if (!g_save_path.empty()) {
            if (capture()) {   // a load came back out here: the frame ends as it did when it was saved
                g_save_path.clear(); g_load_path.clear();
                fe_stall_end();
                return finish(2, "Loaded (frame " + std::to_string(hw_frame_number()) + ")");
            }
            do_save(ctx);
            g_save_path.clear();
        }
        if (!g_load_path.empty()) {
            do_load(ctx);   // returns only if the file couldn't be used
            g_load_path.clear();
        }
    } while (g_hold_fn && g_hold_fn() && savefile_busy());
}
