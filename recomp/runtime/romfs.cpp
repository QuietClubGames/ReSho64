// ROM files from the player's own zips: see romfs.h. A small zip reader (stored and Deflate entries, the two kinds
// MAME sets use) and a Deflate decoder (RFC 1951), written for this; no outside library.
#include "romfs.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>

namespace {

// ---------------------------------------------------------------- Deflate
constexpr int FAST = 10;                       // codes up to this long decode with one table look-up

struct Huff {
    uint16_t fast[1 << FAST];                  // (length << 12) | symbol, 0 = longer code
    uint16_t count[16];                        // codes of each length
    uint16_t symbol[320];                      // symbols in code order
};

bool build(Huff& h, const uint8_t* len, int n) {
    memset(h.count, 0, sizeof h.count);
    memset(h.fast, 0, sizeof h.fast);
    for (int i = 0; i < n; i++) h.count[len[i]]++;
    h.count[0] = 0;
    uint16_t offs[16];
    offs[1] = 0;
    for (int i = 1; i < 15; i++) offs[i + 1] = offs[i] + h.count[i];
    for (int i = 0; i < n; i++)
        if (len[i]) h.symbol[offs[len[i]]++] = (uint16_t)i;
    // canonical codes, for the fast table (Deflate sends a code's top bit first: index by the bits reversed)
    uint32_t code = 0;
    int k = 0;
    for (int l = 1; l <= FAST; l++) {
        for (int j = 0; j < h.count[l]; j++, k++, code++) {
            uint32_t rev = 0;
            for (int b = 0; b < l; b++) rev |= ((code >> b) & 1) << (l - 1 - b);
            for (uint32_t f = rev; f < (1u << FAST); f += 1u << l) h.fast[f] = (uint16_t)(l << 12 | h.symbol[k]);
        }
        code <<= 1;
    }
    return true;
}

struct Inflater {
    const uint8_t* in; size_t pos, size;
    uint8_t* out; size_t at, cap;
    uint64_t bits = 0; int nbits = 0;
    bool bad = false;

    void refill() {
        while (nbits <= 56) {
            uint64_t b = 0;
            if (pos < size) b = in[pos];
            else if (pos > size + 8) { bad = true; return; }  // far past the end: damaged data
            pos++;
            bits |= b << nbits;
            nbits += 8;
        }
    }
    uint32_t get(int n) {
        if (nbits < n) refill();
        uint32_t v = (uint32_t)(bits & ((1ull << n) - 1));
        bits >>= n; nbits -= n;
        return v;
    }
    int decode(const Huff& h) {
        if (nbits < 15) refill();
        uint16_t e = h.fast[bits & ((1u << FAST) - 1)];
        if (e) { bits >>= e >> 12; nbits -= e >> 12; return e & 0xFFF; }
        int code = 0, first = 0, index = 0;    // a longer code: one bit at a time
        for (int l = 1; l <= 15; l++) {
            code |= (int)((bits >> (l - 1)) & 1);
            int c = h.count[l];
            if (code - c < first) { bits >>= l; nbits -= l; return h.symbol[index + (code - first)]; }
            index += c; first += c; first <<= 1; code <<= 1;
        }
        bad = true;
        return 0;
    }

    bool stored() {
        int drop = nbits & 7;                  // to the byte boundary, then hand the whole bytes back
        bits >>= drop; nbits -= drop;
        pos -= nbits / 8; bits = 0; nbits = 0;
        if (pos + 4 > size) return false;
        uint32_t len = in[pos] | in[pos + 1] << 8, nlen = in[pos + 2] | in[pos + 3] << 8;
        pos += 4;
        if ((len ^ 0xFFFF) != nlen || pos + len > size || at + len > cap) return false;
        memcpy(out + at, in + pos, len);
        pos += len; at += len;
        return true;
    }

