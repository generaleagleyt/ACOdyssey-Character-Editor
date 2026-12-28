#include "dlcforge.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <thread>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <new>
#include <unordered_map>
#include <unordered_set>

#include "armourfit.h"
#include "forgeio.h"

namespace dlcforge {
namespace io {

// ---- The forge layout ---------------------------
constexpr char kOfficialKey[] = "datapc_patch_01.forge";  // the game's own patch: the header and GlobalMetaFile
constexpr wchar_t kOfficialFile[] = L"DataPC_patch_01.forge";
constexpr char kForgeMagic[8] = {'s', 'c', 'i', 'm', 'i', 't', 'a', 'r'};
constexpr size_t kDataHeaderAt = 0x0D;   // u64: the data header
constexpr size_t kFirstTable = 0x24;     // data header +0x24: the first file table
constexpr size_t kHeaderEnd = 0x41A;     // bytes 0..0x41A are the same in every Odyssey forge
constexpr size_t kTableAt = 0x446;       // our file table (one), then the index
constexpr size_t kIndexAt = 0x476;       // n x (u64 offset, u64 id, u32 size)
constexpr size_t kIndexRow = 20;
// A name entry's +4..+0B is a key of the file's own: no two of the game's files share one. A copy that kept its
// original's key took the original's place for the live hero when it was a gear-system table (test 35: copies of
// ArmorItems_Selector and the chain under it; the player's character handle never came). Every copy gets its own:
// FNV-1a 64 of kKeySalt + its id (u64 little-endian), as tools\build_dlc_forge.py does.
constexpr char kKeySalt[] = "HeroSwitch";  // the development name, kept: every DLC skin's id comes from it (tools/build_dlc_forge.py)
// An own line's copy (the gear skins') is also renamed: kOwnPrefix + the game's name, cut to the name field (test 37:
// own keys alone did not help; the game may find the gear system's tables by name). DLC copies keep their names.
constexpr char kOwnPrefix[] = "HS_";
constexpr char kMarkerName[] = "CharacterEditor_Forge";  // the marker record's name (kMarkerId)
constexpr unsigned kMaxFitThreads = 8;  // the armour fit's threads, at most
constexpr size_t kDataAlign = 0x10;
constexpr int kMaxTables = 100000;       // file tables followed per forge, at most

// A stored data file: blocks of magic, 7 bytes of fields (+2 = compression), u32 chunk count, per chunk (u32 raw,
// u32 packed), then per chunk u32 checksum + packed bytes (forge_read.py).
constexpr size_t kBlockHead = 19;
constexpr size_t kMinBlock = 27;
constexpr int kLz4 = 4, kLzo1x = 0, kFirstOodle = 5;  // compression kinds; 1-3: not seen in the game (refused)
constexpr wchar_t kOodleDll[] = L"oo2core_4_win64.dll";  // the game's own
constexpr int kOodleUnthreaded = 3;

// The load table (prefetch.py).
constexpr uint8_t kPrefetchFields[8] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x01};  // version 2, LZO1X, 1 chunk
constexpr size_t kPrefetchBlockRaw = 0x10000;
constexpr uint32_t kPrefetchSizeExtra = 0x20;
constexpr uint8_t kDepTail[3] = {0x01, 0x00, 0x00};

constexpr size_t kMaxFailureLines = 40;      // per kind, in the report
constexpr char kSharedGroupKey[] = "datapc_sharedgroup_00.forge";  // the mod skins' name entries come from these
constexpr char kGreeceKey[] = "datapc_acd_greece_dx11.forge";
constexpr wchar_t kSpillSuffix[] = L".mods";  // next to the new forge: the mod skins' files until it is written

// ---- Small helpers --------------------------------------------------------------------------------------------------
std::string Narrow(const std::wstring& w) {
    std::string s;
    for (wchar_t c : w) s += c < 128 ? static_cast<char>(c) : '?';
    return s;
}
std::string Lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}
std::string Hex(uint64_t v) {
    char b[24];
    std::snprintf(b, sizeof b, "%llX", static_cast<unsigned long long>(v));
    return b;
}
std::string LastError(const char* what) {
    char b[96];
    std::snprintf(b, sizeof b, "%s (Windows error %lu)", what, GetLastError());
    return b;
}
uint32_t U32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }
uint64_t U64(const uint8_t* p) { uint64_t v; std::memcpy(&v, p, 8); return v; }
void Put32(std::vector<uint8_t>& o, uint32_t v) { o.insert(o.end(), reinterpret_cast<uint8_t*>(&v), reinterpret_cast<uint8_t*>(&v) + 4); }
void Put64(std::vector<uint8_t>& o, uint64_t v) { o.insert(o.end(), reinterpret_cast<uint8_t*>(&v), reinterpret_cast<uint8_t*>(&v) + 8); }
void Set32(uint8_t* p, uint32_t v) { std::memcpy(p, &v, 4); }

// zlib.adler32(data, 0): Adler-32 started from 0 (the game's chunk checksums).
uint32_t Adler0(const uint8_t* p, size_t n) {
    uint32_t a = 0, b = 0;
    constexpr uint32_t kMod = 65521;
    while (n) {
        const size_t k = n < 5552 ? n : 5552;  // sums stay below 2^32 for this many bytes
        for (size_t i = 0; i < k; ++i) {
            a += p[i];
            b += a;
        }
        a %= kMod;
        b %= kMod;
        p += k;
        n -= k;
    }
    return (b << 16) | a;
}

// ---- The index (forge_index.read_index; make_preload_forge.entries) ------------------------------------------------
bool ReadIndex(const File& f, std::vector<IndexRow>& rows) {
    rows.clear();
    char magic[8];
    int64_t dh = 0, table = 0;
    if (!f.Read(0, 8, reinterpret_cast<uint8_t*>(magic)) || std::memcmp(magic, kForgeMagic, 8)) return false;
    if (!f.Get(kDataHeaderAt, dh) || dh < 0 || !f.Get(static_cast<uint64_t>(dh) + kFirstTable, table)) return false;
    std::vector<uint8_t> idx;
    for (int guard = 0; table > 0 && static_cast<uint64_t>(table) < f.Size() && guard < kMaxTables; ++guard) {
        int32_t n = 0;
        int64_t idxAt = 0, next = 0, namesAt = 0;
        if (!f.Get(table, n) || !f.Get(table + 8, idxAt) || !f.Get(table + 16, next) || !f.Get(table + 0x20, namesAt)) return false;
        if (n < 0 || idxAt < 0 || namesAt < 0 || static_cast<uint64_t>(n) * kIndexRow > f.Size()) return false;
        if (!f.Read(static_cast<uint64_t>(idxAt), static_cast<size_t>(n) * kIndexRow, idx)) return false;
        for (int32_t i = 0; i < n; ++i) {
            const uint8_t* r = idx.data() + static_cast<size_t>(i) * kIndexRow;
            IndexRow row;
            std::memcpy(&row.at, r, 8);
            row.id = U64(r + 8);
            int32_t size = 0;
            std::memcpy(&size, r + 16, 4);
            row.size = static_cast<uint32_t>(size);
            row.nameAt = static_cast<uint64_t>(namesAt) + kNameEntry * static_cast<uint64_t>(i);
            rows.push_back(row);
        }
        table = next;
    }
    return true;
}

// ---- Decoding ---------------------------------------------------------------------------------------------------------
using OodleDecompressFn = intptr_t (*)(const void*, intptr_t, void*, intptr_t, int, int, int, void*, intptr_t, void*, void*, void*,
                                       intptr_t, int);
OodleDecompressFn Oodle(const std::wstring& game) {
    static OodleDecompressFn fn = nullptr;
    if (fn) return fn;
    HMODULE m = GetModuleHandleW(kOodleDll);
    if (!m) m = LoadLibraryW((game + L"\\" + kOodleDll).c_str());
    if (m) fn = reinterpret_cast<OodleDecompressFn>(GetProcAddress(m, "OodleLZ_Decompress"));
    return fn;
}

