#include "links.h"

#include <windows.h>

#include <algorithm>
#include <unordered_map>
#include <vector>

#include "camdata.h"
#include "log.h"

namespace links {
namespace {

// Tuning (found live 2026-12-23).
constexpr intptr_t kLinkScan = 0x10000000; // how far from the object its links' holder is looked for, on each side (seen: up
                                            // to 0x39E790; Kassandra's template body +0x376FD80, game test 2026-12-28: at
                                            // 16 MB her template's own dress stayed on). Nearest first: a far search only
                                            // costs when it is far or missing (about 0.25 s for all 512 MB).
constexpr size_t kScanBlock = 0x10000;    // bytes read at a time in that search
constexpr uint32_t kHolderOne = 0x3F800000u;  // the holder: +8 holds 1.0f (outfits and looks alike)
constexpr size_t kHolderLinks = 0x38;     // ... and +0x38 its list of link handles
constexpr int kMaxLinks = 32;             // slots read of that list at most (Kassandra's outfit has 15)
constexpr int kMaxOdd = 1;                // words in a row that are not handles the list may have (Kassandra's look: 1)
constexpr size_t kHandleId = 0x10;        // a handle: the record's file id
constexpr size_t kMaxRemembered = 64;     // holders remembered (one per object)

std::unordered_map<uintptr_t, uintptr_t> g_holders;  // object -> its links' holder

template <class T>
bool Get(uintptr_t at, T& out) {
    return at >= 0x10000 && camdata::SafeRead(at, &out, sizeof out);
}

// Committed, readable memory from p on: how many bytes (0 = none).
size_t ReadableFrom(uintptr_t p) {
    MEMORY_BASIC_INFORMATION mi{};
    if (!VirtualQuery(reinterpret_cast<void*>(p), &mi, sizeof mi)) return 0;
    if (mi.State != MEM_COMMIT || (mi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) || !(mi.Protect & (PAGE_READWRITE | PAGE_WRITECOPY))) return 0;
    const uintptr_t end = reinterpret_cast<uintptr_t>(mi.BaseAddress) + mi.RegionSize;
    return end > p ? end - p : 0;
}

// The place of the link to `from` in the list of the holder at `holder` (0 = it is not obj's holder, or no such link).
uintptr_t LinkIn(uintptr_t holder, uintptr_t obj, unsigned long long from, int& index) {
    uint64_t self = 0, one = 0, list = 0;
    if (!Get(holder, self) || self != obj || !Get(holder + 8, one) || static_cast<uint32_t>(one) != kHolderOne || !Get(holder + kHolderLinks, list) || !list)
        return 0;
    int odd = 0;
    for (int i = 0; i < kMaxLinks; ++i) {
        uintptr_t h = 0;
        unsigned long long id = 0;
        if (!Get(list + i * 8, h)) break;
        if (!Get(h + kHandleId, id)) {
            if (++odd > kMaxOdd) break;
            continue;
        }
        odd = 0;
        if (id == from) {
            index = i;
            return list + i * 8;
        }
    }
    return 0;
}

}  // namespace

uintptr_t Find(uintptr_t obj, unsigned long long from, int& index, const char* whose) {
    if (const auto it = g_holders.find(obj); it != g_holders.end())
        if (const uintptr_t at = LinkIn(it->second, obj, from, index)) return at;
    const ULONGLONG started = GetTickCount64();
    std::vector<uint64_t> buf(kScanBlock / 8);
    size_t read = 0;
    // Block k of the ring: [obj + k*block, ...) after the object, [obj - (k+1)*block, ...) before it.
    for (uintptr_t d = 0; d < static_cast<uintptr_t>(kLinkScan); d += kScanBlock)
        for (int side = 0; side < 2; ++side) {
            const uintptr_t base = obj & ~(kScanBlock - 1);
            if (side && base < d + kScanBlock + 0x10000) continue;
            const uintptr_t p = side ? base - d - kScanBlock : base + d;
            // The block's readable pieces (a region may end inside it).
            for (uintptr_t q = p; q < p + kScanBlock;) {
                const size_t have = ReadableFrom(q);
                if (!have) {
                    MEMORY_BASIC_INFORMATION mi{};
                    if (!VirtualQuery(reinterpret_cast<void*>(q), &mi, sizeof mi) || !mi.RegionSize) break;
                    q = std::max(q + 8, reinterpret_cast<uintptr_t>(mi.BaseAddress) + mi.RegionSize);
                    continue;
                }
                const size_t n = static_cast<size_t>(std::min<uintptr_t>(have, p + kScanBlock - q)) & ~size_t{7};
                if (!n || !camdata::SafeRead(q, buf.data(), n)) break;
                read += n;
                for (size_t k = 0; k < n / 8; ++k) {
                    if (buf[k] != obj) continue;
                    if (const uintptr_t at = LinkIn(q + k * 8, obj, from, index)) {
                        const uintptr_t holder = q + k * 8;
                        if (g_holders.size() >= kMaxRemembered) g_holders.clear();
                        g_holders[obj] = holder;
                        const uintptr_t dist = holder > obj ? holder - obj : obj - holder;
                        LOG("links: %s's links are held %s%llX bytes from its object (%zu KB read in %llu ms)", whose, holder > obj ? "+" : "-",
                            static_cast<unsigned long long>(dist), read / 1024, GetTickCount64() - started);
                        return at;
                    }
                }
                q += n;
            }
        }
    LOG("links: %s's link to %llX wasn't found within %llX bytes of its object (%zu KB read in %llu ms)", whose, from,
        static_cast<unsigned long long>(kLinkScan), read / 1024, GetTickCount64() - started);
    return 0;
}

}  // namespace links
