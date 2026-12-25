#include "tagtables.h"
#include <windows.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <unordered_set>
#include "camdata.h"
#include "log.h"

namespace tagtables {
namespace {

// Tuning (one place).
constexpr int kWalkDepth = 4;             // pointer levels walked below the table's object for its blocks
constexpr size_t kWalkNodes = 6000;       // places read at most in one walk
constexpr size_t kWalkBytes = 0x200;      // bytes read of each place
constexpr size_t kRunMaxBytes = 0x10000;  // the most one run of references may be
constexpr int kEntryScan = 400000;        // dictionary entries looked at on each side of a known one
constexpr size_t kRunTagsLogged = 24;     // tags logged of each run found
constexpr int kMaxGap = 4;                // slots that are not references a run may have in a row (as the Look page's sets: dress
                                          // test 2 stopped at the first gap, after 53 of the dress table's references)
constexpr int kGapsLogged = 6;            // gap slots logged per run (what the game keeps there)
constexpr size_t kOwnSetAt = 0x10;        // a rule table's object: the way to its own tag set
constexpr size_t kEntryBytes = 0x18;      // a dictionary entry: {name, u64 tag, index}
constexpr size_t kRegionsKept = 256;      // memory regions remembered during one walk (fewer VirtualQuery calls)

uintptr_t g_exeLo = 0, g_exeHi = 0;

template <class T>
bool Get(uintptr_t at, T& out) {
    return at >= 0x10000 && camdata::SafeRead(at, &out, sizeof out);
}

bool Write64(uintptr_t at, uint64_t v) {
    __try {
        InterlockedExchange64(reinterpret_cast<volatile LONG64*>(at), static_cast<LONG64>(v));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void KnowExe() {
    if (g_exeLo) return;
    const HMODULE exe = GetModuleHandleW(nullptr);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(exe);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(reinterpret_cast<uintptr_t>(exe) + dos->e_lfanew);
    g_exeLo = reinterpret_cast<uintptr_t>(exe);
    g_exeHi = g_exeLo + nt->OptionalHeader.SizeOfImage;
}

bool Pointerish(uint64_t v) { return v >= 0x10000 && !(v & 7) && !(v >> 47) && !(v >= g_exeLo && v < g_exeHi); }

// Plain committed read/write memory (never guard pages: reading one would take the guard away). One walk asks
// thousands of times, mostly within a few regions: the regions found good in this walk are kept (ResetRegions()).
struct Region {
    uintptr_t lo, hi;
};
std::vector<Region> g_regions;
void ResetRegions() { g_regions.clear(); }
size_t Readable(uintptr_t p) {
    for (const Region& r : g_regions)
        if (p >= r.lo && p < r.hi) return r.hi - p;
    MEMORY_BASIC_INFORMATION mi{};
    if (!VirtualQuery(reinterpret_cast<void*>(p), &mi, sizeof mi)) return 0;
    if (mi.State != MEM_COMMIT || (mi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) || !(mi.Protect & (PAGE_READWRITE | PAGE_WRITECOPY))) return 0;
    const uintptr_t lo = reinterpret_cast<uintptr_t>(mi.BaseAddress), end = lo + mi.RegionSize;
    if (g_regions.size() < kRegionsKept) g_regions.push_back({lo, end});
    return end > p ? end - p : 0;
}

bool IsEntry(uintptr_t e, uint32_t* tag = nullptr) {
    uint64_t v[3] = {};
    if (e < 0x10000 || (e & 7) || !camdata::SafeRead(e, v, sizeof v)) return false;
    if ((v[0] && v[0] < 0x10000) || (v[0] >> 47) || (v[1] >> 32) || !v[1] || (v[2] >> 32)) return false;
    if (tag) *tag = static_cast<uint32_t>(v[1]);
    return true;
}

}  // namespace

bool IsReference(uintptr_t r, uint64_t* link, uint32_t* tag) {
    KnowExe();
    uint64_t v[2] = {}, held = 0;
    if (r < 0x10000 || (r & 7) || !camdata::SafeRead(r, v, sizeof v)) return false;
    if ((v[1] >> 32) || !v[1] || !Pointerish(v[0]) || !Get(static_cast<uintptr_t>(v[0]) + 8, held) || held != v[1]) return false;
    if (link) *link = v[0];
    if (tag) *tag = static_cast<uint32_t>(v[1]);
    return true;
}

uintptr_t FindEntry(uintptr_t known, uint32_t tag) {
    uint32_t own = 0;  // the entry started from may be the one (the versions weren't written: game test 2026-12-23)
    if (IsEntry(known, &own) && own == tag) return known;
    for (int side = 0; side < 2; ++side) {
        const intptr_t step = (side ? 1 : -1) * static_cast<intptr_t>(kEntryBytes);
        for (int k = 1; k <= kEntryScan; ++k) {
            const uintptr_t e = known + step * k;
            uint32_t t = 0;
            if (!IsEntry(e, &t)) break;
            if (t == tag) return e;
        }
    }
    return 0;
}

std::vector<Run> Runs(uintptr_t obj, const char* who, const std::function<bool(uint32_t)>& seed, const Judge& judge, bool ownOnly) {
    KnowExe();
    ResetRegions();  // only within one walk: memory may be freed or protected between walks
    const ULONGLONG started = GetTickCount64();
    std::vector<Run> runs;
    struct Node {
        uintptr_t p;
        std::string path;
    };
    std::unordered_set<uintptr_t> seen{obj}, runStarts, stretchStarts;
    std::vector<Node> todo{{obj, "obj"}}, next;
    std::vector<unsigned char> buf(kWalkBytes);
    size_t nodes = 0, foreign = 0;
    for (int depth = 0; depth <= kWalkDepth && !todo.empty(); ++depth) {
        next.clear();
        for (const Node& node : todo) {
            if (nodes >= kWalkNodes) break;
            const uintptr_t p = node.p;
            size_t n = Readable(p);
            if (n < 8) continue;
            n = std::min(n, kWalkBytes);
            if (!camdata::SafeRead(p, buf.data(), n)) continue;
            ++nodes;
            if (ownOnly && !depth) {  // the object: nothing but the way to its own set
                uint64_t v = 0;
                if (n >= kOwnSetAt + 8) std::memcpy(&v, buf.data() + kOwnSetAt, 8);
                if (Pointerish(v) && seen.insert(static_cast<uintptr_t>(v)).second) next.push_back({static_cast<uintptr_t>(v), "obj+0x10>"});
                continue;
            }
            for (size_t off = 0; off + kRefBytes <= n; off += 8) {
                uint32_t t = 0;
                const uintptr_t r = p + off;
                if (!IsReference(r, nullptr, &t) || !seed(t)) continue;
                // The run, gaps of up to kMaxGap slots allowed on both sides.
                uintptr_t lo = r, hi = r + kRefBytes;
                for (int gap = 0; r - lo < kRunMaxBytes && gap <= kMaxGap;) {
                    const uintptr_t q = lo - kRefBytes * (gap + 1);
                    if (IsReference(q)) {
                        lo = q;
                        gap = 0;
                    } else {
                        ++gap;
                    }
                }
                if (!runStarts.insert(lo).second) continue;
                for (int gap = 0; hi - lo < kRunMaxBytes && gap <= kMaxGap;) {
                    const uintptr_t q = hi + kRefBytes * gap;
                    if (IsReference(q)) {
                        hi = q + kRefBytes;
                        gap = 0;
                    } else {
                        ++gap;
                    }
                }
                std::string gaps, tagText;
                int gapSlots = 0;
                std::vector<uint32_t> tags;
                for (uintptr_t q = lo; q < hi; q += kRefBytes) {
                    uint32_t k = 0;
                    if (IsReference(q, nullptr, &k)) {
                        tags.push_back(k);
                        if (tags.size() <= kRunTagsLogged) {
                            char h[12];
                            std::snprintf(h, sizeof h, " %08X", k);
                            tagText += h;
                        }
                        continue;
                    }
                    uint64_t v[2] = {};
                    camdata::SafeRead(q, v, sizeof v);
                    if (++gapSlots <= kGapsLogged) {
                        char g[64];
                        std::snprintf(g, sizeof g, " +%zX: %llX %llX;", static_cast<size_t>(q - lo), v[0], v[1]);
                        gaps += g;
                    }
                }
                std::string counted;
                bool own = judge(tags, counted);
                if (own) {
                    runs.push_back({lo, hi});
                } else {
                    // A small table may sit right next to others, a gap between (colours test 1: the shirt's 3 tags
                    // beside headwear and dress variations): its own stretch, no gaps, is judged too.
                    uintptr_t a = r, b = r + kRefBytes;
                    while (r - a < kRunMaxBytes && IsReference(a - kRefBytes)) a -= kRefBytes;
                    while (b - a < kRunMaxBytes && IsReference(b)) b += kRefBytes;
                    std::vector<uint32_t> part;
                    for (uintptr_t q = a; q < b; q += kRefBytes) {
                        uint32_t k = 0;
                        if (IsReference(q, nullptr, &k)) part.push_back(k);
                    }
                    std::string partCounted;
                    // (its start may be the run's own, already in runStarts: colours test 2's shirt set is the run's
                    // first 3 references)
                    if ((a != lo || b != hi) && stretchStarts.insert(a).second && judge(part, partCounted)) {
                        runs.push_back({a, b});
                        own = true;
                        counted += "; its stretch with no gaps at " + std::to_string((a - lo) / kRefBytes) + ": " + std::to_string(part.size()) +
                                   " references, " + partCounted + ": that stretch is the table's";
                    } else {
                        ++foreign;
                    }
                }
                LOG("%s:   %s run at %p (%s+0x%zX): %zu references, %s, %d gap slots;%s%s", who, own ? "the table's" : "other",
                    reinterpret_cast<void*>(lo), node.path.c_str(), off, tags.size(), counted.c_str(), gapSlots, tagText.c_str(),
                    tags.size() > kRunTagsLogged ? " ..." : "");
                if (gapSlots) LOG("%s:     its gaps:%s%s", who, gaps.c_str(), gapSlots > kGapsLogged ? " ..." : "");
            }
            if (depth == kWalkDepth) continue;
            for (size_t off = 0; off + 8 <= n; off += 4) {  // a 4-byte grid: the game packs some pointers after a count
                uint64_t v;
                std::memcpy(&v, buf.data() + off, 8);
                if (!Pointerish(v) || !seen.insert(static_cast<uintptr_t>(v)).second) continue;
                char step[24];
                std::snprintf(step, sizeof step, "+0x%zX>", off);
                next.push_back({static_cast<uintptr_t>(v), node.path + step});
            }
        }
        todo.swap(next);
    }
    LOG("%s: the table's object %p: walked %zu places in %llu ms, %zu runs of its own, %zu other runs left alone", who, reinterpret_cast<void*>(obj),
        nodes, GetTickCount64() - started, runs.size(), foreign);
    return runs;
}

bool Put(Write& w) { return Write64(w.at, w.ourLink) && Write64(w.at + 8, w.ourTag); }

bool StillOurs(const std::vector<Write>& writes) {
    for (const Write& w : writes) {
        uint64_t link = 0;
        uint32_t tag = 0;
        if (!IsReference(w.at, &link, &tag) || tag != w.ourTag || link != w.ourLink) return false;
    }
    return true;
}

int PutBack(std::vector<Write>& writes, const char* who, const char* what) {
    int back = 0, gone = 0;
    for (const Write& w : writes) {
        uint64_t link = 0;
        uint32_t tag = 0;
        if (!IsReference(w.at, &link, &tag) || tag != w.ourTag || link != w.ourLink) {
            ++gone;
            continue;
        }
        if (Write64(w.at, w.gameLink) && Write64(w.at + 8, w.gameTag)) ++back;
    }
    LOG("%s: put the game's %s back: %d of %zu%s", who, what, back, writes.size(),
        gone ? (" (" + std::to_string(gone) + " no longer held ours: left alone)").c_str() : "");
    writes.clear();
    return back;
}

}  // namespace tagtables
