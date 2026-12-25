#include "colours.h"
#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <unordered_map>
#include <vector>
#include "clothes.h"
#include "colour_tags.h"
#include "heroes.h"
#include "inifile.h"
#include "log.h"
#include "skins.h"
#include "tagtables.h"

namespace colours {
namespace {

namespace ct = colourtags;

// Tuning (one place; the walk's own is in tagtables.cpp).
constexpr ULONGLONG kCheckMs = 1000;  // how often the tables are checked
constexpr ULONGLONG kSettleMs = 400;  // a change waits this long before the rebuild (the player may be stepping through)
constexpr int kMinKindShare = 70;     // % of a run's references that must be tags of the table's kind (its own run)
constexpr int kShirtSlot = -1;         // Table::slot of the shirt's table
constexpr int kPartsSlot = -2;         // ... and of the shirt's own parts (the heroes' colour set's rows)
constexpr int kLeatherRowSlot = 100;   // ... and of the leather sets' rows for own leather colours (+ colourtags' slot)
constexpr int kDressSlot = -3;         // ... and of the torso armours' dresses (their colourable version)
constexpr wchar_t kDefaultName[] = L"Default";
constexpr char kMsgNotFound[] = "Colours: the game's colour tables weren't found in memory, so the colours stay (see CharacterEditor.log)";

// Dresses whose version A takes the palette's colours while the versions the armours wear have fixed ones (all rows of
// their ACD_CHM_PLA_D<n>_Variations table). The other dresses take them already, or never.
constexpr uint32_t kColourableA[] = {0xAEA506B3u, 0x37AC5709u};  // Dress_40 (Mercenary Breastplate), Dress_43
constexpr uint32_t kVariationA = 0x1C31D332u;                    // Dress_Variation_A

// One rule: every `from` tag (that is not `to`) becomes `to`.
struct Rule {
    const char* what;
    const uint32_t* from;
    int fromCount;
    uint32_t to;
};

struct Table {
    std::string name;
    unsigned long long id = 0;
    int slot = kShirtSlot;                  // kShirtSlot, kPartsSlot, kDressSlot, else colourtags' slot
    uintptr_t obj = 0;                      // its object when it was changed
    std::vector<tagtables::Write> writes;   // what was changed
    std::string applied;                    // the choices memory holds ("" = the game's)
    std::string failed;                     // choices that found nothing: not tried again before the next loading screen
    std::string saidMissing;                // own leather: the choice for which the log said its table isn't loaded
    uintptr_t runsObj = 0;                  // the object `runs` were found in (one walk per loaded table: a walk stalls
    std::vector<tagtables::Run> runs;       // the game's frame for a moment, colours test 2)
};

std::vector<Table> g_tables;
Choice g_choice;
bool g_needRebuild = false;
ULONGLONG g_lastCheck = 0, g_changedAt = 0;

void MakeTables() {
    if (!g_tables.empty()) return;
    Table shirt;
    shirt.name = "the shirt's colours";
    shirt.id = ct::kShirtTable;
    g_tables.push_back(shirt);
    Table parts;
    parts.name = "the shirt's own parts";
    parts.id = ct::kCustomsTable;
    parts.slot = kPartsSlot;
    g_tables.push_back(parts);
    Table dresses;
    dresses.name = "the armours' dresses";
    dresses.id = clothes::kDressTable;
    dresses.slot = kDressSlot;
    g_tables.push_back(dresses);
    for (int s = 0; s < ct::kSlots; ++s) {
        Table row;  // before the armours' table, which is pointed at it only once it holds the colour (OwnLeatherReady)
        row.name = std::string(ct::kSlotNames[s]) + " own leather";
        row.id = ct::kLeatherRowTables[s];
        row.slot = kLeatherRowSlot + s;
        g_tables.push_back(row);
        Table t;
        t.name = std::string(ct::kSlotNames[s]) + " armour colours";
        t.id = ct::kRarityTables[s];
        t.slot = s;
        g_tables.push_back(t);
    }
}

// Whether a slot's own leather colour stands in its row. Until it does, its armours keep the game's leather (the row's
// own colour is cream).
bool OwnLeatherReady(int s) {
    if (!g_choice.leatherOwn) return false;
    for (const Table& t : g_tables)
        if (t.slot == kLeatherRowSlot + s) return !t.applied.empty();
    return false;
}

std::vector<Rule> Rules(const Table& t) {
    std::vector<Rule> rules;
    if (t.slot == kPartsSlot) {
        for (int k = 0; k < ct::kParts && g_choice.OwnParts(); ++k) {
            if (g_choice.part[k]) rules.push_back({"part colour", ct::kPaletteAll[k], ct::kPaletteAllCount, ct::kPaletteTags[k][g_choice.part[k] - 1]});
            if (g_choice.bright[k]) rules.push_back({"part brightness", ct::kBrightTags[k], ct::kBrightCount, ct::kBrightTags[k][g_choice.bright[k] - 1]});
        }
        return rules;
    }
    if (t.slot == kShirtSlot) {
        if (g_choice.shirt) {
            rules.push_back({"shirt colour", &ct::kShirtDefault, 1, ct::kShirtTags[g_choice.shirt - 1]});
            // The set's version: some sets' B is another set's (they looked the same: game test 2026-12-23).
            if (ct::kShirtLetters[g_choice.shirt - 1] != ct::kShirtLetter)
                rules.push_back({"its version", &ct::kShirtLetter, 1, ct::kShirtLetters[g_choice.shirt - 1]});
        }
        return rules;
    }
    const int s = t.slot;
    if (OwnLeatherReady(s)) {
        rules.push_back({"leather set for the own colour", ct::kLeatherAll[s], ct::kLeatherAllCount, ct::kLeatherRowSet[s]});
        rules.push_back({"its variation", ct::kLeatherLetters[s], ct::kLeatherLetterCount, ct::kLeatherRowLetter[s]});
    }
    if (g_choice.leather && ct::kLeatherTags[s][g_choice.leather - 1])
        rules.push_back({"leather", ct::kLeatherAll[s], ct::kLeatherAllCount, ct::kLeatherTags[s][g_choice.leather - 1]});
    if (g_choice.metal && ct::kMetalTags[s][g_choice.metal - 1])
        rules.push_back({"metal", ct::kMetalAll[s], ct::kMetalAllCount, ct::kMetalTags[s][g_choice.metal - 1]});
    if (g_choice.wear && ct::kWearDamage[s][g_choice.wear - 1])
        rules.push_back({"damage", ct::kDamageAll[s], ct::kDamageAllCount, ct::kWearDamage[s][g_choice.wear - 1]});
    if (g_choice.wear && ct::kWearQuality[s][g_choice.wear - 1])
        rules.push_back({"quality", ct::kQualityAll[s], ct::kQualityAllCount, ct::kWearQuality[s][g_choice.wear - 1]});
    return rules;
}

// What the choices are for a table ("" = all Default).
std::string Key(const Table& t) {
    if (t.slot == kPartsSlot) {
        std::string key;
        for (int k = 0; k < ct::kParts && g_choice.OwnParts(); ++k)
            key += "part " + std::to_string(g_choice.part[k]) + "/" + std::to_string(g_choice.bright[k]) + " ";
        return key;
    }
    if (t.slot == kDressSlot) return g_choice.Cloth() && clothes::Applied() <= 1 ? "colourable" : "";  // 2, 3: the dresses are ours
    if (t.slot == kShirtSlot) return g_choice.shirt ? "shirt " + std::to_string(g_choice.shirt) : "";
    if (t.slot >= kLeatherRowSlot)
        return g_choice.leatherOwn ? "leather colour " + std::to_string(g_choice.leatherOwn) + "/" + std::to_string(g_choice.leatherBright) : "";
    const bool own = OwnLeatherReady(t.slot);
    if (!g_choice.leather && !own && !g_choice.metal && !g_choice.wear) return "";
    return "leather " + (own ? std::string("own") : std::to_string(g_choice.leather)) + ", metal " + std::to_string(g_choice.metal) + ", wear " + std::to_string(g_choice.wear);
}

bool InList(const uint32_t* list, int n, uint32_t t) { return t && std::find(list, list + n, t) != list + n; }

bool OfKind(const Table& t, uint32_t k) {
    if (t.slot == kPartsSlot) {
        for (int p = 0; p < ct::kParts; ++p)
            if (InList(ct::kPaletteAll[p], ct::kPaletteAllCount, k) || InList(ct::kBrightTags[p], ct::kBrightCount, k)) return true;
        return false;
    }
    if (t.slot >= kLeatherRowSlot) return InList(ct::kLeatherRowKind[t.slot - kLeatherRowSlot], ct::kLeatherRowKindCount, k);
    return t.slot == kShirtSlot ? InList(ct::kShirtKind, ct::kShirtKindCount, k) : InList(ct::kGearKind[t.slot], ct::kGearKindCount, k);
}

// The armours' dresses: version A for the dresses that take colours only so. Returns how many places. (A row's version
// stands right before its dress: checked in the running game, 2026-12-22.)
int ApplyDresses(Table& t, uintptr_t obj) {
    const std::string who = "colours (" + t.name + ")";
    if (t.runsObj != obj) t.runs = clothes::DressRuns(obj, who.c_str());
    t.runsObj = obj;
    int found = 0, written = 0;
    for (const tagtables::Run& run : t.runs)
        for (uintptr_t q = run.lo + tagtables::kRefBytes; q < run.hi; q += tagtables::kRefBytes) {
            uint32_t dress = 0;
            tagtables::Write w;
            w.at = q - tagtables::kRefBytes;
            if (!tagtables::IsReference(q, nullptr, &dress) || !InList(kColourableA, static_cast<int>(std::size(kColourableA)), dress)) continue;
            if (!tagtables::IsReference(w.at, &w.gameLink, &w.gameTag) || !clothes::IsVariation(w.gameTag) || w.gameTag == kVariationA) continue;
            ++found;
            w.ourTag = kVariationA;
            w.ourLink = tagtables::FindEntry(static_cast<uintptr_t>(w.gameLink), kVariationA);
            if (w.ourLink && tagtables::Put(w)) {
                t.writes.push_back(w);
                ++written;
            }
        }
    LOG("%s: %d of %d dresses set to their colourable version", who.c_str(), written, found);
    return written;
}

// The own leather colour: the row of the leather set that the armours are pointed at, found by the ten tags it holds in
// the game's files (a row's tags stand together, in any order), gets the colour in its three parts and the brightness.
int ApplyLeatherRow(Table& t, const std::string& who) {
    const int s = t.slot - kLeatherRowSlot;
    std::vector<uint32_t> want(std::begin(ct::kLeatherRow[s]), std::end(ct::kLeatherRow[s]));
    std::sort(want.begin(), want.end());
    uintptr_t row = 0;
    for (const tagtables::Run& run : t.runs)
        for (uintptr_t q = run.lo; q + ct::kLeatherRowTags * tagtables::kRefBytes <= run.hi; q += tagtables::kRefBytes) {
            std::vector<uint32_t> held;
            for (int i = 0; i < ct::kLeatherRowTags; ++i) {
                uint32_t tag = 0;
                if (!tagtables::IsReference(q + i * tagtables::kRefBytes, nullptr, &tag)) break;
                held.push_back(tag);
            }
            std::sort(held.begin(), held.end());
            const bool aligned = (q - run.lo) / tagtables::kRefBytes % ct::kLeatherRowTags == 0;
            if (held == want && (!row || aligned)) row = q;  // (a shifted match shares a tag with the next row)
        }
    if (!row) {
        LOG("%s: the row to colour wasn't found: not changed", who.c_str());
        return 0;
    }
    const int bright = g_choice.leatherBright ? g_choice.leatherBright : ct::kLeatherBrightDefault;
    int written = 0;
    for (int i = 0; i < ct::kLeatherRowTags; ++i) {
        tagtables::Write w;
        w.at = row + i * tagtables::kRefBytes;
        if (!tagtables::IsReference(w.at, &w.gameLink, &w.gameTag)) continue;
        for (int k = 0; k < ct::kLeatherParts; ++k) {
            if (w.gameTag == ct::kLeatherRow[s][k]) w.ourTag = ct::kLeatherPalette[s][k][g_choice.leatherOwn - 1];
            if (w.gameTag == ct::kLeatherRow[s][ct::kLeatherParts + k]) w.ourTag = ct::kLeatherBright[s][k][bright - 1];
        }
        if (!w.ourTag) continue;
        if (w.ourTag == w.gameTag) {  // it holds the choice already
            ++written;
            continue;
        }
        w.ourLink = tagtables::FindEntry(static_cast<uintptr_t>(w.gameLink), w.ourTag);
        if (w.ourLink && tagtables::Put(w)) {
            t.writes.push_back(w);
            ++written;
        } else {
            LOG("%s: tag %08X could not be written over %08X", who.c_str(), w.ourTag, w.gameTag);
        }
    }
    LOG("%s: the row at %p: %d of %d tags set (colour %s, brightness %s)", who.c_str(), reinterpret_cast<void*>(row), written,
        ct::kLeatherParts * 2, ct::kPaletteNames[g_choice.leatherOwn - 1], ct::kBrightNames[bright - 1]);
    return written;
}

// Writes the rules over the table's own runs. Returns how many places.
int Apply(Table& t, uintptr_t obj, const std::vector<Rule>& rules) {
    if (t.slot == kDressSlot) return ApplyDresses(t, obj);
    const std::string who = "colours (" + t.name + ")";
    if (t.runsObj != obj) {  // the table's runs: walked once per loaded table, for every rule (seeded by its kind)
        auto seed = [&](uint32_t k) { return OfKind(t, k); };
        auto judge = [&](const std::vector<uint32_t>& tags, std::string& counted) {
            size_t kind = 0;
            for (uint32_t k : tags) kind += OfKind(t, k);
            counted = std::to_string(kind) + " of the table's kind";
            if (t.slot == kPartsSlot) {  // every set's rows are of this kind: the heroes' own holds their row
                for (uint32_t own : ct::kCustomsRow)
                    if (std::find(tags.begin(), tags.end(), own) == tags.end()) return false;
                return true;
            }
            return kind && kind * 100 >= kMinKindShare * tags.size();
        };
        t.runs = tagtables::Runs(obj, who.c_str(), seed, judge, t.slot == kPartsSlot || t.slot >= kLeatherRowSlot);
        t.runsObj = obj;
    }
    if (t.slot >= kLeatherRowSlot) return ApplyLeatherRow(t, who);
    const std::vector<tagtables::Run>& runs = t.runs;
    struct Ref {
        uintptr_t at;
        uint64_t link;
        uint32_t tag;
    };
    std::vector<Ref> refs;
    std::unordered_map<uint32_t, uint64_t> entries;  // tag -> its dictionary entry (from a reference that holds it)
    for (const tagtables::Run& run : runs)
        for (uintptr_t q = run.lo; q < run.hi; q += tagtables::kRefBytes) {
            Ref r{q, 0, 0};
            if (!tagtables::IsReference(q, &r.link, &r.tag)) continue;
            refs.push_back(r);
            entries.emplace(r.tag, r.link);
        }
    int all = 0;
    for (const Rule& rule : rules) {
        int found = 0, written = 0;
        uint64_t to = 0;
        for (const Ref& r : refs) {
            if (r.tag == rule.to || !InList(rule.from, rule.fromCount, r.tag)) continue;
            ++found;
            if (!to) {
                const auto e = entries.find(rule.to);
                to = e != entries.end() ? e->second : tagtables::FindEntry(static_cast<uintptr_t>(r.link), rule.to);
                if (!to) {
                    LOG("%s: %s: the entry of tag %08X wasn't found near %08X's: not changed", who.c_str(), rule.what, rule.to, r.tag);
                    break;
                }
            }
            tagtables::Write w{r.at, r.link, to, r.tag, rule.to};
            if (tagtables::Put(w)) {
                t.writes.push_back(w);
                ++written;
            }
        }
        LOG("%s: %s: %d of %d references set to %08X", who.c_str(), rule.what, written, found, rule.to);
        all += written;
    }
    return all;
}

std::wstring Wide(const char* s) {
    const int len = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    std::wstring w(len > 0 ? len - 1 : 0, L'\0');
    if (len > 1) MultiByteToWideChar(CP_UTF8, 0, s, -1, w.data(), len);
    return w;
}

// One of the page's lists: "Default", then `n` names (under kReadyMadeHeading when the palette follows), then the palette.
void AddList(const std::wstring& ini, const wchar_t* section, const char* const* names, int n, bool palette = false) {
    std::wstring list = std::wstring(kDefaultName) + L"=0";
    list.push_back(L'\0');
    auto line = [&](const std::wstring& text) {
        list += text;
        list.push_back(L'\0');
    };
    if (palette && n) line(L"# " + Wide(ct::kReadyMadeHeading));
    for (int i = 0; i < n; ++i) line(Wide(names[i]) + L"=" + std::to_wstring(i + 1));
    for (int i = 0; palette && i < ct::kPaletteCount; ++i) {
        if (*ct::kPaletteHeadings[i]) line(L"# " + Wide(ct::kPaletteHeadings[i]));
        wchar_t colour[16];
        std::swprintf(colour, std::size(colour), L", %06X", ct::kPaletteRgb[i]);
        line(Wide(ct::kPaletteNames[i]) + L"=" + std::to_wstring(n + i + 1) + colour);
    }
    list.push_back(L'\0');
    WriteList(section, list.c_str(), ini.c_str());
}

}  // namespace

void WriteLists(const std::wstring& ini) {
    // The lists of colours the page doesn't offer go (a build that offered them wrote them).
    auto drop = [&](const wchar_t* section) { WritePrivateProfileStringW(section, nullptr, nullptr, ini.c_str()); };
    if (kClothOffered) {
        AddList(ini, L"ColourShirt", ct::kShirtNames, ct::kShirtCount, true);
        AddList(ini, L"ColourBright", ct::kBrightNames, ct::kBrightCount);
    } else {
        drop(L"ColourShirt");
        drop(L"ColourBright");
    }
    if (kGearOffered) {
        AddList(ini, L"ColourLeather", ct::kLeatherNames, ct::kLeatherCount, true);
        AddList(ini, L"ColourMetal", ct::kMetalNames, ct::kMetalCount);
        AddList(ini, L"ColourWear", ct::kWearNames, ct::kWearCount);
        AddList(ini, L"ColourPart", nullptr, 0, true);
    } else {
        for (const wchar_t* section : {L"ColourLeather", L"ColourMetal", L"ColourWear", L"ColourPart"}) drop(section);
    }
}

int Count(const char* which) {
    const std::string w = which;
    return w == "shirt" ? ct::kShirtCount : w == "leather" ? ct::kLeatherCount : w == "metal" ? ct::kMetalCount : ct::kWearCount;
}

void Set(const Choice& in) {
    Choice c = in;
    if (!kClothOffered) {  // the colours the page doesn't offer stay the game's
        c.shirt = 0;
        c.bright[0] = 0;
    }
    if (!kGearOffered) {
        c.leather = c.leatherBright = c.metal = c.wear = 0;
        for (int k = 1; k < ct::kParts; ++k) c.part[k] = c.bright[k] = 0;
    }
    Choice n;
    n.shirt = c.shirt > 0 && c.shirt <= ct::kShirtCount ? c.shirt : 0;
    n.leather = c.leather > 0 && c.leather <= ct::kLeatherCount ? c.leather : 0;
    n.leatherOwn = std::clamp(c.leather - ct::kLeatherCount, 0, ct::kPaletteCount);
    n.leatherBright = n.leatherOwn ? std::clamp(c.leatherBright, 0, ct::kBrightCount) : 0;  // only an own colour has one
    n.metal = std::clamp(c.metal, 0, ct::kMetalCount);
    n.wear = std::clamp(c.wear, 0, ct::kWearCount);
    for (int k = 0; k < ct::kParts; ++k) {
        n.part[k] = std::clamp(k == 0 ? c.shirt - ct::kShirtCount : c.part[k], 0, ct::kPaletteCount);
        n.bright[k] = std::clamp(c.bright[k], 0, ct::kBrightCount);
    }
    if (n == g_choice) return;
    g_lastCheck = 0;  // looked at with the next frame
    for (int k = 0; k < ct::kParts && n.OwnParts(); ++k)
        LOG("colours: cloth part %d: %s, brightness %s", k + 1, n.part[k] ? ct::kPaletteNames[n.part[k] - 1] : "default",
            n.bright[k] ? ct::kBrightNames[n.bright[k] - 1] : "default");
    LOG("colours: shirt %s, leather %s, metal %s, wear %s", n.shirt ? ct::kShirtNames[n.shirt - 1] : "default",
        n.leather ? ct::kLeatherNames[n.leather - 1] : n.leatherOwn ? ct::kPaletteNames[n.leatherOwn - 1] : "default", n.metal ? ct::kMetalNames[n.metal - 1] : "default",
        n.wear ? ct::kWearNames[n.wear - 1] : "default");
    g_choice = n;
}

void ReleaseDresses() {
    for (Table& t : g_tables) {
        if (t.slot != kDressSlot || (t.applied.empty() && t.writes.empty())) continue;
        if (skins::LoadedObject(t.id, tagtables::kBuildTableClass) == t.obj) tagtables::PutBack(t.writes, ("colours (" + t.name + ")").c_str(), "colours");
        t.writes.clear();
        t.applied.clear();
        g_lastCheck = 0;  // put on again with the next frame if still wanted
    }
}

void AfterLoadingScreen() {
    for (Table& t : g_tables) {
        t.failed.clear();
        t.runsObj = 0;  // walked again after a loading screen
    }
}

std::string Frame(bool allowed, bool& rebuilt) {
    rebuilt = false;
    const ULONGLONG now = GetTickCount64();
    // Once a second; a new choice at once, and its rebuild as soon as it has settled (as clothes.cpp).
    if (!allowed || (now - g_lastCheck < kCheckMs && !(g_needRebuild && now - g_changedAt >= kSettleMs))) return "";
    g_lastCheck = now;
    MakeTables();
    std::string msg;
    int tried = 0, nothing = 0;
    for (Table& t : g_tables) {
        const std::string key = Key(t);
        if (key.empty() && t.applied.empty()) continue;
        const uintptr_t obj = skins::LoadedObject(t.id, tagtables::kBuildTableClass);
        if (!t.applied.empty() && (obj != t.obj || !tagtables::StillOurs(t.writes))) {  // loaded anew or written over
            LOG("colours (%s): the table was %s: its colours are the game's again", t.name.c_str(), obj != t.obj ? "loaded anew or let go" : "written over");
            t.writes.clear();
            t.applied.clear();
        }
        if (!obj && !key.empty() && t.slot >= kLeatherRowSlot && t.saidMissing != key) {
            LOG("colours (%s): the leather set's table isn't loaded: the slot keeps its leather until it is", t.name.c_str());
            t.saidMissing = key;
        }
        if (key == t.applied || !obj) continue;
        if (!t.applied.empty()) {
            tagtables::PutBack(t.writes, ("colours (" + t.name + ")").c_str(), "colours");
            t.applied.clear();
            g_needRebuild = true;
            g_changedAt = now;
        }
        if (key.empty() || key == t.failed) continue;
        ++tried;
        const bool kept = t.runsObj == obj;
        int done = Apply(t, obj, Rules(t));
        if (!done && kept) {  // the kept runs may be out of date: walk again once
            t.runsObj = 0;
            done = Apply(t, obj, Rules(t));
        }
        if (done) {
            t.applied = key;
            t.obj = obj;
            g_needRebuild = true;
            g_changedAt = now;
        } else {
            t.failed = key;
            t.runsObj = 0;
            ++nothing;
        }
    }
    if (tried && nothing == tried) msg = kMsgNotFound;
    if (g_needRebuild && now - g_changedAt >= kSettleMs && !skins::RebuildPending()) {
        g_needRebuild = false;
        LOG("colours: rebuilding the hero to show the colours");
        rebuilt = heroes::Rebuild();
        if (rebuilt) skins::Rebuilt();
    }
    return msg;
}

}  // namespace colours