    bool codes(const Huff& lit, const Huff& dist) {
        static const uint16_t lbase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59,
                                           67, 83, 99, 115, 131, 163, 195, 227, 258};
        static const uint8_t lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        static const uint16_t dbase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513,
                                           769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
        static const uint8_t dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10,
                                         11, 11, 12, 12, 13, 13};
        for (;;) {
            int s = decode(lit);
            if (bad) return false;
            if (s < 256) {
                if (at >= cap) return false;
                out[at++] = (uint8_t)s;
            } else if (s == 256) {
                return true;
            } else {
                s -= 257;
                if (s >= 29) return false;
                size_t len = lbase[s] + get(lext[s]);
                int d = decode(dist);
                if (bad || d >= 30) return false;
                size_t back = dbase[d] + get(dext[d]);
                if (back > at || at + len > cap) return false;
                uint8_t* o = out + at;
                const uint8_t* from = o - back;
                if (back >= len) memcpy(o, from, len);
                else for (size_t i = 0; i < len; i++) o[i] = from[i];   // overlapping: a repeat
                at += len;
            }
        }
    }

    bool fixed() {
        static Huff lit, dist;
        static bool made = false;
        if (!made) {
            uint8_t l[288];
            for (int i = 0; i < 144; i++) l[i] = 8;
            for (int i = 144; i < 256; i++) l[i] = 9;
            for (int i = 256; i < 280; i++) l[i] = 7;
            for (int i = 280; i < 288; i++) l[i] = 8;
            build(lit, l, 288);
            uint8_t d[30];
            for (int i = 0; i < 30; i++) d[i] = 5;
            build(dist, d, 30);
            made = true;
        }
        return codes(lit, dist);
    }

    bool dynamic() {
        static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
        int nlen = get(5) + 257, ndist = get(5) + 1, ncode = get(4) + 4;
        if (nlen > 286 || ndist > 30) return false;
        uint8_t l[320] = {0};
        for (int i = 0; i < ncode; i++) l[order[i]] = (uint8_t)get(3);
        Huff lencode, lit, dist;
        build(lencode, l, 19);
        memset(l, 0, sizeof l);
        for (int i = 0; i < nlen + ndist;) {
            int s = decode(lencode);
            if (bad) return false;
            if (s < 16) { l[i++] = (uint8_t)s; continue; }
            int rep, v = 0;
            if (s == 16) { if (!i) return false; v = l[i - 1]; rep = 3 + get(2); }
            else if (s == 17) rep = 3 + get(3);
            else rep = 11 + get(7);
            if (i + rep > nlen + ndist) return false;
            while (rep--) l[i++] = (uint8_t)v;
        }
        if (!l[256]) return false;
        build(lit, l, nlen);
        build(dist, l + nlen, ndist);
        return codes(lit, dist);
    }

    bool run() {
        for (;;) {
            int last = get(1), type = get(2);
            bool ok = type == 0 ? stored() : type == 1 ? fixed() : type == 2 ? dynamic() : false;
            if (!ok || bad) return false;
            if (last) return at == cap;
        }
    }
};

bool inflate(const uint8_t* in, size_t in_size, uint8_t* out, size_t out_size) {
    Inflater z{in, 0, in_size, out, 0, out_size};
    return z.run();
}

// ---------------------------------------------------------------- zips
struct Entry { uint16_t method; uint32_t csize, usize, local; };
struct Zip { bool read = false, ok = false; std::map<std::string, Entry> entries; };

uint16_t u16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
uint32_t u32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

bool read_at(FILE* f, uint64_t at, void* dst, size_t n) {
    return _fseeki64(f, (long long)at, SEEK_SET) == 0 && fread(dst, 1, n, f) == n;
}

void index_zip(const std::string& path, Zip& z) {
    z.read = true;
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return;
    _fseeki64(f, 0, SEEK_END);
    long long size = _ftelli64(f);
    size_t tail = (size_t)std::min<long long>(size, 65536 + 22);
    std::vector<uint8_t> t(tail);
    if (!read_at(f, (uint64_t)(size - (long long)tail), t.data(), tail)) { fclose(f); return; }
    long long eocd = -1;
    for (long long i = (long long)tail - 22; i >= 0; i--)
        if (u32(&t[(size_t)i]) == 0x06054b50) { eocd = i; break; }
    if (eocd < 0) { fclose(f); return; }
    uint32_t cd_size = u32(&t[(size_t)eocd + 12]), cd_at = u32(&t[(size_t)eocd + 16]);
    std::vector<uint8_t> cd(cd_size);
    if (!read_at(f, cd_at, cd.data(), cd_size)) { fclose(f); return; }
    fclose(f);
    for (size_t p = 0; p + 46 <= cd.size() && u32(&cd[p]) == 0x02014b50;) {
        size_t n = u16(&cd[p + 28]), e = u16(&cd[p + 30]), c = u16(&cd[p + 32]);
        if (p + 46 + n > cd.size()) break;
        Entry en{u16(&cd[p + 10]), u32(&cd[p + 20]), u32(&cd[p + 24]), u32(&cd[p + 42])};
        z.entries[std::string((const char*)&cd[p + 46], n)] = en;
        p += 46 + n + e + c;
    }
    z.ok = true;
}