// LZO1X (prefetch.lzo1x: enough for the game's tables and record headers).
void Lzo1x(const uint8_t* src, size_t n, size_t outLen, std::vector<uint8_t>& dst) {
    dst.clear();
    dst.reserve(outLen);
    size_t ip = 0;
    uint64_t state = 0;
    auto at = [&](size_t i) -> uint8_t {
        if (i >= n) throw Fail{"LZO1X: past the end of its data"};
        return src[i];
    };
    auto lit = [&](uint64_t count) {
        if (count > n - ip) throw Fail{"LZO1X: past the end of its data"};
        dst.insert(dst.end(), src + ip, src + ip + count);
        ip += static_cast<size_t>(count);
    };
    auto match = [&](uint64_t dist, uint64_t length) {
        if (dist == 0 || dist > dst.size()) throw Fail{"LZO1X: a match before the start"};
        if (dst.size() + length > outLen) throw Fail{"LZO1X: more bytes than it should give"};
        const size_t s = dst.size() - static_cast<size_t>(dist);
        for (uint64_t k = 0; k < length; ++k) dst.push_back(dst[s + static_cast<size_t>(k)]);
    };
    uint64_t t = at(0);
    if (t > 17) {
        ip = 1;
        lit(t - 17);
        state = t - 17 >= 4 ? 4 : t - 17;
    }
    while (ip < n) {
        t = src[ip++];
        if (t < 16) {
            if (state == 0) {
                if (t == 0) {
                    while (at(ip) == 0) {
                        t += 255;
                        ++ip;
                    }
                    t += 15 + at(ip);
                    ++ip;
                }
                lit(t + 3);
                state = 4;
                continue;
            }
            const uint64_t dist = (t >> 2) + (static_cast<uint64_t>(at(ip)) << 2) + (state < 4 ? 1 : 2049);
            ++ip;
            match(dist, state < 4 ? 2 : 3);
        } else {
            uint64_t length = 0, dist = 0;
            if (t >= 64) {
                length = (t >> 5) + 1;
                dist = ((t >> 2) & 7) + (static_cast<uint64_t>(at(ip)) << 3) + 1;
                ++ip;
            } else if (t >= 32) {
                length = t & 31;
                if (length == 0) {
                    while (at(ip) == 0) {
                        length += 255;
                        ++ip;
                    }
                    length += 31 + at(ip);
                    ++ip;
                }
                length += 2;
                const uint64_t v = at(ip) | (static_cast<uint64_t>(at(ip + 1)) << 8);
                ip += 2;
                dist = (v >> 2) + 1;
                t = v;
            } else {
                length = t & 7;
                const uint64_t hi = (t & 8) << 11;
                if (length == 0) {
                    while (at(ip) == 0) {
                        length += 255;
                        ++ip;
                    }
                    length += 7 + at(ip);
                    ++ip;
                }
                length += 2;
                const uint64_t v = at(ip) | (static_cast<uint64_t>(at(ip + 1)) << 8);
                ip += 2;
                dist = hi + (v >> 2);
                if (dist == 0) break;  // the end marker
                dist += 0x4000;
                t = v;
            }
            match(dist, length);
        }
        state = t & 3;
        lit(state);
    }
    if (dst.size() != outLen) throw Fail{"LZO1X: gave " + std::to_string(dst.size()) + " bytes, not " + std::to_string(outLen)};
}

// One plain LZ4 block (forge_read.lz4_block: the "play as" mods' chunks, written by AnvilToolkit).
void Lz4(const uint8_t* src, size_t n, size_t outLen, std::vector<uint8_t>& out) {
    out.clear();
    out.reserve(outLen);
    size_t i = 0;
    auto at = [&](size_t k) -> uint8_t {
        if (k >= n) throw Fail{"LZ4: past the end of its data"};
        return src[k];
    };
    while (i < n) {
        const uint8_t tok = src[i++];
        size_t lit = tok >> 4;
        if (lit == 15)
            for (;;) {
                const uint8_t b = at(i++);
                lit += b;
                if (b != 255) break;
            }
        if (lit > n - i || out.size() + lit > outLen) throw Fail{"LZ4: past the end"};
        out.insert(out.end(), src + i, src + i + lit);
        i += lit;
        if (i >= n) break;
        const size_t off = at(i) | (static_cast<size_t>(at(i + 1)) << 8);
        i += 2;
        size_t ml = tok & 15;
        if (ml == 15)
            for (;;) {
                const uint8_t b = at(i++);
                ml += b;
                if (b != 255) break;
            }
        ml += 4;
        if (off == 0 || off > out.size() || out.size() + ml > outLen) throw Fail{"LZ4: a match out of range"};
        const size_t s = out.size() - off;
        for (size_t k = 0; k < ml; ++k) out.push_back(out[s + k]);
    }
    if (out.size() != outLen) throw Fail{"LZ4: gave " + std::to_string(out.size()) + " bytes, not " + std::to_string(outLen)};
}

// The blocks of a stored data file (make_skins_forge.parse_tail); the bytes after them (end of the last) are its tail.
void ParseBlocks(const std::vector<uint8_t>& buf, std::vector<Block>& blocks) {
    blocks.clear();
    size_t p = 0;
    while (p + kMinBlock <= buf.size() && U64(buf.data() + p) == kBlockMagic) {
        Block b;
        b.start = p;
        std::memcpy(b.fields, buf.data() + p + 8, 7);
        const uint32_t n = U32(buf.data() + p + 15);
        if (n > (buf.size() - p - kBlockHead) / 8) throw Fail{"a block's chunk list is past the end"};
        size_t q = p + kBlockHead + 8ull * n;
        for (uint32_t i = 0; i < n; ++i) {
            Chunk c;
            c.raw = U32(buf.data() + p + kBlockHead + 8ull * i);
            c.packed = U32(buf.data() + p + kBlockHead + 8ull * i + 4);
            if (q + 4 > buf.size() || c.packed > buf.size() - q - 4) throw Fail{"a chunk is past the end"};
            c.check = U32(buf.data() + q);
            c.at = q + 4;
            q += 4 + static_cast<size_t>(c.packed);
            b.chunks.push_back(c);
        }
        b.end = q;
        blocks.push_back(std::move(b));
        p = q;
    }
    if (blocks.empty()) throw Fail{"no blocks"};
}

// A chunk's raw bytes, appended to out (make_skins_forge.unpack).
void Unpack(const std::wstring& game, const std::vector<uint8_t>& buf, const Block& b, const Chunk& c, std::vector<uint8_t>& out,
            std::vector<uint8_t>& scratch) {
    const uint8_t* src = buf.data() + c.at;
    if (c.raw == c.packed) {
        out.insert(out.end(), src, src + c.packed);
        return;
    }
    const int kind = b.fields[2];
    if (kind == kLz4 || kind == kLzo1x) {
        if (kind == kLz4) Lz4(src, c.packed, c.raw, scratch);
        else Lzo1x(src, c.packed, c.raw, scratch);
        out.insert(out.end(), scratch.begin(), scratch.end());
        return;
    }
    if (kind < kFirstOodle) throw Fail{"compression kind " + std::to_string(kind) + " (not one the game uses)"};
    const OodleDecompressFn oodle = Oodle(game);
    if (!oodle) throw Fail{"the game's Oodle (oo2core_4_win64.dll) is not there"};
    const size_t at = out.size();
    out.resize(at + c.raw);
    const intptr_t got = oodle(src, c.packed, out.data() + at, c.raw, 0, 0, 0, nullptr, 0, nullptr, nullptr, nullptr, 0, kOodleUnthreaded);
    if (got != static_cast<intptr_t>(c.raw)) throw Fail{"Oodle gave " + std::to_string(got) + " bytes, not " + std::to_string(c.raw)};
}

