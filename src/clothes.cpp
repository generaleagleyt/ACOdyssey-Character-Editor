#include "clothes.h"
#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
#include "camdata.h"
#include "colours.h"
#include "dress_list.h"
#include "editor.h"
#include "heroes.h"
#include "inifile.h"
#include "links.h"
#include "log.h"
#include "skins.h"
#include "tagtables.h"

namespace clothes {
namespace {

namespace dl = dresslist;

// Tuning (one place; the walk's own is in tagtables.cpp).
constexpr ULONGLONG kCheckMs = 1000;      // how often the tables are checked
constexpr ULONGLONG kSettleMs = 400;      // a change waits this long before the rebuild (the player may be stepping through)
constexpr int kMinDressShare = 70;        // % of a run's references that must be dresses or dress variations (its own run)
constexpr int kMinHeadRows = 50;          // Vanity_None references the head table's own run holds at least (135 in the game)

// The records (file ids).
constexpr unsigned long long kHeadTable = 0x1462B4ED538ull;  // ACD_CHM_MER_ArmorItems_SlotHead
constexpr unsigned long long kKassandraOutfit = 0x146D5F4AAFCull;  // ACD_CHF_PLA_Kassandra_Outfit (women's pieces: her)
constexpr unsigned long long kMenDress = 0x10BD1A6BCD0ull, kWomenDress = 0x10BD1A77451ull;    // ACD_CHM/CHF_Dress_MASTER
constexpr unsigned long long kMenVanity = 0x10BD1A66BA0ull, kWomenVanity = 0x10BD1A7744Full;  // ACD_CHM/CHF_Vanity_MASTER
// Memory layout (found in a live session, 2026-12-23).
constexpr size_t kRowsBlock = 0x10;       // a small BuildTable's object -> X (X + kRowCount: rows, X + kRowsAt -> Y)
constexpr size_t kRowCount = 8, kRowsAt = 0x48, kFirstHeader = 0x10;  // Y + kFirstHeader: row 0's header
constexpr int kMaxSmallRows = 16, kMaxRowRefs = 8;  // a per-hero version table has 2 rows of 1 reference
constexpr size_t kFlatAt = 0x20;          // a one-row table without a header: its references side by side from Y + this (D47, D311)

constexpr uint32_t kDressNone = 0xC2961E9Fu;                 // ACD_CharacterTagSelection_Dress_None
constexpr uint32_t kDressShirt = 0x7B0689FEu;                // ACD_CharacterTagSelection_Dress_4 (the shirt-skirt)
constexpr uint32_t kVanityNone = 0x69EF8B7Eu;                // ACD_CharacterTagSelection_Vanity_None
// Every dress tag of the dress table (Dress_<n>), from its file (file 17BE32BEDEB): how its runs are
// found and told apart.
constexpr uint32_t kDressTags[] = {
    0x7C6B4DE7u, 0x7B0689FEu, 0xAEA506B3u, 0xD9A23625u, 0x40AB679Fu, 0x37AC5709u,  // 0, 4, 40, 41, 42, 43
    0xDECFF23Cu, 0x47C6A386u, 0x30C19310u, 0xA07E8E81u, 0xD779BE17u, 0x2FCEB8DDu,  // 45, 46, 47, 48, 49, 50
    0x75177929u, 0xEC1E2893u, 0x9B191805u, 0x057D8DA6u, 0x727ABD30u, 0x7BCCF11Bu,  // 81, 82, 83, 84, 85, 89
    0xA3528E94u, 0xA43F4A8Du, 0x4A312BA1u, 0x3D361B37u, 0xAD8906A6u, 0xDA8E3630u,  // 300, 304, 306, 307, 308, 309
    0x3C306C81u, 0xCD4E8F43u, 0x5447DEF9u, 0x2340EE6Fu, 0xBD247BCCu, 0x9164EC16u,  // 310, 311, 312, 313, 314, 320
    0xE663DC80u, 0x7F6A8D3Au, 0xA61D9811u, 0xD11AA887u, 0x4813F93Du, 0x3F14C9ABu,  // 321, 322, 400, 401, 402, 403
    0xA1705C08u, 0xA7DFF226u, 0xD0D8C2B0u,                                          // 404, 500, 501
};
// The dress variations (Dress_Variation_A..H). In memory the table holds only each row's result (its dress and
// variation), so its own runs are told by what they hold: dresses and variations, hardly anything else.
constexpr uint32_t kVariations[] = {
    0x1C31D332u, 0x85388288u, 0xF23FB21Eu, 0x6C5B27BDu, 0x1B5C172Bu, 0x82554691u, 0xF5527607u, 0x65ED6B96u,  // A-H
};
// The page's lists.
constexpr const wchar_t* kModeNames[kFirstDress] = {L"Default", L"None without torso armour", L"None, and no armour skirts"};
constexpr const wchar_t* kGroupHeadings[] = {L"Armours' skirts and outfits", L"Townsfolk's clothes", L"Women's dresses"};  // by dl::Group
// The groups' order in the lists (Kassandra's women's dresses first: user, 2026-12-28).
constexpr dl::Group kGroupOrder[] = {dl::kWomen, dl::kArmour, dl::kTown};
// NSFW (the Clothes page's "Show NSFW dresses", [Clothes] ShowNsfwDresses): both heroes' two "none" choices and Kassandra's
// dresses that don't cover her fully or clip (dl::Dress::sfw false). Left out of the lists while it is off; marked so when on.
constexpr wchar_t kNsfwMark[] = L" (NSFW)";
// The ini keys: the menu's place in the list (the Mod Menu numbers a list's names by their place), and the choice's name,
// which decides when the list may have changed (a start, a loaded save, the NSFW switch), as the skins' names do.
constexpr const wchar_t* kDressKey[3] = {nullptr, L"AlexiosDress", L"KassandraDress"};
constexpr const wchar_t* kDressNameKey[3] = {nullptr, L"AlexiosDressName", L"KassandraDressName"};
constexpr wchar_t kNoValue[] = L"\x1";  // a key the ini doesn't have
constexpr wchar_t kVersionDefault[] = L"Default";
constexpr wchar_t kJewelNone[] = L"None";
constexpr wchar_t kWomenJewelHeading[] = L"Women's jewellery";
constexpr wchar_t kMenJewelHeading[] = L"Necklaces";
constexpr const wchar_t* kOldLists[] = {L"Dresses", L"DressVersions"};  // lists of test builds, taken out of the ini
constexpr const wchar_t* kVersionSection[3] = {nullptr, L"AlexiosDressVersions", L"KassandraDressVersions"};
constexpr const wchar_t* kVersionKey[3] = {nullptr, L"AlexiosDressVersion", L"KassandraDressVersion"};
constexpr wchar_t kVersionNoDress[] = L"# for a dress of the list";
constexpr wchar_t kVersionOne[] = L"# this dress has one version";
constexpr const char* kMsgNotDone[2] = {"Clothes: the dress couldn't be put on, so the game's stays (see CharacterEditor.log)",
                                         "Clothes: the jewellery couldn't be put on (see CharacterEditor.log)"};

constexpr int kDressN = static_cast<int>(std::size(dl::kDresses));
constexpr int kVersionN = static_cast<int>(std::size(dl::kVersions));
constexpr int kJewelN = static_cast<int>(std::size(dl::kJewels));

// What was written in one table (its object when written: a table loaded anew is another object).
struct Part {
    unsigned long long id = 0;
    uintptr_t obj = 0;
    std::vector<tagtables::Write> writes;
};
// A link of Kassandra's outfit pointed at a women's master.
struct Link {
    uintptr_t at = 0, game = 0, ours = 0;
};
// One piece of the clothes, put on, checked and put back by itself (a jewellery that can't be worn no longer takes the
// dress with it: game test 2026-12-23).
struct Slot {
    const char* name;
    std::string applied;          // what memory holds, in words ("" = the game's)
    std::string failed;           // a choice that found nothing: not tried again before the next loading screen
    std::vector<Part> parts;      // what was changed
    std::vector<Link> links;
    uintptr_t outfitObj = 0;      // Kassandra's outfit's object when its link was changed
};
enum { kDress, kJewel };
Slot g_slot[2] = {{"dress"}, {"jewellery"}};

Choice g_choice[3];                          // by heroes::Hero (0 unused)
std::vector<int> g_dresses[3], g_jewels[3];  // each hero's lists: indices of dl::kDresses / dl::kJewels
std::vector<int> g_view[3];                  // each hero's dress list as the menu shows it: per place, the choice (Choice::dress)
int g_viewNsfw = -1;                         // the lists' "Show NSFW dresses" (-1: not made yet)
int g_appliedKind = 0;                       // the dress memory holds, as Applied()
std::wstring g_ini;                          // CharacterEditor.ini (for the version lists)
std::wstring g_versionList[3];               // each hero's version list as last written
bool g_needRebuild = false;
ULONGLONG g_lastCheck = 0, g_changedAt = 0;

template <class T>
bool Get(uintptr_t at, T& out) {
    return at >= 0x10000 && camdata::SafeRead(at, &out, sizeof out);
}

void MakeLists() {
    if (!g_dresses[1].empty() || !g_dresses[2].empty()) return;
    for (int i = 0; i < kDressN; ++i) {
        g_dresses[2].push_back(i);
        if (!dl::kDresses[i].women) g_dresses[1].push_back(i);
    }
    for (int i = 0; i < kJewelN; ++i) {
        g_jewels[2].push_back(i);
        if (!dl::kJewels[i].women) g_jewels[1].push_back(i);
    }
}

// A dress tag: one of the table's own or of the list (the table holds one of ours while a dress is worn: its runs
// must still be told apart then; the versions weren't found after the dresses were written: game test 2026-12-23).
bool IsDress(uint32_t t) {
    if (std::find(std::begin(kDressTags), std::end(kDressTags), t) != std::end(kDressTags)) return true;
    for (const dl::Dress& d : dl::kDresses)
        if (d.tag == t) return true;
    return false;
}
int Index(heroes::Hero h) { return h == heroes::Hero::Kassandra ? 2 : h == heroes::Hero::Alexios ? 1 : 0; }
int KindOf(const Choice& c) { return c.dress <= 0 ? 0 : c.dress < kFirstDress ? c.dress : 3; }
const dl::Dress* DressOf(heroes::Hero h, const Choice& c) {
    const std::vector<int>& list = g_dresses[Index(h)];
    const int i = c.dress - kFirstDress;
    return i >= 0 && i < static_cast<int>(list.size()) ? &dl::kDresses[list[i]] : nullptr;
}
// Whether a choice (Choice::dress) is NSFW for hero index h (1 Alexios, 2 Kassandra).
bool Nsfw(int h, int dress) {
    if (dress == 1 || dress == 2) return true;
    const int i = dress - kFirstDress;
    return h == 2 && i >= 0 && i < static_cast<int>(g_dresses[h].size()) && !dl::kDresses[g_dresses[h][i]].sfw;
}
std::wstring Wide(const char* s) {
    const int len = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    std::wstring w(len > 0 ? len - 1 : 0, L'\0');
    if (len > 1) MultiByteToWideChar(CP_UTF8, 0, s, -1, w.data(), len);
    return w;
}
// A choice's name (the list's, without the mark): what [Clothes] ...DressName keeps.
std::wstring NameOf(int h, int dress) {
    if (dress >= 0 && dress < kFirstDress) return kModeNames[dress];
    const int i = dress - kFirstDress;
    return i >= 0 && i < static_cast<int>(g_dresses[h].size()) ? Wide(dl::kDresses[g_dresses[h][i]].label) : std::wstring();
}
// The menu's lists in their order: Default, the two "none" (NSFW), then the dresses group by group (kGroupOrder).
void MakeViews(bool nsfw) {
    for (int h = 1; h <= 2; ++h) {
        std::vector<int>& v = g_view[h];
        v = {0};
        if (nsfw) v.insert(v.end(), {1, 2});
        for (dl::Group g : kGroupOrder)
            for (int i = 0; i < static_cast<int>(g_dresses[h].size()); ++i)
                if (dl::kDresses[g_dresses[h][i]].group == g && (nsfw || !Nsfw(h, kFirstDress + i))) v.push_back(kFirstDress + i);
    }
    g_viewNsfw = nsfw ? 1 : 0;
}
// [KassandraDressList] / [AlexiosDressList] from the views (the numbers after = are for the reader: the menu counts places).
void WriteDressLists(const std::wstring& ini) {
    const wchar_t* section[3] = {nullptr, L"AlexiosDressList", L"KassandraDressList"};
    for (int h = 1; h <= 2; ++h) {
        std::wstring list;
        int group = -1, place = 0;
        for (int d : g_view[h]) {
            if (d >= kFirstDress && dl::kDresses[g_dresses[h][d - kFirstDress]].group != group) {
                list += std::wstring(L"# ") + kGroupHeadings[group = dl::kDresses[g_dresses[h][d - kFirstDress]].group];
                list.push_back(L'\0');
            }
            list += NameOf(h, d) + (Nsfw(h, d) ? kNsfwMark : L"") + L"=" + std::to_wstring(place++);
            list.push_back(L'\0');
        }
        list.push_back(L'\0');
        WriteList(section[h], list.c_str(), ini.c_str());
    }
}

const dl::Jewel* JewelOf(heroes::Hero h, const Choice& c) {
    const std::vector<int>& list = g_jewels[Index(h)];
    const int i = c.jewel - 1;
    return i >= 0 && i < static_cast<int>(list.size()) ? &dl::kJewels[list[i]] : nullptr;
}
uint32_t VersionTag(char letter) {
    for (const dl::Version& v : dl::kVersions)
        if (v.letter == letter) return v.tag;
    return 0;
}

// The version to put on hero h with the chosen dress (0 = keep the rows' own): the one chosen if the dress has it, else
// the one the game gives h, else the dress's first.
char VersionOf(heroes::Hero h, const Choice& c) {
    const dl::Dress* d = DressOf(h, c);
    if (!d) return 0;
    if (c.version >= 1 && c.version <= static_cast<int>(std::strlen(d->versions))) return d->versions[c.version - 1];
    const char own = h == heroes::Hero::Kassandra ? d->kassandra : d->alexios;
    return own ? own : *d->versions;
}

// A hero's choice of one slot in words: the key of what memory holds ("" = the game's). The hero's name is in it: a
// switch to the other hero is a change even when both chose the same (each hero's version and table differ).
std::string Key(heroes::Hero h, int which) {
    const Choice& c = g_choice[Index(h)];
    std::string what;
    if (which == kJewel) {
        if (const dl::Jewel* j = JewelOf(h, c)) what = std::string(j->women ? "women's " : "") + "Vanity_" + j->number + " (" + j->label + ")";
    } else
        switch (KindOf(c)) {
        case 1: what = "no dress without torso armour"; break;
        case 2: what = "no dress or armour skirts"; break;
        case 3:
            if (const dl::Dress* d = DressOf(h, c)) {
                const char v = VersionOf(h, c);
                what = std::string(d->women ? "women's " : "") + "Dress_" + d->number + " (" + d->label + ")" + (v ? std::string(", version ") + v : std::string());
            }
            break;
        default: break;
        }
    return what.empty() ? "" : std::string(heroes::Name(h)) + ": " + what;
}

// The dress table's own runs: nearly all of it dresses and variations, with at least one of each.
bool Judge(const std::vector<uint32_t>& tags, std::string& counted) {
    size_t dresses = 0, variations = 0;
    for (uint32_t k : tags) {
        dresses += IsDress(k) || k == kDressNone;
        variations += IsVariation(k);
    }
    counted = std::to_string(dresses) + " dresses, " + std::to_string(variations) + " variations";
    return dresses && variations && (dresses + variations) * 100 >= kMinDressShare * tags.size();
}

struct Ref {
    uintptr_t at = 0;
    uint64_t link = 0;
    uint32_t tag = 0;
};

std::vector<Ref> RefsOf(const std::vector<tagtables::Run>& runs) {
    std::vector<Ref> refs;
    for (const tagtables::Run& run : runs)
        for (uintptr_t q = run.lo; q < run.hi; q += tagtables::kRefBytes) {
            Ref r;
            r.at = q;
            if (tagtables::IsReference(q, &r.link, &r.tag)) refs.push_back(r);
        }
    return refs;
}

// The dress references `kind` changes (every dress for 2 and 3; for 1 only the shirt-skirt of the "no torso armour"
// row), and the table's version references (one walk for both: the table holds the game's tags while it is read).
void DressRefs(uintptr_t obj, int kind, std::vector<Ref>& found, std::vector<Ref>& variations) {
    const std::vector<tagtables::Run> runs = DressRuns(obj, "clothes");
    std::vector<Ref> shirts;  // every Dress_4 (the fallback)
    for (const tagtables::Run& run : runs) {
        const std::vector<Ref> refs = RefsOf({run});
        for (size_t i = 0; i < refs.size(); ++i) {
            if (IsVariation(refs[i].tag)) variations.push_back(refs[i]);
            if (!IsDress(refs[i].tag)) continue;
            if (kind == 1) {  // only the shirt-skirt of the "no torso armour" row: a Dress_4 with no variation of its own
                // after it (that row takes the hero's variation from a table of its own; the Athenian armour's row,
                // also Dress_4, has Variation_B)
                if (refs[i].tag != kDressShirt) continue;
                shirts.push_back(refs[i]);
                const bool ownVariation = i + 1 < refs.size() && IsVariation(refs[i + 1].tag);
                LOG("clothes:   Dress_4 at %p, %s", reinterpret_cast<void*>(refs[i].at), ownVariation ? "a variation after it: an armour's (kept)" : "no variation after it: no torso armour's");
                if (ownVariation) continue;
            }
            found.push_back(refs[i]);
        }
    }
    if (kind == 1 && found.empty() && !shirts.empty()) {  // every Dress_4 had a variation after it: the first is the "no armour" row's
        LOG("clothes:   every Dress_4 has a variation after it: the first one is taken (the table's first rows: no dress, a placeholder, no armour)");
        found.push_back(shirts.front());
    }
    if (found.empty()) LOG("clothes: no dress reference to change found (%zu runs of the table)", runs.size());
}

// Writes `to` over the references (those holding it already are left as they are), into `part`. Returns how many.
int WriteAll(Part& part, const std::vector<Ref>& refs, uint32_t to) {
    if (refs.empty()) return 0;
    uint64_t entry = 0;
    for (const Ref& r : refs)  // one holding it already: its entry (no search)
        if (r.tag == to) entry = r.link;
    if (!entry) entry = tagtables::FindEntry(static_cast<uintptr_t>(refs.front().link), to);
    if (!entry) {
        LOG("clothes: the dictionary entry of tag %08X wasn't found near %llX: nothing changed", to, refs.front().link);
        return 0;
    }
    int written = 0;
    for (const Ref& r : refs) {
        if (r.tag == to) continue;
        tagtables::Write w{r.at, r.link, entry, r.tag, to};
        if (tagtables::Put(w)) {
            part.writes.push_back(w);
            ++written;
        }
    }
    return written;
}

Part& PartOf(Slot& s, unsigned long long id, uintptr_t obj) {
    for (Part& p : s.parts)
        if (p.id == id && p.obj == obj) return p;
    s.parts.push_back({id, obj, {}});
    return s.parts.back();
}

// A small table's references (a per-hero version table: obj+0x10 -> X; X+8 its rows; X+0x48 -> Y; live session
// 2026-12-23). Two layouts: from Y+0x10 each row a header {pointer to its references (the header + 0x10), 0x2000n: its
// n references} followed by them (D04, D45, D46...); or one row without a header, its references side by side from
// Y+0x20 (D47, D311: a hero's tag, then that hero's version). The walk can't tell them from their neighbours' (a pool of
// many tables' results).
std::vector<Ref> SmallTableRefs(uintptr_t obj, const char* name) {
    std::vector<Ref> refs;
    uintptr_t x = 0, y = 0;
    uint32_t rows = 0;
    if (!Get(obj + kRowsBlock, x) || !Get(x + kRowCount, rows) || !Get(x + kRowsAt, y) || !rows || rows > kMaxSmallRows) {
        LOG("clothes: %s: its rows aren't where they were in the live test (rows %u): its versions stay", name, rows);
        return refs;
    }
    uintptr_t header = y + kFirstHeader, first = 0;
    uint64_t flags = 0;
    if (Get(header, first) && Get(header + 8, flags) && first == header + 0x10 && (flags & 0xFFFF) && (flags & 0xFFFF) <= kMaxRowRefs) {
        for (uint32_t r = 0; r < rows; ++r) {
            if (!Get(header, first) || !Get(header + 8, flags) || first != header + 0x10 || !(flags & 0xFFFF) || (flags & 0xFFFF) > kMaxRowRefs) {
                LOG("clothes: %s: row %u's header at %p isn't as in the live test (%p, %llX): its versions stay", name, r,
                    reinterpret_cast<void*>(header), reinterpret_cast<void*>(first), flags);
                return {};
            }
            const int n = static_cast<int>(flags & 0xFFFF);
            for (int k = 0; k < n; ++k) {
                Ref ref;
                ref.at = first + k * tagtables::kRefBytes;
                if (tagtables::IsReference(ref.at, &ref.link, &ref.tag)) refs.push_back(ref);
            }
            header = first + n * tagtables::kRefBytes;
        }
        return refs;
    }
    if (rows == 1 && !first && !flags) {  // one row without a header
        for (int k = 0; k < 2 * kMaxRowRefs; ++k) {
            Ref ref;
            ref.at = y + kFlatAt + k * tagtables::kRefBytes;
            if (!tagtables::IsReference(ref.at, &ref.link, &ref.tag)) break;
            refs.push_back(ref);
        }
        if (!refs.empty()) return refs;
    }
    LOG("clothes: %s: its rows aren't laid out as in the live test (rows %u, %p, %llX): its versions stay", name, rows, reinterpret_cast<void*>(first), flags);
    return refs;
}

// The version on every row of the dress table and of the per-hero tables. Returns how many places.
int ApplyVersion(Slot& s, uintptr_t dressObj, const std::vector<Ref>& variations, char letter) {
    const uint32_t to = VersionTag(letter);
    if (!to) return 0;
    int n = WriteAll(PartOf(s, kDressTable, dressObj), variations, to);
    int tables = 0, small = 0;
    for (unsigned long long id : dl::kHeroTables) {
        const uintptr_t obj = skins::LoadedObject(id, tagtables::kBuildTableClass);
        if (!obj) continue;
        ++tables;
        char name[32];
        std::snprintf(name, sizeof name, "hero table %llX", id);
        std::vector<Ref> refs;
        for (const Ref& r : SmallTableRefs(obj, name))
            if (IsVariation(r.tag)) refs.push_back(r);
        small += WriteAll(PartOf(s, id, obj), refs, to);
    }
    LOG("clothes: version %c: %d of the dress table's %zu variations, %d in %d of the %zu per-hero tables (loaded)", letter, n, variations.size(), small, tables,
        std::size(dl::kHeroTables));
    return n + small;
}

// Kassandra's outfit's link to `from` (a men's master) pointed at `to` (the women's). False = not done (logged).
bool Route(Slot& s, unsigned long long from, unsigned long long to, const char* what) {
    const uintptr_t outfit = skins::LoadedObject(kKassandraOutfit, tagtables::kBuildTableClass);
    const uintptr_t ours = skins::LoadedHandle(to, tagtables::kBuildTableClass);
    if (!outfit || !ours) {
        LOG("clothes: the women's %s: %s: not worn", what, !outfit ? "Kassandra's outfit isn't loaded" : "the women's table isn't loaded");
        return false;
    }
    int i = -1;
    const uintptr_t at = links::Find(outfit, from, i, "Kassandra's outfit");
    if (!at) {
        LOG("clothes: the women's %s: her outfit's link to the men's table wasn't found: not worn", what);
        return false;
    }
    uintptr_t game = 0;
    if (!Get(at, game) || !skins::PointAt(at, ours)) return false;
    s.links.push_back({at, game, ours});
    s.outfitObj = outfit;
    LOG("clothes: Kassandra's outfit's %s link (%d, at %p) pointed at the women's table", what, i, reinterpret_cast<void*>(at));
    return true;
}

// Puts a slot back where ours still is (tables loaded anew: left alone, their memory is the game's again).
void PutBack(Slot& s, const char* why) {
    int back = 0, gone = 0;
    for (Part& p : s.parts) {
        if (skins::LoadedObject(p.id, tagtables::kBuildTableClass) != p.obj) {
            gone += static_cast<int>(p.writes.size());
            continue;
        }
        back += tagtables::PutBack(p.writes, "clothes", "tags");
    }
    const bool outfitSame = s.outfitObj && skins::LoadedObject(kKassandraOutfit, tagtables::kBuildTableClass) == s.outfitObj;
    int links = 0;
    for (const Link& l : s.links)
        if (outfitSame && skins::Unpoint(l.at, l.game, l.ours)) ++links;
    if (!s.parts.empty() || !s.links.empty())
        LOG("clothes: the %s: %s: %d tags and %d of %zu outfit links put back%s", s.name, why, back, links, s.links.size(),
            gone ? (", " + std::to_string(gone) + " in tables loaded anew left alone").c_str() : "");
    s.parts.clear();
    s.links.clear();
    s.outfitObj = 0;
    s.applied.clear();
    if (&s == &g_slot[kDress]) g_appliedKind = 0;
}

// Whether memory still holds what we wrote (false: a table was loaded anew, let go or written over).
bool StillApplied(const Slot& s, std::string& why) {
    for (const Part& p : s.parts) {
        if (skins::LoadedObject(p.id, tagtables::kBuildTableClass) != p.obj) return why = "a table was loaded anew", false;
        if (!tagtables::StillOurs(p.writes)) return why = "a table was written over", false;
    }
    if (!s.links.empty()) {
        if (skins::LoadedObject(kKassandraOutfit, tagtables::kBuildTableClass) != s.outfitObj) return why = "Kassandra's outfit was loaded anew", false;
        for (const Link& l : s.links) {
            uintptr_t now = 0;
            uint64_t flags = 0;
            if (!Get(l.at, now) || now != l.ours) return why = "her outfit's link was written over", false;
            if (!Get(l.ours + 8, flags) || !(flags & 0x80000000u)) return why = "the women's table was let go", false;
        }
    }
    return true;
}

// Puts hero h's dress on the tables. Returns how many places (0 = nothing could be done).
int ApplyDress(heroes::Hero h, Slot& s) {
    const Choice& c = g_choice[Index(h)];
    const int kind = KindOf(c);
    const uintptr_t obj = skins::LoadedObject(kDressTable, tagtables::kBuildTableClass);
    const dl::Dress* d = kind == 3 ? DressOf(h, c) : nullptr;
    if (!obj) LOG("clothes: the dress table isn't loaded: the dress stays");
    if (!obj || !kind || (kind == 3 && !d)) return 0;
    std::vector<Ref> refs, variations;
    DressRefs(obj, kind, refs, variations);
    const uint32_t to = d ? d->tag : kDressNone;
    const int n = WriteAll(PartOf(s, kDressTable, obj), refs, to);
    LOG("clothes: %s: %d of %zu dress references set to %s", heroes::Name(h), n, refs.size(), d ? (std::string("Dress_") + d->number).c_str() : "Dress_None");
    if (!n && refs.empty()) return 0;
    int done = n + 1;
    if (d) {
        if (const char v = VersionOf(h, c)) done += ApplyVersion(s, obj, variations, v);
        if (d->women && !Route(s, kMenDress, kWomenDress, "dress")) return 0;  // else the men's Dress_<n> would show
    }
    return done;
}

// Puts hero h's jewellery on the head table. Returns how many places (0 = nothing could be done).
int ApplyJewel(heroes::Hero h, Slot& s) {
    const dl::Jewel* j = JewelOf(h, g_choice[Index(h)]);
    const uintptr_t obj = skins::LoadedObject(kHeadTable, tagtables::kBuildTableClass);
    if (!j) return 0;
    if (!obj) {
        LOG("clothes: the head table isn't loaded: no jewellery");
        return 0;
    }
    auto judge = [](const std::vector<uint32_t>& tags, std::string& counted) {
        const size_t none = std::count(tags.begin(), tags.end(), kVanityNone);
        counted = std::to_string(none) + " Vanity_None";
        return none >= static_cast<size_t>(kMinHeadRows);
    };
    std::vector<Ref> refs;
    for (const Ref& r : RefsOf(tagtables::Runs(obj, "clothes (jewellery)", [](uint32_t t) { return t == kVanityNone; }, judge, true)))
        if (r.tag == kVanityNone) refs.push_back(r);
    const int n = WriteAll(PartOf(s, kHeadTable, obj), refs, j->tag);
    LOG("clothes: %s: jewellery: %d of %zu Vanity_None references set to Vanity_%s", heroes::Name(h), n, refs.size(), j->number);
    if (n && j->women && !Route(s, kMenVanity, kWomenVanity, "jewellery")) return 0;
    return n;
}

// Hero h's choice of one slot into memory (what was there put back first). True = memory now holds it.
bool PutOn(int which, heroes::Hero h, const std::string& want, const char* why) {
    Slot& s = g_slot[which];
    if (!s.applied.empty() || !s.parts.empty() || !s.links.empty()) PutBack(s, why);
    if (want.empty() || want == s.failed) return want.empty();
    // A dress of the list writes the versions the colours write too (the colourable version before some armours'
    // dresses): theirs out first; they stay out while it is worn (colours.cpp, Key) and go on again after it.
    if (which == kDress && KindOf(g_choice[Index(h)]) == 3) colours::ReleaseDresses();
    if (which == kDress ? ApplyDress(h, s) : ApplyJewel(h, s)) {
        s.applied = want;
        if (which == kDress) g_appliedKind = KindOf(g_choice[Index(h)]);
        return true;
    }
    PutBack(s, "not done whole");
    s.failed = want;
    return false;
}

// Writes a hero's Version list for the chosen dress (Default, then its letters; a note when it has one or none) and
// asks the Mod Menu to read it again when it changed.
void WriteVersions(int h, bool refresh) {
    if (g_ini.empty()) return;
    const dl::Dress* d = DressOf(static_cast<heroes::Hero>(h), g_choice[h]);
    std::wstring list = std::wstring(kVersionDefault) + L"=0";
    list.push_back(L'\0');
    const int n = d ? static_cast<int>(std::strlen(d->versions)) : 0;
    if (n > 1)
        for (int k = 0; k < n; ++k) {
            list += std::wstring(1, static_cast<wchar_t>(d->versions[k])) + L"=" + std::to_wstring(k + 1);
            list.push_back(L'\0');
        }
    else {
        list += d ? kVersionOne : kVersionNoDress;
        list.push_back(L'\0');
    }
    list.push_back(L'\0');
    if (list == g_versionList[h]) return;
    g_versionList[h] = list;
    WriteList(kVersionSection[h], list.c_str(), g_ini.c_str());
    if (refresh) editor::RefreshMenu();
}

}  // namespace

bool IsVariation(uint32_t t) { return std::find(std::begin(kVariations), std::end(kVariations), t) != std::end(kVariations); }
std::vector<tagtables::Run> DressRuns(uintptr_t obj, const char* who) { return tagtables::Runs(obj, who, IsDress, Judge); }
int Applied() { return g_appliedKind; }
int DressCount(heroes::Hero h) {
    MakeLists();
    return kFirstDress - 1 + static_cast<int>(g_dresses[Index(h)].size());
}
int VersionCount() { return kVersionN; }
int JewelCount(heroes::Hero h) {
    MakeLists();
    return static_cast<int>(g_jewels[Index(h)].size());
}

void Set(const Choice& alexios, const Choice& kassandra) {
    MakeLists();
    const Choice in[3] = {{}, alexios, kassandra};
    for (int i = 1; i <= 2; ++i) {
        const heroes::Hero h = static_cast<heroes::Hero>(i);
        Choice c = in[i];
        if (c.dress < 0 || c.dress > DressCount(h)) c.dress = 0;
        if (c.version < 0 || c.version > kVersionN) c.version = 0;
        if (c.jewel < 0 || c.jewel > JewelCount(h)) c.jewel = 0;
        // A dress with fewer versions than the number chosen (for the dress before): Default, also on the page.
        if (const dl::Dress* d = DressOf(h, c); d && c.version > static_cast<int>(std::strlen(d->versions))) {
            c.version = 0;
            if (!g_ini.empty()) WritePrivateProfileStringW(L"Clothes", kVersionKey[i], L"0", g_ini.c_str());
        }
        if (c == g_choice[i]) continue;
        g_choice[i] = c;
        WriteVersions(i, true);
        const std::string dress = Key(h, kDress), jewel = Key(h, kJewel);
        LOG("clothes: %s's clothes are now: %s; %s", heroes::Name(h), dress.empty() ? "the game's dress" : dress.c_str() + std::strlen(heroes::Name(h)) + 2,
            jewel.empty() ? "no jewellery" : jewel.c_str() + std::strlen(heroes::Name(h)) + 2);
        g_lastCheck = 0;  // looked at with the next frame
    }
}

void WriteLists(const std::wstring& ini, bool showNsfw) {
    MakeLists();
    MakeViews(showNsfw);
    WriteDressLists(ini);
    auto put = [&](const wchar_t* section, const std::vector<std::wstring>& lines) {
        std::wstring list;
        for (const std::wstring& l : lines) {
            list += l;
            list.push_back(L'\0');
        }
        list.push_back(L'\0');
        WriteList(section, list.c_str(), ini.c_str());
    };
    for (const wchar_t* old : kOldLists) WritePrivateProfileStringW(old, nullptr, nullptr, ini.c_str());
    const wchar_t* jewelSection[3] = {nullptr, L"AlexiosJewelleryList", L"KassandraJewelleryList"};
    for (int h = 1; h <= 2; ++h) {
        std::vector<std::wstring> lines = {std::wstring(kJewelNone) + L"=0"};
        int women = -1, n = 1;
        for (int i : g_jewels[h]) {
            if (static_cast<int>(dl::kJewels[i].women) != women) lines.push_back(std::wstring(L"# ") + ((women = dl::kJewels[i].women) ? kWomenJewelHeading : kMenJewelHeading));
            lines.push_back(Wide(dl::kJewels[i].label) + L"=" + std::to_wstring(n++));
        }
        put(jewelSection[h], lines);
    }
    g_ini = ini;  // (main writes the lists before Set: Set then writes each hero's version list and a too-high number's Default)
    for (int h = 1; h <= 2; ++h) {
        g_versionList[h].clear();
        WriteVersions(h, false);
    }
}

void Sync(const std::wstring& ini, bool showNsfw, bool nameWins, Choice& alexios, Choice& kassandra) {
    MakeLists();
    bool refresh = false;
    if (g_viewNsfw != (showNsfw ? 1 : 0)) {  // the NSFW switch changed: other lists, other places (the names decide)
        const bool before = g_viewNsfw >= 0;
        MakeViews(showNsfw);
        WriteDressLists(ini);
        if (before) LOG("clothes: NSFW dresses %s", showNsfw ? "shown (marked NSFW)" : "left out of the lists");
        nameWins = true;
        refresh = before;
    }
    Choice* in[3] = {nullptr, &alexios, &kassandra};
    for (int h = 1; h <= 2; ++h) {
        Choice& c = *in[h];
        const std::vector<int>& view = g_view[h];
        wchar_t buf[256];
        GetPrivateProfileStringW(L"Clothes", kDressNameKey[h], kNoValue, buf, 256, ini.c_str());
        const std::wstring remembered = buf;
        const int place = c.dress;
        int dress = 0;
        if (remembered == kNoValue) {  // a file from before the names (1.0.0): its number is the dress's own (every dress, in this order)
            dress = place >= 0 && place <= DressCount(static_cast<heroes::Hero>(h)) ? place : 0;
        } else if (nameWins) {
            const int count = DressCount(static_cast<heroes::Hero>(h));
            for (int d = 0; d <= count && !dress; ++d)
                if (!_wcsicmp(NameOf(h, d).c_str(), remembered.c_str())) dress = d;
            if (!dress && _wcsicmp(remembered.c_str(), kModeNames[0])) LOG("clothes: %s's dress \"%ls\" is not in the list: Default", h == 2 ? "Kassandra" : "Alexios", remembered.c_str());
        } else {
            dress = place >= 0 && place < static_cast<int>(view.size()) ? view[place] : 0;
        }
        if (!showNsfw && Nsfw(h, dress)) {
            LOG("clothes: %s's dress \"%ls\" is NSFW and NSFW dresses are left out: Default", h == 2 ? "Kassandra" : "Alexios", NameOf(h, dress).c_str());
            dress = 0;
        }
        const int now = static_cast<int>(std::find(view.begin(), view.end(), dress) - view.begin());
        const std::wstring name = NameOf(h, dress);
        if (now != place || name != remembered) {
            WritePrivateProfileStringW(L"Clothes", kDressKey[h], std::to_wstring(now).c_str(), ini.c_str());
            WritePrivateProfileStringW(L"Clothes", kDressNameKey[h], name.c_str(), ini.c_str());
            refresh = refresh || now != place;
        }
        c.dress = dress;
    }
    if (refresh) editor::RefreshMenu();
}

void AfterLoadingScreen() {
    for (Slot& s : g_slot) s.failed.clear();
}

void BeforeSwitch(heroes::Hero to) {
    bool any = false;
    for (int which = kDress; which <= kJewel; ++which) {
        const std::string want = Key(to, which);
        if (want == g_slot[which].applied) continue;
        if (!any) LOG("clothes: before the switch: %s's clothes on the tables", heroes::Name(to));
        any = true;
        PutOn(which, to, want, "before the switch");
    }
    if (!any) return;
    g_needRebuild = false;  // the switch rebuilds the hero
    g_lastCheck = GetTickCount64();
}

std::string Frame(bool allowed, bool& rebuilt) {
    rebuilt = false;
    const ULONGLONG now = GetTickCount64();
    // The tables are looked at once a second; a new choice at once, and its rebuild as soon as the choice has settled.
    if (!allowed || (now - g_lastCheck < kCheckMs && !(g_needRebuild && now - g_changedAt >= kSettleMs))) return "";
    g_lastCheck = now;
    const heroes::Hero h = heroes::InUse();
    const bool hero = h == heroes::Hero::Alexios || h == heroes::Hero::Kassandra;
    std::string msg;
    for (int which = kDress; which <= kJewel; ++which) {
        Slot& s = g_slot[which];
        const std::string want = hero ? Key(h, which) : s.applied;  // no hero in play: memory stays as it is
        std::string why;
        if (!s.applied.empty() && !StillApplied(s, why)) {
            LOG("clothes: the %s: %s: put on again", s.name, why.c_str());
            PutBack(s, why.c_str());
        }
        const bool held = !s.applied.empty() || !s.parts.empty() || !s.links.empty();
        if (want == s.applied || (want == s.failed && !held)) continue;  // a choice that found nothing: tried again after a loading screen
        const bool tried = want != s.failed;
        if (!PutOn(which, h, want, "the choice changed") && tried && msg.empty()) msg = kMsgNotDone[which];
        g_needRebuild = true;
        g_changedAt = now;
    }
    if (g_needRebuild && now - g_changedAt >= kSettleMs && !skins::RebuildPending()) {
        g_needRebuild = false;
        LOG("clothes: rebuilding the hero to show the clothes");
        rebuilt = heroes::Rebuild();
        if (rebuilt) skins::Rebuilt();
    }
    return msg;
}

}  // namespace clothes