bool read_entry(const std::string& path, const Entry& en, std::vector<uint8_t>& out) {
    if (en.method != 0 && en.method != 8) return false;
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    uint8_t h[30];
    bool ok = read_at(f, en.local, h, 30) && u32(h) == 0x04034b50;
    std::vector<uint8_t> packed;
    if (ok) {
        packed.resize(en.csize);
        ok = read_at(f, (uint64_t)en.local + 30 + u16(h + 26) + u16(h + 28), packed.data(), en.csize);
    }
    fclose(f);
    if (!ok) return false;
    if (en.method == 0) {
        if (en.csize != en.usize) return false;
        out.swap(packed);
        return true;
    }
    out.resize(en.usize);
    return inflate(packed.data(), packed.size(), out.data(), out.size());
}

// ---------------------------------------------------------------- the install's list (roms/zips.txt)
struct Where { std::string zip, entry; };
struct Dir { bool read = false; std::map<std::string, Where> files; std::map<std::string, Zip> zips; };
std::map<std::string, Dir> g_dirs;
std::mutex g_lock;

Dir& dir_for(const std::string& rom_dir) {
    Dir& d = g_dirs[rom_dir];
    if (d.read) return d;
    d.read = true;
    // one line per ROM file: "<set>/<file>" TAB "<zip in this folder>" TAB "<its name inside the zip>"
    FILE* f = fopen((rom_dir + "/zips.txt").c_str(), "rb");
    if (!f) return d;
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        std::string s = line;
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        size_t a = s.find('\t'), b = a == std::string::npos ? a : s.find('\t', a + 1);
        if (b == std::string::npos || s[0] == '#') continue;
        d.files[s.substr(0, a)] = {s.substr(a + 1, b - a - 1), s.substr(b + 1)};
    }
    fclose(f);
    return d;
}

// "<rom_dir>/<set>/<file>" -> rom_dir and "<set>/<file>"
bool split(const std::string& path, std::string& rom_dir, std::string& key) {
    std::string p = path;
    for (char& c : p) if (c == '\\') c = '/';
    size_t f = p.rfind('/');
    if (f == std::string::npos || f == 0) return false;
    size_t s = p.rfind('/', f - 1);
    if (s == std::string::npos) return false;
    rom_dir = p.substr(0, s);
    key = p.substr(s + 1);
    return true;
}

bool from_disk(const std::string& path, std::vector<uint8_t>& out) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    _fseeki64(f, 0, SEEK_END);
    long long n = _ftelli64(f);
    _fseeki64(f, 0, SEEK_SET);
    out.resize((size_t)n);
    bool ok = fread(out.data(), 1, (size_t)n, f) == (size_t)n;
    fclose(f);
    return ok;
}

const Where* lookup(const std::string& path, Dir** dir_out, std::string* rom_dir_out) {
    std::string rom_dir, key;
    if (!split(path, rom_dir, key)) return nullptr;
    Dir& d = dir_for(rom_dir);
    auto it = d.files.find(key);
    if (it == d.files.end()) return nullptr;
    *dir_out = &d;
    *rom_dir_out = rom_dir;
    return &it->second;
}

} // namespace

bool romfs_read(const std::string& path, std::vector<uint8_t>& out) {
    if (from_disk(path, out)) return true;
    std::lock_guard<std::mutex> lock(g_lock);
    Dir* d; std::string rom_dir;
    const Where* w = lookup(path, &d, &rom_dir);
    if (!w) return false;
    std::string zpath = rom_dir + "/" + w->zip;
    Zip& z = d->zips[w->zip];
    if (!z.read) index_zip(zpath, z);
    auto it = z.entries.find(w->entry);
    if (!z.ok || it == z.entries.end()) {
        fprintf(stderr, "[roms] %s: %s is missing from %s\n", path.c_str(), w->entry.c_str(), zpath.c_str());
        return false;
    }
    if (!read_entry(zpath, it->second, out)) {
        fprintf(stderr, "[roms] %s: could not unpack %s from %s\n", path.c_str(), w->entry.c_str(), zpath.c_str());
        out.clear();
        return false;
    }
    return true;
}

bool romfs_exists(const std::string& path) {
    if (FILE* f = fopen(path.c_str(), "rb")) { fclose(f); return true; }
    std::lock_guard<std::mutex> lock(g_lock);
    Dir* d; std::string rom_dir;
    return lookup(path, &d, &rom_dir) != nullptr;
}