// ---- The id rewrite (make_skins_forge.reid_many) --------------------------------------------------------------------
// The stored file with every 8-byte occurrence of each mapped id replaced, in one pass, and `edit` (if any) made to its
// last block; chunks that change are stored uncompressed (every chunk an edit's range overlaps, as
// tools\retie\build_retie_forge.py), the rest copied, the tail kept. counts: occurrences per old id. head: block 0 as
// rewritten. An id found inside an edit's range is not an id (it is in the edited data) and is left as it is.
void Reid(const std::wstring& game, const std::vector<uint8_t>& buf, const Mapping& map, std::vector<uint8_t>& out,
          std::unordered_map<uint64_t, uint32_t>& counts, std::vector<uint8_t>& head, const Edit* edit) {
    std::vector<Block> blocks;
    ParseBlocks(buf, blocks);
    out.clear();
    counts.clear();
    head.clear();
    std::vector<uint8_t> whole, scratch;
    std::vector<size_t> hits, starts;
    for (size_t bi = 0; bi < blocks.size(); ++bi) {
        const Block& b = blocks[bi];
        whole.clear();
        starts.clear();
        for (const Chunk& c : b.chunks) {
            starts.push_back(whole.size());
            Unpack(game, buf, b, c, whole, scratch);
        }
        hits.clear();
        for (size_t i = 0; i + 8 <= whole.size(); ++i) {
            const uint64_t v = U64(whole.data() + i);
            if (v < map.low || v > map.high) continue;
            if (map.to.count(v)) hits.push_back(i);
        }
        size_t editAt = 0, editLen = 0;
        if (edit && bi + 1 == blocks.size() && !(*edit)(whole, editAt, editLen)) editLen = 0;
        if (editLen) {
            if (editAt > whole.size() || editLen > whole.size() - editAt) throw Fail{"an edit past the end of its block"};
            hits.erase(std::remove_if(hits.begin(), hits.end(), [&](size_t i) { return i < editAt + editLen && editAt < i + 8; }), hits.end());
        }
        if (hits.empty() && !editLen) {
            out.insert(out.end(), buf.begin() + static_cast<ptrdiff_t>(b.start), buf.begin() + static_cast<ptrdiff_t>(b.end));
            if (bi == 0) head = whole;
            continue;
        }
        for (size_t k = 1; k < hits.size(); ++k)
            if (hits[k] - hits[k - 1] < 8) throw Fail{"two ids to replace overlap"};
        std::vector<bool> touched(b.chunks.size(), false);
        auto touch = [&](size_t a, size_t n) {  // the chunks [a, a + n) overlaps
            size_t k = static_cast<size_t>(std::upper_bound(starts.begin(), starts.end(), a) - starts.begin()) - 1;
            for (; k < b.chunks.size() && starts[k] < a + n; ++k)
                if (a < starts[k] + b.chunks[k].raw) touched[k] = true;
        };
        for (size_t i : hits) {
            const uint64_t old = U64(whole.data() + i);
            const uint64_t neu = map.to.at(old);
            std::memcpy(whole.data() + i, &neu, 8);
            ++counts[old];
            touch(i, 8);
        }
        if (editLen) touch(editAt, editLen);
        Put64(out, kBlockMagic);
        out.insert(out.end(), b.fields, b.fields + 7);
        Put32(out, static_cast<uint32_t>(b.chunks.size()));
        for (size_t k = 0; k < b.chunks.size(); ++k) {
            Put32(out, touched[k] ? b.chunks[k].raw : b.chunks[k].raw);
            Put32(out, touched[k] ? b.chunks[k].raw : b.chunks[k].packed);
        }
        for (size_t k = 0; k < b.chunks.size(); ++k) {
            const Chunk& c = b.chunks[k];
            if (touched[k]) {
                const uint8_t* d = whole.data() + starts[k];
                Put32(out, Adler0(d, c.raw));
                out.insert(out.end(), d, d + c.raw);
            } else {
                Put32(out, c.check);
                out.insert(out.end(), buf.begin() + static_cast<ptrdiff_t>(c.at), buf.begin() + static_cast<ptrdiff_t>(c.at + c.packed));
            }
        }
        if (bi == 0) head = whole;
    }
    out.insert(out.end(), buf.begin() + static_cast<ptrdiff_t>(blocks.back().end), buf.end());
}

// ---- The load table (prefetch.py) -------------------------------------------------------------------------------------

void ReadTable(const std::vector<uint8_t>& buf, Table& out) {
    out.clear();
    if (buf.size() < 8) throw Fail{"the load table is too short"};
    const uint32_t n = U32(buf.data()), nb = U32(buf.data() + 4);
    if (static_cast<uint64_t>(n) * 16 > buf.size() - 8) throw Fail{"the load table's rows are past the end"};
    const size_t rows = buf.size() - 16ull * n;
    std::vector<uint8_t> stream, part;
    size_t p = 8;
    for (uint32_t k = 0; k < nb; ++k) {
        if (p + 8 + 28 > buf.size()) throw Fail{"the load table's blocks are past the end"};
        const uint32_t size = U32(buf.data() + p), raw = U32(buf.data() + p + 4);
        const size_t b = p + 8;
        if (U64(buf.data() + b) != kBlockMagic || std::memcmp(buf.data() + b + 8, kPrefetchFields, 8))
            throw Fail{"the load table has no block where one should be"};
        const uint32_t packed = U32(buf.data() + b + 16), raw2 = U32(buf.data() + b + 20);
        if (raw2 != raw || size != packed + kPrefetchSizeExtra) throw Fail{"the load table's block sizes do not agree"};
        if (packed > buf.size() - b - 28) throw Fail{"a load table block is past the end"};
        Lzo1x(buf.data() + b + 28, packed, raw, part);
        stream.insert(stream.end(), part.begin(), part.end());
        p = b + 28 + packed;
    }
    if (p != rows) throw Fail{"the load table's blocks do not end where its rows start"};
    for (uint32_t k = 0; k < n; ++k) {
        const uint8_t* r = buf.data() + rows + 16ull * k;
        const uint64_t id = U64(r);
        const uint32_t length = U32(r + 8), off = U32(r + 12);
        if (static_cast<uint64_t>(off) + length > stream.size()) throw Fail{"a load table entry is past the end of its data"};
        out[id].assign(stream.begin() + off, stream.begin() + off + length);
    }
}

// An LZO1X stream that is one literal run, then the end marker (prefetch.lzo1x_literal).
void LzoLiteral(const uint8_t* data, size_t n, std::vector<uint8_t>& out) {
    out.clear();
    if (n == 0) {
        out = {0x11, 0x00, 0x00};
        return;
    }
    if (n <= 238) {
        out.push_back(static_cast<uint8_t>(n + 17));
    } else {
        out.push_back(0);
        size_t tt = n - 18;
        while (tt > 255) {
            out.push_back(0);
            tt -= 255;
        }
        out.push_back(static_cast<uint8_t>(tt));
    }
    out.insert(out.end(), data, data + n);
    out.insert(out.end(), {0x11, 0x00, 0x00});
}

std::vector<uint8_t> WriteTable(const Table& table) {
    std::vector<uint8_t> stream, rows;
    for (const auto& [id, e] : table) {
        Put64(rows, id);
        Put32(rows, static_cast<uint32_t>(e.size()));
        Put32(rows, static_cast<uint32_t>(stream.size()));
        stream.insert(stream.end(), e.begin(), e.end());
    }
    const size_t nb = stream.empty() ? 1 : (stream.size() + kPrefetchBlockRaw - 1) / kPrefetchBlockRaw;
    std::vector<uint8_t> out, packed;
    Put32(out, static_cast<uint32_t>(table.size()));
    Put32(out, static_cast<uint32_t>(nb));
    for (size_t k = 0; k < nb; ++k) {
        const size_t at = k * kPrefetchBlockRaw;
        const size_t raw = stream.empty() ? 0 : std::min(kPrefetchBlockRaw, stream.size() - at);
        LzoLiteral(stream.data() + at, raw, packed);
        Put32(out, static_cast<uint32_t>(packed.size()) + kPrefetchSizeExtra);
        Put32(out, static_cast<uint32_t>(raw));
        Put64(out, kBlockMagic);
        out.insert(out.end(), kPrefetchFields, kPrefetchFields + 8);
        Put32(out, static_cast<uint32_t>(packed.size()));
        Put32(out, static_cast<uint32_t>(raw));
        Put32(out, Adler0(packed.data(), packed.size()));
        out.insert(out.end(), packed.begin(), packed.end());
    }
    out.insert(out.end(), rows.begin(), rows.end());
    return out;
}

// A plain entry: the dependency ids (prefetch.encode).
std::vector<uint8_t> Encode(const std::vector<uint64_t>& deps) {
    std::vector<uint8_t> e;
    Put32(e, static_cast<uint32_t>(deps.size()) << 16);  // u16 0, u16 count
    for (uint64_t d : deps) {
        Put64(e, d);
        e.insert(e.end(), kDepTail, kDepTail + 3);
    }
    return e;
}

bool ParseHex(const std::string& s, uint64_t& v) {
    if (s.empty() || s.size() > 16) return false;
    v = 0;
    for (char c : s) {
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return false;
        v = (v << 4) | static_cast<uint64_t>(d);
    }
    return true;
}

// "datapc_patch_NN.forge" (NN two digits) -> NN, else -1; the same for "datapc_sharedgroup_00_patch_NN.forge".
int PatchNumber(const std::string& key, const char* prefix) {
    const size_t p = std::strlen(prefix);
    if (key.size() != p + 2 + 6 || key.compare(0, p, prefix) || key.compare(p + 2, 6, ".forge")) return -1;
    if (key[p] < '0' || key[p] > '9' || key[p + 1] < '0' || key[p + 1] > '9') return -1;
    return (key[p] - '0') * 10 + (key[p + 1] - '0');
}
constexpr char kPatchPrefix[] = "datapc_patch_";
constexpr char kGroupPatchPrefix[] = "datapc_sharedgroup_00_patch_";

struct Spot {
    int64_t at = 0;
    uint32_t size = 0;
    uint64_t nameAt = 0;
};

// A stored data file's last block, decoded.
void LastBlock(const std::wstring& game, const std::vector<uint8_t>& buf, std::vector<uint8_t>& out) {
    std::vector<Block> blocks;
    ParseBlocks(buf, blocks);
    out.clear();
    std::vector<uint8_t> scratch;
    for (const Chunk& c : blocks.back().chunks) Unpack(game, buf, blocks.back(), c, out, scratch);
}

// A line's words (spaces, tabs and the CR of CRLF between them).
std::vector<std::string> Words(const std::string& line) {
    std::vector<std::string> w;
    for (size_t i = 0; i < line.size();) {
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t' || line[i] == '\r')) ++i;
        size_t j = i;
        while (j < line.size() && line[j] != ' ' && line[j] != '\t' && line[j] != '\r') ++j;
        if (j > i) w.push_back(line.substr(i, j - i));
        i = j;
    }
    return w;
}

// The name entry's key of a file of Character Editor's own (kNameKeyAt): FNV-1a 64 of kKeySalt + its id.
uint64_t OwnKey(uint64_t id) {
    uint64_t h = 0xCBF29CE484222325ull;
    auto mix = [&h](uint8_t c) { h = (h ^ c) * 0x100000001B3ull; };
    for (size_t k = 0; k + 1 < sizeof kKeySalt; ++k) mix(static_cast<uint8_t>(kKeySalt[k]));
    for (int k = 0; k < 8; ++k) mix(static_cast<uint8_t>(id >> (8 * k)));
    return h;
}

// A file to put bytes aside in while the forge is made (Windows deletes it once closed, also when the game is closed
// in between).
class Spill {
public:
    ~Spill() {
        if (h_ != INVALID_HANDLE_VALUE) CloseHandle(h_);
    }
    bool Open(const std::wstring& path) {
        h_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE,
                         nullptr);
        return h_ != INVALID_HANDLE_VALUE;
    }
    uint64_t Size() const { return size_; }
    bool Write(const std::vector<uint8_t>& v) {
        for (size_t p = 0; p < v.size();) {
            const DWORD piece = static_cast<DWORD>(std::min(v.size() - p, kReadPiece));
            OVERLAPPED o{};
            o.Offset = static_cast<DWORD>(size_);
            o.OffsetHigh = static_cast<DWORD>(size_ >> 32);
            DWORD done = 0;
            if (!WriteFile(h_, v.data() + p, piece, &done, &o) || done != piece) return false;
            p += piece;
            size_ += piece;
        }
        return true;
    }
    bool Read(uint64_t at, size_t n, uint8_t* out) const {
        while (n) {
            const DWORD piece = static_cast<DWORD>(std::min(n, kReadPiece));
            OVERLAPPED o{};
            o.Offset = static_cast<DWORD>(at);
            o.OffsetHigh = static_cast<DWORD>(at >> 32);
            DWORD got = 0;
            if (!ReadFile(h_, out, piece, &got, &o) || got != piece) return false;
            at += piece;
            out += piece;
            n -= piece;
        }
        return true;
    }

private:
    HANDLE h_ = INVALID_HANDLE_VALUE;
    uint64_t size_ = 0;
};

}  // namespace io
using namespace io;

bool ReadRecipe(const std::wstring& path, Recipe& out, std::string& error) {
    out = Recipe{};
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) {
        error = "not there";
        return false;
    }
    std::string text;
    char buf[1 << 16];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) text.append(buf, n);
    std::fclose(f);
    std::unordered_map<uint64_t, size_t> at;
    std::vector<std::pair<uint64_t, std::vector<uint64_t>>> loads;
    size_t lineNo = 0;
    for (size_t p = 0; p < text.size();) {
        size_t e = text.find('\n', p);
        if (e == std::string::npos) e = text.size();
        const std::string line = text.substr(p, e - p);
        p = e + 1;
        ++lineNo;
        std::vector<std::string> w;
        for (size_t i = 0; i < line.size();) {
            while (i < line.size() && (line[i] == ' ' || line[i] == '\t' || line[i] == '\r')) ++i;
            size_t j = i;
            while (j < line.size() && line[j] != ' ' && line[j] != '\t' && line[j] != '\r') ++j;
            if (j > i) w.push_back(line.substr(i, j - i));
            i = j;
        }
        if (w.empty() || w[0][0] == ';') continue;
        bool ok = true;
        if (w[0] == "skin" && w.size() >= 5) {
            RecipeSkin s{w[1], w[2], 0, w[4]};
            for (size_t k = 5; k < w.size(); ++k) s.name += " " + w[k];
            ok = ParseHex(w[3], s.look);
            out.skins.push_back(s);
        } else if (w[0] == "copy" && w.size() >= 5) {
            RecipeCopy c;
            uint64_t cls = 0;
            ok = ParseHex(w[1], c.id) && ParseHex(w[2], c.game) && ParseHex(w[3], cls) && cls <= 0xFFFFFFFFull;
            c.cls = static_cast<uint32_t>(cls);
            c.forge = w[4];
            for (size_t k = 5; k < w.size() && ok; ++k) {
                uint64_t v = 0;
                ok = ParseHex(w[k], v);
                c.links.push_back(v);
            }
            if (ok && at.count(c.id)) ok = false;  // our tool never writes a copy twice
            if (ok) {
                at[c.id] = out.copies.size();
                out.copies.push_back(std::move(c));
            }
        } else if (w[0] == "own" && w.size() >= 5) {  // own <new> <game> <class> <forge> <old>=<new>...
            RecipeCopy c;
            uint64_t cls = 0;
            ok = ParseHex(w[1], c.id) && ParseHex(w[2], c.game) && ParseHex(w[3], cls) && cls <= 0xFFFFFFFFull;
            c.cls = static_cast<uint32_t>(cls);
            c.forge = w[4];
            c.own = true;
            for (size_t k = 5; k < w.size() && ok; ++k) {
                const size_t eq = w[k].find('=');
                uint64_t a = 0, b = 0;
                ok = eq != std::string::npos && ParseHex(w[k].substr(0, eq), a) && ParseHex(w[k].substr(eq + 1), b);
                c.links.push_back(a);
                c.to.push_back(b);
            }
            if (ok && at.count(c.id)) ok = false;
            if (ok) {
                at[c.id] = out.copies.size();
                out.copies.push_back(std::move(c));
            }
        } else if (w[0] == "gear" && w.size() >= 4) {  // gear <hero> <skin look> <gear look> <name>
            RecipeGear g;
            g.hero = w[1];
            ok = ParseHex(w[2], g.look) && ParseHex(w[3], g.gear);
            out.gears.push_back(g);
        } else if (w[0] == "custom" && w.size() >= 4) {  // custom <hero> <look> <name>: the custom hero (the skins list names it)
            uint64_t v = 0;
            ok = ParseHex(w[2], v);
        } else if (w[0] == "load" && w.size() >= 2) {
            uint64_t id = 0;
            std::vector<uint64_t> deps;
            ok = ParseHex(w[1], id);
            for (size_t k = 2; k < w.size() && ok; ++k) {
                uint64_t v = 0;
                ok = ParseHex(w[k], v);
                deps.push_back(v);
            }
            loads.emplace_back(id, std::move(deps));
        } else {
            ok = false;
        }
        if (!ok) {
            error = "line " + std::to_string(lineNo) + " is not a recipe line";
            return false;
        }
    }
    out.loads.assign(out.copies.size(), {});
    for (auto& [id, deps] : loads)  // a later line for the same copy wins (as a Python dict)
        if (auto it = at.find(id); it != at.end()) out.loads[it->second] = std::move(deps);
    return true;
}

bool ReadFitList(const std::wstring& path, FitList& out, std::string& error) {
    out = FitList{};
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) {
        error = "not there";
        return false;
    }
    std::string text;
    char buf[1 << 16];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) text.append(buf, n);
    std::fclose(f);
    size_t lineNo = 0;
    bool body = false;
    for (size_t p = 0; p < text.size();) {
        size_t e = text.find('\n', p);
        if (e == std::string::npos) e = text.size();
        const std::vector<std::string> w = Words(text.substr(p, e - p));
        p = e + 1;
        ++lineNo;
        if (w.empty() || w[0][0] == ';') continue;
        FitLine l;
        bool ok = w.size() >= 3 && ParseHex(w[1], l.id);
        if (ok) {
            l.forge = w[2];
            for (size_t k = 3; k < w.size(); ++k) l.name += (k > 3 ? " " : "") + w[k];
        }
        if (ok && w[0] == "body" && !body) {
            out.body = l;
            body = true;
        } else if (ok && w[0] == "fit") {
            out.meshes.push_back(l);
        } else {
            error = "line " + std::to_string(lineNo) + " is not a fit list line";
            return false;
        }
    }
    if (!body) {
        error = "no body line";
        return false;
    }
    return true;
}

std::vector<GameForge> GameForges(const std::wstring& game) {
    std::vector<std::wstring> folders{L""};
    {
        std::vector<std::wstring> dlc;
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((game + L"\\*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                const std::wstring n = fd.cFileName;
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || n.size() < 5 || _wcsnicmp(n.c_str(), L"dlc_", 4)) continue;
                bool digits = true;
                for (size_t i = 4; i < n.size(); ++i) digits = digits && n[i] >= L'0' && n[i] <= L'9';
                if (digits) dlc.push_back(n);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        std::sort(dlc.begin(), dlc.end());
        folders.insert(folders.end(), dlc.begin(), dlc.end());
    }
    std::vector<GameForge> out;
    std::unordered_set<std::string> seen;
    for (const std::wstring& sub : folders) {
        const std::wstring dir = sub.empty() ? game : game + L"\\" + sub;
        std::vector<GameForge> here;
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            const std::wstring n = fd.cFileName;
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || n.size() < 6 || _wcsicmp(n.c_str() + n.size() - 6, L".forge")) continue;
            GameForge g;
            g.path = dir + L"\\" + n;
            g.key = Lower(Narrow(n));
            g.rel = Narrow(sub.empty() ? n : sub + L"\\" + n);
            g.size = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
            g.time = (static_cast<uint64_t>(fd.ftLastWriteTime.dwHighDateTime) << 32) | fd.ftLastWriteTime.dwLowDateTime;
            here.push_back(g);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        std::sort(here.begin(), here.end(), [](const GameForge& a, const GameForge& b) { return a.path < b.path; });
        for (GameForge& g : here)
            if (seen.insert(g.key).second) out.push_back(std::move(g));
    }
    return out;
}

bool ForgeIds(const std::wstring& path, std::vector<uint64_t>& ids) {
    ids.clear();
    File f(path);
    std::vector<IndexRow> rows;
    if (!f.Ok() || !ReadIndex(f, rows)) return false;
    for (const IndexRow& r : rows) ids.push_back(r.id);
    return true;
}

Result Build(const Recipe& recipe, const Options& o) {
    Result res;
    res.copies = recipe.copies.size();
    bool created = false;  // the out file is ours to delete
    try {
        const std::vector<GameForge> list = GameForges(o.game);
        std::unordered_map<std::string, const GameForge*> forges, byRel;
        for (const GameForge& g : list) {
            forges[g.key] = &g;
            byRel[Lower(g.rel)] = &g;
        }
        if (o.slot < 2 || o.slot > 99) {
            res.error = "the slot must be DataPC_patch_02 to _99";
            return res;
        }
        char baseKey[40];
        std::snprintf(baseKey, sizeof baseKey, "datapc_patch_%02d.forge", o.slot - 1);
        if (!forges.count(baseKey)) {
            res.error = std::string("the chain has no ") + baseKey + " before our slot: the game would never read the forge";
            return res;
        }
        if (!forges.count(kOfficialKey)) {
            res.error = "the game's DataPC_patch_01.forge is not there";
            return res;
        }

        // 2. Where each record is served from: the patch forges that win over the recipe's forge (chain patches last).
        std::vector<const GameForge*> over;
        for (const GameForge& g : list) {
            const int n = PatchNumber(g.key, kPatchPrefix);
            if ((n > 1 && n < o.slot) || PatchNumber(g.key, kGroupPatchPrefix) >= 0) over.push_back(&g);
        }
        std::sort(over.begin(), over.end(), [](const GameForge* a, const GameForge* b) {
            const int ga = PatchNumber(a->key, kGroupPatchPrefix) >= 0 ? 0 : 1, gb = PatchNumber(b->key, kGroupPatchPrefix) >= 0 ? 0 : 1;
            return ga != gb ? ga < gb : a->key < b->key;
        });
        Mapping map;  // the "copy" lines' ids (the DLC copies), for every copy line
        std::unordered_set<uint64_t> wanted;
        for (const RecipeCopy& c : recipe.copies) {
            wanted.insert(c.game);
            if (c.own) continue;
            map.to[c.game] = c.id;
            map.low = std::min(map.low, c.game);
            map.high = std::max(map.high, c.game);
        }
        if (o.fit) {
            wanted.insert(o.fit->body.id);
            for (const FitLine& m : o.fit->meshes) wanted.insert(m.id);
        }
        std::unordered_map<uint64_t, const GameForge*> winner;
        std::vector<IndexRow> rows;
        for (const GameForge* g : over) {
            File f(g->path);
            if (!f.Ok() || !ReadIndex(f, rows)) continue;  // as forge_index: a forge it cannot read serves nothing
            for (const IndexRow& r : rows)
                if (wanted.count(r.id)) winner[r.id] = g;
        }
        std::vector<const GameForge*> source(recipe.copies.size(), nullptr);
        std::map<const GameForge*, std::unordered_map<uint64_t, Spot>> spots;  // forge -> wanted id -> first row
        for (size_t i = 0; i < recipe.copies.size(); ++i) {
            const RecipeCopy& c = recipe.copies[i];
            auto w = winner.find(c.game);
            if (w != winner.end()) source[i] = w->second;
            else if (auto r = byRel.find(Lower(c.forge)); r != byRel.end()) source[i] = r->second;
            if (source[i]) spots[source[i]][c.game] = Spot{-1, 0, 0};
        }
        auto sourceOf = [&](const FitLine& l) -> const GameForge* {
            if (auto w = winner.find(l.id); w != winner.end()) return w->second;
            if (auto r = byRel.find(Lower(l.forge)); r != byRel.end()) return r->second;
            return nullptr;
        };
        const GameForge* bodySource = o.fit ? sourceOf(o.fit->body) : nullptr;
        std::vector<const GameForge*> fitSource;
        if (o.fit) {
            if (bodySource) spots[bodySource][o.fit->body.id] = Spot{-1, 0, 0};
            for (const FitLine& m : o.fit->meshes) {
                fitSource.push_back(sourceOf(m));
                if (fitSource.back()) spots[fitSource.back()][m.id] = Spot{-1, 0, 0};
            }
        }
        for (auto& [g, want] : spots) {
            File f(g->path);
            if (!f.Ok() || !ReadIndex(f, rows)) continue;
            for (const IndexRow& r : rows)
                if (auto it = want.find(r.id); it != want.end() && it->second.at < 0) it->second = Spot{r.at, r.size, r.nameAt};
        }

        // The body the armour is fitted to.
        armourfit::BodyPtr body;
        std::string noFit;  // why there is no armour fit
        if (o.fit) {
            std::string why;
            if (!bodySource) {
                why = o.fit->body.forge + " is not installed";
            } else if (const Spot& s = spots[bodySource][o.fit->body.id]; s.at < 0) {
                why = bodySource->rel + " does not hold it";
            } else {
                File f(bodySource->path);
                std::vector<uint8_t> raw, last;
                if (!f.Ok() || !f.Read(static_cast<uint64_t>(s.at), s.size, raw)) {
                    why = "it could not be read from " + bodySource->rel;
                } else {
                    try {
                        LastBlock(o.game, raw, last);
                        body = armourfit::ReadBody(last, why);
                    } catch (const Fail& e) {
                        why = e.why;
                    }
                }
            }
            if (!body) noFit = "the body " + Hex(o.fit->body.id) + " (" + why + ")";
        }
        std::unordered_set<uint64_t> fitIds;
        if (body)
            for (const FitLine& m : o.fit->meshes) fitIds.insert(m.id);

        // 3. Each copy, re-id'd (a copy of a fit-list mesh fitted too).
        std::unordered_map<uint64_t, std::string> failed;  // new id -> why
        std::vector<uint64_t> failOrder;
        std::vector<std::vector<uint8_t>> stored(recipe.copies.size()), names(recipe.copies.size());
        std::vector<std::pair<std::string, size_t>> served;  // forge, copies read from it (first seen order)
        std::vector<uint8_t> buf, head;
        std::unordered_map<uint64_t, uint32_t> counts;
        std::unordered_map<const GameForge*, std::unique_ptr<File>> open;  // each source forge opened once
        auto fail = [&](uint64_t id, const std::string& why) {
            if (failed.emplace(id, why).second) failOrder.push_back(id);
        };
        for (size_t i = 0; i < recipe.copies.size(); ++i) {
            const RecipeCopy& c = recipe.copies[i];
            const GameForge* g = source[i];
            if (!g) {
                fail(c.id, c.forge + " is not installed");
                continue;
            }
            const Spot& s = spots[g][c.game];
            if (s.at < 0) {
                fail(c.id, g->rel + " does not hold " + Hex(c.game));
                continue;
            }
            std::unique_ptr<File>& fp = open[g];
            if (!fp) fp = std::make_unique<File>(g->path);
            const File& f = *fp;
            names[i].resize(kNameEntry);
            if (!f.Ok() || !f.Read(static_cast<uint64_t>(s.at), s.size, buf) || !f.Read(s.nameAt, kNameEntry, names[i].data())) {
                fail(c.id, Hex(c.game) + " in " + g->rel + " could not be read");
                continue;
            }
            {
                const uint64_t key = OwnKey(c.id);
                std::memcpy(names[i].data() + kNameKeyAt, &key, 8);
            }
            if (c.own) {
                uint8_t* field = names[i].data() + kNameAt;
                std::string name(kOwnPrefix);
                for (size_t k = 0; k < kNameEnd - kNameAt && field[k]; ++k) name.push_back(static_cast<char>(field[k]));
                name.resize(std::min(name.size(), kNameEnd - kNameAt - 1));
                std::memset(field, 0, kNameEnd - kNameAt);
                std::memcpy(field, name.data(), name.size());
            }
            Mapping ownMap;  // an own line's copy: its own links and its id only
            if (c.own) {
                ownMap.to[c.game] = c.id;
                for (size_t k = 0; k < c.links.size(); ++k) ownMap.to[c.links[k]] = c.to[k];
                for (const auto& [a, b] : ownMap.to) {
                    ownMap.low = std::min(ownMap.low, a);
                    ownMap.high = std::max(ownMap.high, a);
                }
            }
            bool fitted = false;
            const Edit fit = [&](std::vector<uint8_t>& last, size_t& at, size_t& len) {
                armourfit::Stats st;
                std::string why;
                fitted = armourfit::Fit(*body, last, at, len, st, why);
                return fitted;
            };
            try {
                Reid(o.game, buf, c.own ? ownMap : map, stored[i], counts, head, fitIds.count(c.game) ? &fit : nullptr);
                if (fitted) ++res.fittedCopies;
            } catch (const Fail& e) {
                fail(c.id, Hex(c.game) + " in " + g->rel + " could not be rewritten (" + e.why + ")");
                continue;
            }
            std::string lacks;
            if (!counts.count(c.game)) lacks = Hex(c.game);
            for (uint64_t x : c.links)
                if (!counts.count(x)) lacks += (lacks.empty() ? "" : ", ") + Hex(x);
            if (!lacks.empty() || head.size() < 10 || U64(head.data() + 2) != c.id) {
                fail(c.id, Hex(c.game) + " in " + g->rel + " is not as the recipe expects (lacks " + (lacks.empty() ? "its id" : lacks) + ")");
                stored[i].clear();
                continue;
            }
            auto it = std::find_if(served.begin(), served.end(), [&](const auto& p) { return p.first == g->rel; });
            if (it == served.end()) served.emplace_back(g->rel, 1);
            else ++it->second;
        }

        // 3b. The armour fit: each fit-list mesh as the game serves it now, re-tied, under its own id (read here, fitted on
        // several threads).
        struct Fitted {
            const FitLine* line = nullptr;
            const GameForge* from = nullptr;
            std::vector<uint8_t> raw, stored, name;
            std::string error;
            bool unchanged = false;
        };
        std::vector<Fitted> fits;
        if (body) {
            std::unordered_set<uint64_t> seen;
            for (size_t i = 0; i < o.fit->meshes.size(); ++i) {
                const FitLine& m = o.fit->meshes[i];
                if (!seen.insert(m.id).second) continue;
                Fitted x;
                x.line = &m;
                x.from = fitSource[i];
                if (!x.from) {
                    x.error = m.forge + " is not installed";
                } else if (const Spot& s = spots[x.from][m.id]; s.at < 0) {
                    x.error = x.from->rel + " does not hold it";
                } else {
                    std::unique_ptr<File>& fp = open[x.from];
                    if (!fp) fp = std::make_unique<File>(x.from->path);
                    x.name.resize(kNameEntry);
                    if (!fp->Ok() || !fp->Read(static_cast<uint64_t>(s.at), s.size, x.raw) || !fp->Read(s.nameAt, kNameEntry, x.name.data()))
                        x.error = "it could not be read from " + x.from->rel;
                }
                fits.push_back(std::move(x));
            }
            std::atomic<size_t> next{0};
            auto work = [&] {
                std::unordered_map<uint64_t, uint32_t> c;
                std::vector<uint8_t> h;
                const Mapping none;
                for (size_t i; (i = next.fetch_add(1)) < fits.size();) {
                    Fitted& x = fits[i];
                    if (!x.error.empty()) continue;
                    bool ok = false;
                    armourfit::Stats st;
                    const Edit fit = [&](std::vector<uint8_t>& last, size_t& at, size_t& len) {
                        ok = armourfit::Fit(*body, last, at, len, st, x.error);
                        return ok;
                    };
                    try {
                        Reid(o.game, x.raw, none, x.stored, c, h, &fit);
                    } catch (const Fail& e) {
                        x.error = e.why;
                        ok = false;
                    } catch (const std::bad_alloc&) {
                        x.error = "out of memory";
                        ok = false;
                    }
                    if (ok && !st.changed) x.unchanged = true;
                    if (!ok && x.error.empty()) x.error = "not fitted";
                    if (!ok || x.unchanged) x.stored.clear();
                    std::vector<uint8_t>().swap(x.raw);
                }
            };
            const unsigned threads = std::max(1u, std::min(kMaxFitThreads, std::thread::hardware_concurrency()));
            std::vector<std::thread> pool;
            for (unsigned t = 1; t < threads; ++t) pool.emplace_back(work);
            work();
            for (std::thread& t : pool) t.join();
        }
        // The load table entry of each fitted mesh the chain's table lacks: its source forge's own (all_build.py).
        std::map<const GameForge*, Table> sourceTables;
        auto tableOf = [&](const GameForge* g) -> const Table& {
            if (auto it = sourceTables.find(g); it != sourceTables.end()) return it->second;
            Table& t = sourceTables[g];
            File f(g->path);
            std::vector<IndexRow> rr;
            std::vector<uint8_t> tb;
            if (f.Ok() && ReadIndex(f, rr))
                for (const IndexRow& r : rr)
                    if (r.id == kPrefetch) {
                        if (f.Read(static_cast<uint64_t>(r.at), r.size, tb)) {
                            try {
                                ReadTable(tb, t);
                            } catch (const Fail&) {
                                t.clear();
                            }
                        }
                        break;
                    }
            return t;
        };

        open.clear();

        // 3c. The mod skins: each converted on its own, its files put aside until the forge is written.
        struct Spilled {
            uint64_t id = 0, at = 0, size = 0;
            std::vector<uint8_t> name;
        };
        std::vector<Spilled> spilled;
        Spill spill;
        std::map<uint64_t, std::vector<uint64_t>> modLoads;
        std::vector<std::string> modReport;
        size_t modForges = 0, modGameIds = 0;
        if (o.mods && !o.mods->empty()) {
            modforge::Context ctx;
            ctx.game = o.game;
            ctx.pythonIds = o.pythonIds;
            ctx.ownKeys = !o.pythonIds;
            std::vector<uint64_t> ids;
            for (const GameForge& g : list) {  // every game file id (a forge of ours is made from these, not one of them)
                if (!ForgeIds(g.path, ids)) continue;
                if (std::any_of(ids.begin(), ids.end(), [](uint64_t id) { return OurId(id) || modforge::OurId(id); })) continue;
                for (uint64_t id : ids) ctx.gameIds.Add(id);
                ++modForges;
            }
            ctx.gameIds.Seal();
            modGameIds = ctx.gameIds.Size();
            auto pathOf = [&](const char* key) {
                const auto it = forges.find(key);
                return it == forges.end() ? std::wstring() : it->second->path;
            };
            modforge::ReadNames(ctx, pathOf(kSharedGroupKey), pathOf(kGreeceKey));
            modforge::Begin(ctx);
            if (!spill.Open(o.out + kSpillSuffix)) {
                res.error = LastError("a file to put the mod skins aside in could not be made");
                return res;
            }
            for (size_t i = 0; i < o.mods->size(); ++i) {
                const ModSkinIn& m = (*o.mods)[i];
                modforge::Converted c;
                std::string why = "no files";
                if (!m.source || !modforge::Convert(*m.source, m.heroLook, i, m.name, ctx, c, why)) {
                    res.modsLeftOut.push_back({m.hero, m.name, why});
                    continue;
                }
                for (modforge::OutFile& f : c.files) {
                    spilled.push_back({f.id, spill.Size(), f.data.size(), std::move(f.name)});
                    if (!spill.Write(f.data)) throw Fail{LastError("the mod skins could not be put aside while the forge is made")};
                    std::vector<uint8_t>().swap(f.data);
                }
                for (const auto& [id, d] : c.loads) modLoads[id] = d;
                res.mods.push_back({m.hero, m.name, c.look, c.keeps});
                modReport.insert(modReport.end(), c.report.begin(), c.report.end());
            }
        }

        // 4. Failures spread to every copy that links a failed one.
        const size_t firstFailures = failOrder.size();
        std::unordered_map<uint64_t, std::vector<uint64_t>> linkers;
        for (const RecipeCopy& c : recipe.copies)
            for (size_t k = 0; k < c.links.size(); ++k) {
                if (c.own) {
                    if (c.to[k]) linkers[c.to[k]].push_back(c.id);
                } else if (auto m = map.to.find(c.links[k]); m != map.to.end()) {
                    linkers[m->second].push_back(c.id);
                }
            }
        std::deque<uint64_t> q(failOrder.begin(), failOrder.end());
        while (!q.empty()) {
            const uint64_t x = q.front();
            q.pop_front();
            for (uint64_t p : linkers[x])
                if (!failed.count(p)) {
                    fail(p, "links " + Hex(x) + ", which failed");
                    q.push_back(p);
                }
        }

        // 5. The forge.
        File off(forges.at(kOfficialKey)->path);
        std::vector<IndexRow> offRows;
        std::vector<uint8_t> header(kHeaderEnd), dataHeader(kTableAt - kHeaderEnd), meta, metaName(kNameEntry), tableName(kNameEntry);
        if (!off.Ok() || !ReadIndex(off, offRows) || !off.Read(0, kHeaderEnd, header.data()) ||
            !off.Read(kHeaderEnd, dataHeader.size(), dataHeader.data())) {
            res.error = "DataPC_patch_01.forge could not be read";
            return res;
        }
        bool gotMeta = false, gotTableName = false;
        for (const IndexRow& r : offRows) {
            if (r.id == kMetaFile && !gotMeta) gotMeta = off.Read(static_cast<uint64_t>(r.at), r.size, meta) && off.Read(r.nameAt, kNameEntry, metaName.data());
            if (r.id == kPrefetch && !gotTableName) gotTableName = off.Read(r.nameAt, kNameEntry, tableName.data());
        }
        if (!gotMeta || !gotTableName) {
            res.error = "DataPC_patch_01.forge has no GlobalMetaFile or load table";
            return res;
        }
        Table table;
        {
            const GameForge* base = forges.at(baseKey);
            File bf(base->path);
            std::vector<IndexRow> baseRows;
            std::vector<uint8_t> tbuf;
            bool got = false;
            if (bf.Ok() && ReadIndex(bf, baseRows))
                for (const IndexRow& r : baseRows)
                    if (r.id == kPrefetch) {
                        got = bf.Read(static_cast<uint64_t>(r.at), r.size, tbuf);
                        break;
                    }
            if (!got) {
                res.error = base->rel + " has no load table to start from";
                return res;
            }
            try {
                ReadTable(tbuf, table);
            } catch (const Fail& e) {
                res.error = base->rel + "'s load table could not be read (" + e.why + ")";
                return res;
            }
        }
        const size_t baseEntries = table.size();
        std::vector<size_t> kept;
        for (size_t i = 0; i < recipe.copies.size(); ++i) {
            const RecipeCopy& c = recipe.copies[i];
            if (failed.count(c.id)) continue;
            kept.push_back(i);
            std::vector<uint64_t> deps;
            for (uint64_t x : recipe.loads[i])
                if (!failed.count(x)) deps.push_back(x);
            table[c.id] = Encode(deps);
        }
        size_t fitEntries = 0;
        for (const Fitted& x : fits)
            if (!x.stored.empty() && !table.count(x.line->id)) {
                const Table& t = tableOf(x.from);
                if (auto it = t.find(x.line->id); it != t.end()) {
                    table[x.line->id] = it->second;
                    ++fitEntries;
                }
            }
        for (const auto& [id, d] : modLoads) table[id] = Encode(d);
        const std::vector<uint8_t> tableBytes = WriteTable(table);
        std::vector<uint8_t> markerName = metaName;  // the marker: GlobalMetaFile's bytes under our own id and name
        {
            const uint64_t key = OwnKey(kMarkerId);
            std::memcpy(markerName.data() + kNameKeyAt, &key, 8);
            std::memset(markerName.data() + kNameAt, 0, kNameEnd - kNameAt);
            std::memcpy(markerName.data() + kNameAt, kMarkerName, sizeof kMarkerName - 1);
        }

        struct OutFile {
            uint64_t id;
            const std::vector<uint8_t>* data;
            const std::vector<uint8_t>* name;
            const Spilled* spilled = nullptr;  // (data: none)
            uint64_t Size() const { return spilled ? spilled->size : data->size(); }
        };
        std::vector<OutFile> files{{kMetaFile, &meta, &metaName}, {kPrefetch, &tableBytes, &tableName}, {kMarkerId, &meta, &markerName}};
        for (size_t i : kept) files.push_back({recipe.copies[i].id, &stored[i], &names[i]});
        for (const Fitted& x : fits)
            if (!x.stored.empty()) files.push_back({x.line->id, &x.stored, &x.name});
        for (const Spilled& x : spilled) files.push_back({x.id, nullptr, &x.name, &x});
        const size_t n = files.size();
        const uint64_t namesAt = kIndexAt + kIndexRow * n;
        const uint64_t dataAt = (namesAt + kNameEntry * n + kDataAlign - 1) / kDataAlign * kDataAlign;
        std::vector<uint8_t> front;
        front.insert(front.end(), header.begin(), header.end());
        Set32(dataHeader.data() + 0x00, static_cast<uint32_t>(n));
        Set32(dataHeader.data() + 0x1C, static_cast<uint32_t>(n));
        front.insert(front.end(), dataHeader.begin(), dataHeader.end());
        Put32(front, static_cast<uint32_t>(n));
        Put32(front, 2);
        Put64(front, kIndexAt);
        Put64(front, ~0ull);
        Put32(front, 0);
        Put32(front, static_cast<uint32_t>(n - 1));
        Put64(front, namesAt);
        Put64(front, namesAt + kNameEntry * n);
        uint64_t at = dataAt;
        for (const OutFile& f : files) {
            Put64(front, at);
            Put64(front, f.id);
            Put32(front, static_cast<uint32_t>(f.Size()));
            at += f.Size();
        }
        for (size_t i = 0; i < n; ++i) {
            std::vector<uint8_t> ne = *files[i].name;
            Set32(ne.data() + 0x00, static_cast<uint32_t>(files[i].Size()));
            Set32(ne.data() + 0x1C, i + 1 < n ? static_cast<uint32_t>(i + 1) : 0xFFFFFFFFu);  // next / previous entry
            Set32(ne.data() + 0x20, static_cast<uint32_t>(static_cast<int32_t>(i) - 1));
            Set32(ne.data() + 0x28, o.stamp);
            front.insert(front.end(), ne.begin(), ne.end());
        }
        front.resize(static_cast<size_t>(dataAt), 0);
        res.bytes = at;

        HANDLE h = CreateFileW(o.out.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            res.error = LastError("the new forge could not be created");
            return res;
        }
        created = true;
        bool wrote = true;
        auto write = [&](const std::vector<uint8_t>& v) {
            for (size_t p = 0; wrote && p < v.size();) {
                const DWORD piece = static_cast<DWORD>(std::min(v.size() - p, kReadPiece));
                DWORD done = 0;
                wrote = WriteFile(h, v.data() + p, piece, &done, nullptr) && done == piece;
                p += piece;
            }
        };
        write(front);
        std::vector<uint8_t> piece;
        for (const OutFile& f : files) {
            if (!f.spilled) {
                write(*f.data);
                continue;
            }
            for (uint64_t p = 0; wrote && p < f.spilled->size;) {  // a mod skin's file, from where it was put aside
                const size_t len = static_cast<size_t>(std::min<uint64_t>(f.spilled->size - p, kReadPiece));
                piece.resize(len);
                if (!spill.Read(f.spilled->at + p, len, piece.data())) {
                    wrote = false;
                    break;
                }
                write(piece);
                p += len;
            }
        }
        std::vector<uint8_t>().swap(piece);
        if (wrote) wrote = FlushFileBuffers(h) != 0;
        const std::string writeError = wrote ? "" : LastError("the new forge could not be written");
        CloseHandle(h);
        if (!wrote) {
            DeleteFileW(o.out.c_str());
            res.error = writeError;
            return res;
        }

        // Read back: the index, every file's bytes, the load table.
        {
            File back(o.out);
            std::vector<IndexRow> got;
            std::string bad;
            if (!back.Ok() || !ReadIndex(back, got) || got.size() != n) bad = "its index does not read back";
            std::vector<uint8_t> v, w;
            for (size_t i = 0; bad.empty() && i < n; ++i) {
                if (files[i].spilled) {  // compared piece by piece with where it was put aside
                    const Spilled& x = *files[i].spilled;
                    bool same = got[i].id == x.id && got[i].size == x.size;
                    for (uint64_t p = 0; same && p < x.size;) {
                        const size_t k = static_cast<size_t>(std::min<uint64_t>(x.size - p, kReadPiece));
                        w.resize(k);
                        same = back.Read(static_cast<uint64_t>(got[i].at) + p, k, v) && spill.Read(x.at + p, k, w.data()) && v == w;
                        p += k;
                    }
                    if (!same) bad = Hex(x.id) + " reads back different";
                } else if (got[i].id != files[i].id || !back.Read(static_cast<uint64_t>(got[i].at), got[i].size, v) || v != *files[i].data)
                    bad = Hex(files[i].id) + " reads back different";
                else if (files[i].id == kPrefetch) {
                    Table t;
                    try {
                        ReadTable(v, t);
                    } catch (const Fail&) {
                        t.clear();
                    }
                    if (t != table) bad = "the load table reads back different";
                }
            }
            if (!bad.empty()) {
                DeleteFileW(o.out.c_str());
                res.error = "the new forge failed its check: " + bad;
                return res;
            }
        }
        res.written = true;
        res.built = kept.size();

        // The report (build_dlc_forge.py's).
        std::stable_sort(served.begin(), served.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        std::string from;
        for (const auto& [rel, count] : served) from += (from.empty() ? "" : ", ") + rel + " " + std::to_string(count);
        res.report.push_back("copies: " + std::to_string(kept.size()) + " of " + std::to_string(recipe.copies.size()) + " built; read from " + from);
        std::vector<uint64_t> first(failOrder.begin(), failOrder.begin() + static_cast<ptrdiff_t>(firstFailures));
        std::sort(first.begin(), first.end());
        std::unordered_map<uint64_t, uint64_t> gameOf;
        for (const RecipeCopy& c : recipe.copies) gameOf[c.id] = c.game;
        for (size_t k = 0; k < first.size() && k < kMaxFailureLines; ++k)
            res.report.push_back("  failed: " + Hex(first[k]) + " (" + Hex(gameOf[first[k]]) + "): " + failed[first[k]]);
        if (first.size() > kMaxFailureLines) res.report.push_back("  ... and " + std::to_string(first.size() - kMaxFailureLines) + " more");
        size_t built = 0, leftOut = 0;
        for (const RecipeSkin& s : recipe.skins)
            if (!failed.count(s.look)) {
                ++built;
                res.looks.push_back(s.look);
            }
        res.report.push_back("skins: " + std::to_string(built) + " of " + std::to_string(recipe.skins.size()) + " built");
        for (const RecipeSkin& s : recipe.skins)
            if (auto it = failed.find(s.look); it != failed.end() && leftOut++ < kMaxFailureLines)
                res.report.push_back("  left out: " + s.hero + ": " + s.name + " (" + it->second + ")");
        std::unordered_set<uint64_t> isCopy;
        for (const RecipeCopy& c : recipe.copies) isCopy.insert(c.id);
        size_t gearLeftOut = 0;
        for (const RecipeGear& g : recipe.gears)
            if (isCopy.count(g.gear) && !failed.count(g.gear)) res.gears.push_back(g);
        res.report.push_back("gear skins: " + std::to_string(res.gears.size()) + " of " + std::to_string(recipe.gears.size()) + " built");
        for (const RecipeGear& g : recipe.gears)
            if ((!isCopy.count(g.gear) || failed.count(g.gear)) && gearLeftOut++ < kMaxFailureLines) {
                auto it = failed.find(g.gear);
                res.report.push_back("  left out: " + g.hero + ": gear version of " + Hex(g.look) + " (" +
                                     (it != failed.end() ? it->second : std::string("not a copy of the recipe")) + ")");
            }
        if (o.fit) {
            res.fitsOf = o.fit->meshes.size();
            if (!body) {
                res.report.push_back("armour fit: none: " + noFit);
            } else {
                std::vector<std::pair<std::string, size_t>> fitFrom;
                size_t unchanged = 0, notFitted = 0;
                for (const Fitted& x : fits) {
                    if (!x.stored.empty()) {
                        ++res.fits;
                        auto it = std::find_if(fitFrom.begin(), fitFrom.end(), [&](const auto& p) { return p.first == x.from->rel; });
                        if (it == fitFrom.end()) fitFrom.emplace_back(x.from->rel, 1);
                        else ++it->second;
                    } else if (x.unchanged) {
                        ++unchanged;
                    } else {
                        ++notFitted;
                    }
                }
                std::stable_sort(fitFrom.begin(), fitFrom.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
                std::string fromList;
                for (const auto& [rel, count] : fitFrom) fromList += (fromList.empty() ? "" : ", ") + rel + " " + std::to_string(count);
                res.report.push_back("armour fit: " + std::to_string(res.fits) + " of " + std::to_string(res.fitsOf) + " meshes fitted (" +
                                     std::to_string(unchanged) + " needed no change, " + std::to_string(notFitted) + " could not be fitted); " +
                                     std::to_string(res.fittedCopies) + " DLC copies fitted too; read from " + fromList);
                size_t lines = 0;
                for (const Fitted& x : fits)
                    if (x.stored.empty() && !x.unchanged && lines++ < kMaxFailureLines)
                        res.report.push_back("  not fitted: " + x.line->name + " (" + Hex(x.line->id) + "): " + x.error);
                if (notFitted > kMaxFailureLines) res.report.push_back("  ... and " + std::to_string(notFitted - kMaxFailureLines) + " more");
            }
        }
        if (o.mods && !o.mods->empty()) {
            res.report.push_back("mod skins: " + std::to_string(res.mods.size()) + " of " + std::to_string(o.mods->size()) + " made (" +
                                 std::to_string(spilled.size()) + " files; fresh ids checked against the " + std::to_string(modGameIds) + " file ids of " +
                                 std::to_string(modForges) + " game forges)");
            for (const ModSkinLeftOut& m : res.modsLeftOut) res.report.push_back("  left out: " + m.hero + ": " + m.name + " (" + m.why + ")");
            for (const std::string& l : modReport) res.report.push_back("  " + l);
        }
        res.report.push_back(std::string("load table: ") + baseKey + "'s " + std::to_string(baseEntries) + " entries + " +
                             std::to_string(table.size() - baseEntries) + " new (" + std::to_string(fitEntries) + " for fitted meshes, " +
                             std::to_string(modLoads.size()) + " for mod skins)");
    } catch (const std::bad_alloc&) {
        res.written = false;
        res.error = "out of memory";
        if (created) DeleteFileW(o.out.c_str());
    } catch (const Fail& e) {
        res.written = false;
        res.error = e.why;
        if (created) DeleteFileW(o.out.c_str());
    }
    return res;
}

}  // namespace dlcforge
