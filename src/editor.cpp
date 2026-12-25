#include "editor.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "camdata.h"
#include "custom.h"
#include "heroes.h"
#include "log.h"
#include "skins.h"
#include "ModMenuAPI.h"
#include "inifile.h"

namespace editor {
namespace {

// ---- Tuning ----
constexpr ULONGLONG kCheckMs = 250;            // how often the worn skin's sets are checked
constexpr ULONGLONG kSettleMs = 400;           // a change shows once the page has stayed the same this long (arrows)
constexpr uintptr_t kSetPathFirst = 0x10;      // tag list record object +0x10 -> a block...
constexpr uintptr_t kSetPathSecond = 0x48;     // ...+0x48 -> its tag set
constexpr uintptr_t kRefBytes = 0x10;          // a reference: {entry pointer, u64 tag}
constexpr uintptr_t kSetLook = 0x400;          // bytes of the set looked through for its first reference
constexpr uintptr_t kSetMaxBytes = 0x1000;     // the most a set may span
constexpr int kMaxGap = 4;                     // slots that are not references the set may have in a row (test 10: one)
constexpr uintptr_t kDumpBytes = 0x300;        // of each set, to the log the first time it is read
// A list loaded during play (not at a loading screen) is not at the path above (0.5.0's game test 2): its set is
// looked for from the record's object, known by its tags (the record's own, from Look.txt's "tags" lines).
constexpr int kWalkDepth = 4;                  // pointers followed from the object
constexpr size_t kWalkNodes = 4000;            // places read, at most, per walk
constexpr uintptr_t kWalkBytes = 0x400;        // bytes read at each place (0x100 if those can't be)
constexpr ULONGLONG kWalkEveryMs = 2000;       // a list not found is walked for again after this long
constexpr int kMaxWalks = 15;                  // walks per loaded list before it is given up on (logged)
constexpr uintptr_t kWalkRefWithin = 0x200;    // a found set's first reference is this near the place pointed to (the
                                               // game's sets: +0x140); further in, it is another place's bytes (an
                                               // old copy left in memory nearby: the stand-in's scene caught one)
constexpr int kMinTagsSmall = 3;               // a list with fewer tags than this: all of them must be in its set
constexpr uintptr_t kEntryBytes = 0x18;        // a dictionary entry: {name pointer, u64 tag, index}
constexpr int kEntryScan = 400000;             // entries looked at on each side of a known one for a tag
constexpr uint32_t kBuildTableClass = 0x22ECBE63;  // CRC32("BuildTable")
constexpr size_t kMaxLines = 20000;            // lines read from Look.txt
constexpr char kDefaultName[] = "Skin's default";
// A skin whose hair is its own piece (its set says "no hair style": Victoria): a style or colour goes on top of it
// (0.5.0's game test 4), said in those two lists.
constexpr char kNoHairTag[] = "ACD_CharacterTagSelection_Hair_Set_None";
constexpr char kOwnHairNote[] = "this skin's own hair stays: these go on top of it";
constexpr char kOwnHairGroups[][16] = {"HairStyle", "HairVariation", "HairColour"};
constexpr wchar_t kPageSection[] = L"Look";
constexpr wchar_t kListPrefix[] = L"Look";     // + a group key: that drop-down's list ([LookHead]...)
constexpr wchar_t kSkinPrefix[] = L"Look: ";   // + a skin name: its choices
constexpr wchar_t kShownKey[] = L"Skin";       // [Look] Skin=: which skin the page edits (shown, not changeable)
constexpr wchar_t kStartedKey[] = L"Started";  // [Look: <skin>] Started=1: its first choices (a preset) were put on
constexpr char kModName[] = "Character Editor";     // the menu file's [Mod] Name
// The custom heroes' pages (custom.h; Look.txt "custom" / "default" / "customonly" lines).
constexpr char kCustomDefaultName[] = "Default";  // a custom hero's "Default": the look it starts with
constexpr const char* kMenOnlyGroups[] = {"Beard", "BeardVariation"};  // not offered on a woman's custom page
constexpr char kCustomOnlyNote[] = "for a custom hero only (Skins page)";

// ---- Messages ----
constexpr char kMsgOwnLook[] = "%s's own look can't be edited yet: it isn't built from the game's character options. Choose a skin to edit.";
constexpr char kOwnName[] = "%s (own look)";  // the own look's name on the page and in [Look: <name>]
constexpr char kMsgNotEditable[] = "%s can't be edited: it isn't built from the game's character options.";
constexpr char kMsgNoGroup[] = "%s has no %s to change.";
constexpr char kShownOwn[] = "%s's own look (not built from character options: can't be edited yet)";
constexpr char kShownNotEditable[] = "%s (can't be edited)";
constexpr char kShownLoading[] = "%s (loading)";
constexpr char kShownUnreadable[] = "%s (its options were not found: see CharacterEditor.log)";

struct Option {
    uint32_t tag = 0;
    std::string name, shown;
    char side = '-';  // 'F' women's bodies only, 'M' men's, '-' both
};
struct Group {
    std::string key, label;
    std::vector<Option> opts;
    bool customOnly = false;  // shown on a custom hero's page only (Height)
};
// A custom hero's template tag list: its clothing slots are free room for the options it has no slot for (the
// Customizer's way: a tag counts wherever it sits); the free slots left hold the filler (the template's clothing tags
// would cover the hero's gear: live 2026-12-23).
struct CustomList {
    uint32_t filler = 0;
    std::unordered_set<uint32_t> free;               // the free slots' own tags
    std::vector<std::pair<int, uint32_t>> defaults;  // group -> the tag a "Default" choice is (the look it starts with)
};
struct LookLists {
    char side = '-';
    std::vector<unsigned long long> lists;
};
struct Ref {
    uintptr_t at = 0;         // the reference (its tag at +8)
    uint64_t link = 0;        // the game's own: its entry...
    uint32_t tag = 0;         // ...and tag
};
struct Snap {
    uintptr_t set = 0;        // where the set was when its originals were read
    std::vector<Ref> refs;
    std::string why;          // why it couldn't be read last time ("" = it could)
    std::vector<uintptr_t> hops;  // how it was reached from the record's object: pointers at these offsets, then...
    uintptr_t last = 0;           // ...its first reference this far in (the place may have been freed since: the
                                  // route is followed again each time, never the old place itself)
    uintptr_t object = 0;     // the record object last walked from, and when / how often
    ULONGLONG walkedAt = 0;
    int walks = 0;
};
// The page as last written: whose it is and what each drop-down's numbers mean.
struct Page {
    int hero = 0;
    std::string skin;                         // "" = the own look
    unsigned long long look = 0;
    bool editable = false;
    bool known = false;                       // the skin's sets were read (which groups it has is known)
    bool unreadable = false;                  // its lists are loaded, but no tag set was found in them
    bool ownHair = false;                     // its set's hair style is "no hair": its hair is a piece of its own
    bool custom = false;                      // a custom hero's page (custom.h): every group, defaults = its start look
    std::vector<std::vector<int>> shown;      // per group: option indexes of drop-down values 1, 2...
    std::vector<int> count;                   // per group: the skin's references of it (known only)
    std::vector<int> values;                  // per group: the value written
    std::vector<std::wstring> lists;          // per group: the list written
    std::wstring shownText;
};

std::wstring g_ini;
bool g_on = false;
std::vector<Group> g_groups;
std::unordered_map<uint32_t, int> g_groupOf;                 // tag -> group
std::unordered_map<std::string, uint32_t> g_tagByName;       // option tag name -> tag
std::unordered_map<uint32_t, const Option*> g_optOf;
std::unordered_map<unsigned long long, LookLists> g_looks;
std::map<std::string, std::map<std::string, uint32_t>> g_choices;  // skin -> group key -> tag
std::unordered_map<unsigned long long, Snap> g_snaps;        // tag list id -> its originals
std::unordered_map<uint32_t, uintptr_t> g_entryOf;           // tag -> its dictionary entry (they never move)
std::unordered_map<unsigned long long, std::unordered_set<uint32_t>> g_ownTags;  // tag list id -> its record's tags
std::unordered_map<unsigned long long, std::vector<std::pair<int, uint32_t>>> g_presets;  // look -> its first choices
std::unordered_map<unsigned long long, CustomList> g_custom;  // a custom hero's template list -> its free room
Page g_page;
ULONGLONG g_lastCheck = 0, g_changedAt = 0;
bool g_needRebuild = false;
ModMenu_RefreshFn g_refresh = nullptr;
bool g_ownHairSeen = false;  // Apply with counts: a "no hair style" original among the page skin's references
int g_refreshLooks = 0;

std::wstring Wide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string Utf8(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::string Format(const char* fmt, const char* a, const char* b = "") {
    char buf[320];
    std::snprintf(buf, sizeof buf, fmt, a, b);
    return buf;
}

// (camdata's guarded read: crash notes know its faults are handled.)
bool Read(uintptr_t at, void* out, size_t n) { return at >= 0x10000 && camdata::SafeRead(at, out, n); }

template <class T>
bool Get(uintptr_t at, T& out) {
    return Read(at, &out, sizeof out);
}

bool Write64(uintptr_t at, uint64_t v) {
    __try {
        InterlockedExchange64(reinterpret_cast<volatile LONG64*>(at), static_cast<LONG64>(v));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool Pointerish(uint64_t v) { return v >= 0x10000 && !(v & 7) && !(v >> 47); }

// A dictionary entry: {name pointer (a string, not always 8-aligned; may be 0), u64 tag, index (high half 0)}.
// (Character Editor 0.5.0's game test: a stricter test found only 5 of Layla's 19 tags.)
bool IsEntry(uintptr_t e, uint32_t* tag = nullptr) {
    uint64_t v[3] = {};
    if (e < 0x10000 || (e & 7) || !Read(e, v, sizeof v)) return false;
    if ((v[0] && v[0] < 0x10000) || (v[0] >> 47) || (v[1] >> 32) || !v[1] || (v[2] >> 32)) return false;
    if (tag) *tag = static_cast<uint32_t>(v[1]);
    return true;
}

// A reference: {entry pointer, u64 tag} whose entry holds that tag at +8 (nothing else of the entry is asked for).
bool IsReference(uintptr_t r, uint64_t* link = nullptr, uint32_t* tag = nullptr) {
    uint64_t v[2] = {}, held = 0;
    if (r < 0x10000 || (r & 7) || !Read(r, v, sizeof v)) return false;
    if ((v[1] >> 32) || !v[1] || !Pointerish(v[0]) || !Get(static_cast<uintptr_t>(v[0]) + 8, held) || held != v[1]) return false;
    if (link) *link = v[0];
    if (tag) *tag = static_cast<uint32_t>(v[1]);
    return true;
}

// The first time a set is read: its bytes to the log, each 16 bytes marked as a reference (and its option) or not.
void DumpSet(unsigned long long id, uintptr_t set) {
    LOG("editor: tag list %llX's set at %p, the first 0x%zX bytes:", id, reinterpret_cast<void*>(set), static_cast<size_t>(kDumpBytes));
    for (uintptr_t r = set; r < set + kDumpBytes; r += kRefBytes) {
        uint64_t v[2] = {}, e[3] = {};
        if (!Read(r, v, sizeof v)) break;
        const bool ref = IsReference(r);
        if (Pointerish(v[0])) Read(static_cast<uintptr_t>(v[0]), e, sizeof e);
        const auto o = g_optOf.find(static_cast<uint32_t>(v[1]));
        LOG("editor:   +%03zX %016llX %016llX %s%s  (at the pointer: %llX %llX %llX)", static_cast<size_t>(r - set), v[0], v[1],
            ref ? "reference" : "-", ref && o != g_optOf.end() ? (" " + o->second->name).c_str() : "", e[0], e[1], e[2]);
    }
}

// The tag's entry in the table around a known entry (0 = not there).
uintptr_t FindEntry(uintptr_t known, uint32_t tag) {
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

// The run of references from the first one at or after `from` (within kSetLook), gaps of up to kMaxGap slots
// allowed: its first reference (0 = none).
uintptr_t RunAt(uintptr_t from, std::vector<Ref>& refs) {
    refs.clear();
    uintptr_t r = from;
    while (r < from + kSetLook && !IsReference(r)) r += 8;
    if (r >= from + kSetLook) return 0;
    const uintptr_t first = r;
    int gap = 0;
    for (; r < first + kSetMaxBytes && gap <= kMaxGap; r += kRefBytes) {
        Ref x;
        if (IsReference(r, &x.link, &x.tag)) {
            x.at = r;
            refs.push_back(x);
            gap = 0;
        } else {
            ++gap;
        }
    }
    return first;
}

// Whether a run is the list's own set: at least half of its record's tags are in it, and hardly any tag that is
// neither the record's nor a Look option (one the page wrote). Without known tags (an old Look.txt), any run is.
bool IsListSet(unsigned long long id, const std::vector<Ref>& refs) {
    if (refs.empty()) return false;
    const auto it = g_ownTags.find(id);
    if (it == g_ownTags.end() || it->second.empty()) return true;
    const std::unordered_set<uint32_t>& own = it->second;
    std::unordered_set<uint32_t> matched;
    size_t strays = 0;
    // A custom hero's template holds mostly the page's options once written (its free slots, its head and hair): they
    // count as its own (customhero stand-in scene: 2 of its 8 tags were left, and the set was lost).
    const bool customList = g_custom.count(id) > 0;
    for (const Ref& r : refs) {
        if (own.count(r.tag) || (customList && g_groupOf.count(r.tag))) matched.insert(r.tag);
        else if (!g_groupOf.count(r.tag)) ++strays;
    }
    const size_t need = own.size() < kMinTagsSmall ? 1 : own.size() / 2;
    return matched.size() >= need && strays <= std::max<size_t>(1, refs.size() / 10);
}

// Looks for the list's set from its record's object: every pointer kWalkDepth deep, kWalkBytes at each place.
uintptr_t Walk(unsigned long long id, uintptr_t obj, std::vector<Ref>& refs, std::vector<uintptr_t>& hops, uintptr_t& last, size_t& places) {
    const auto it = g_ownTags.find(id);
    if (it == g_ownTags.end() || it->second.empty()) return 0;  // nothing to know it by
    const std::unordered_set<uint32_t>& own = it->second;
    struct Node {
        uintptr_t at;
        int depth;
        std::vector<uintptr_t> hops;
    };
    std::deque<Node> todo{{obj, 0, {}}};
    std::unordered_set<uintptr_t> seen;
    std::vector<uint64_t> buf(kWalkBytes / 8);
    places = 0;
    while (!todo.empty() && places < kWalkNodes) {
        const Node n = todo.front();
        todo.pop_front();
        if (!seen.insert(n.at).second) continue;
        size_t words = buf.size();
        if (!Read(n.at, buf.data(), words * 8)) {
            words = 0x100 / 8;
            if (!Read(n.at, buf.data(), words * 8)) continue;
        }
        ++places;
        for (size_t w = 0; w < words; ++w) {
            const uint64_t v = buf[w];
            if (w + 1 < words && w * 8 <= kWalkRefWithin && Pointerish(v) && buf[w + 1] && !(buf[w + 1] >> 32) && own.count(static_cast<uint32_t>(buf[w + 1]))) {
                const uintptr_t at = n.at + w * 8;
                if (IsReference(at)) {
                    std::vector<Ref> got;
                    const uintptr_t first = RunAt(at, got);
                    if (first == at && IsListSet(id, got)) {
                        hops = n.hops;
                        last = w * 8;
                        refs = got;
                        return first;
                    }
                }
            }
            // Pointers on a 4-byte grid too: a record keeps its block of objects at +0x1C, packed after a 4-byte count
            // (a live memory test; 0.5.0's game test 3: an 8-byte grid walk never found a list loaded during play).
            for (size_t half = 0; half < 2 && n.depth < kWalkDepth; ++half) {
                uint64_t p = v;
                if (half) {
                    if (w + 1 >= words) break;
                    std::memcpy(&p, reinterpret_cast<const unsigned char*>(buf.data()) + w * 8 + 4, 8);
                }
                if (!Pointerish(p) || seen.count(static_cast<uintptr_t>(p))) continue;
                Node next{static_cast<uintptr_t>(p), n.depth + 1, n.hops};
                next.hops.push_back(w * 8 + half * 4);
                todo.push_back(std::move(next));
            }
        }
    }
    return 0;
}

// The list's set: where it was last time, else at the direct path, else by a walk from its object (throttled).
// Its first reference (0 = not found: why says why; empty = a set at the path with no references, for the log).
// The place a route leads to from the object (0 = it breaks).
uintptr_t Follow(uintptr_t obj, const std::vector<uintptr_t>& hops) {
    uintptr_t at = obj;
    for (uintptr_t h : hops) {
        uint64_t v = 0;
        if (!Get(at + h, v) || !Pointerish(v)) return 0;
        at = static_cast<uintptr_t>(v);
    }
    return at;
}

std::string RouteText(const std::vector<uintptr_t>& hops, uintptr_t last) {
    std::string t = "object";
    char buf[24];
    for (uintptr_t h : hops) {
        std::snprintf(buf, sizeof buf, "+0x%zX>", static_cast<size_t>(h));
        t += buf;
    }
    std::snprintf(buf, sizeof buf, "+0x%zX", static_cast<size_t>(last));
    return t + buf;
}

uintptr_t FindSet(unsigned long long id, uintptr_t obj, Snap& s, std::vector<Ref>& refs, std::string& why, uintptr_t& empty) {
    if (!s.hops.empty())  // the route it was found by last time (a walk's)
        if (const uintptr_t base = Follow(obj, s.hops))
            if (RunAt(base + s.last, refs) == base + s.last && IsListSet(id, refs)) return base + s.last;
    if (const uintptr_t set = Follow(obj, {kSetPathFirst, kSetPathSecond})) {
        const uintptr_t r = RunAt(set, refs);
        if (r && IsListSet(id, refs)) return r;
        if (!r) empty = set;
    }
    char buf[200];
    if (obj != s.object) {
        s.object = obj;
        s.walks = 0;
        s.walkedAt = 0;
    }
    const ULONGLONG now = GetTickCount64();
    if (s.walks >= kMaxWalks) {
        std::snprintf(buf, sizeof buf, "not at its path, and %d walks from its object %p did not find it: given up until it loads again", kMaxWalks,
                      reinterpret_cast<void*>(obj));
        why = buf;
        return 0;
    }
    std::snprintf(buf, sizeof buf, "not at its path (object %p): looked for from its object every %.0f s", reinterpret_cast<void*>(obj), kWalkEveryMs / 1000.0);
    why = buf;
    if (s.walkedAt && now - s.walkedAt < kWalkEveryMs) return 0;
    s.walkedAt = now;
    ++s.walks;
    std::vector<uintptr_t> hops;
    uintptr_t last = 0;
    size_t places = 0;
    const uintptr_t r = Walk(id, obj, refs, hops, last, places);
    if (r) {
        s.hops = hops;
        s.last = last;
        LOG("editor: tag list %llX: found by a walk from its object %p: %s (%zu places read)", id, reinterpret_cast<void*>(obj),
            RouteText(hops, last).c_str(), places);
        why.clear();
        return r;
    }
    LOG("editor: tag list %llX: walk %d from its object %p: not found (%zu places read)", id, s.walks, reinterpret_cast<void*>(obj), places);
    refs.clear();
    return 0;
}

// The look's sets, read and remembered: their originals per tag list (read again when a list's set moved: loaded again).
// earlier: the lists read before that can't be read now (their set moved and isn't found yet): they still count for
// which groups the look has (else the page showed only "Default" while a list was lost: the Foreigner, game test
// 2026-12-23), and nothing is written to them.
std::vector<Snap*> Sets(unsigned long long look, bool& anyLoaded, std::vector<Snap*>* earlier = nullptr) {
    std::vector<Snap*> out;
    anyLoaded = false;
    const auto it = g_looks.find(look);
    if (it == g_looks.end()) return out;
    for (unsigned long long id : it->second.lists) {
        const uintptr_t obj = skins::LoadedObject(id, kBuildTableClass);
        std::string why;
        std::vector<Ref> refs;
        uintptr_t empty = 0;  // a set with no references found in it (its bytes go to the log)
        Snap& s = g_snaps[id];
        const uintptr_t set = obj ? FindSet(id, obj, s, refs, why, empty) : 0;
        if (!obj) why = "not loaded: " + skins::RecordState(id);
        if (why != s.why) {  // each change of why a list can't be read is logged once
            if (!why.empty()) LOG("editor: tag list %llX can't be read: %s", id, why.c_str());
            if (empty) DumpSet(id, empty);
            if (why.empty() && !s.why.empty()) LOG("editor: tag list %llX can be read again", id);
            s.why = why;
        }
        if (obj) anyLoaded = true;
        if (!set) {
            if (earlier && !s.refs.empty()) earlier->push_back(&s);
            continue;
        }
        if (!s.set) DumpSet(id, set);
        if (s.set != set || s.refs.empty()) {
            if (s.set) LOG("editor: tag list %llX: its set moved (loaded again): its own tags read again", id);
            s.set = set;
            s.refs = refs;
            int ours = 0;
            for (const Ref& r : refs) ours += g_groupOf.count(r.tag) ? 1 : 0;
            LOG("editor: tag list %llX: %zu tags at %p, %d of them the Look page's", id, refs.size(), reinterpret_cast<void*>(set), ours);
        }
        out.push_back(&s);
    }
    return out;
}

// The entry of a tag, looked for around the set's own entries (each table they sit in).
uintptr_t EntryOf(uint32_t tag, const std::vector<Snap*>& sets) {
    if (const auto it = g_entryOf.find(tag); it != g_entryOf.end()) return it->second;
    std::vector<uintptr_t> tried;
    for (const Snap* s : sets)
        for (const Ref& r : s->refs) {
            const uintptr_t e = static_cast<uintptr_t>(r.link);
            bool close = false;  // (not "near": the Windows headers define it as nothing)
            for (uintptr_t t : tried) close = close || (e > t ? e - t : t - e) < 0x1000;
            if (close) continue;
            tried.push_back(e);
            if (const uintptr_t found = FindEntry(e, tag)) {
                g_entryOf[tag] = found;
                return found;
            }
        }
    return 0;
}

// Puts a skin's choices into its look's loaded sets (write: else only reads them): how many references were written.
// count: per group, the skin's references of it (when its sets were read).
int Apply(const std::string& skin, unsigned long long look, std::vector<int>* count, bool& known, bool write = true, bool* loaded = nullptr) {
    bool anyLoaded = false;
    std::vector<Snap*> earlier;
    const std::vector<Snap*> sets = Sets(look, anyLoaded, &earlier);
    known = !sets.empty();
    if (loaded) *loaded = anyLoaded;
    if (count) count->assign(g_groups.size(), 0);
    const auto ci = g_choices.find(skin);
    const auto cu = g_custom.find(look);
    const CustomList* cl = cu != g_custom.end() ? &cu->second : nullptr;
    // What a group is to hold: the choice, else (a custom hero) its start look, else 0 (the set's own).
    auto chosen = [&](int g) -> uint32_t {
        if (ci != g_choices.end())
            if (const auto c = ci->second.find(g_groups[g].key); c != ci->second.end()) return c->second;
        if (cl)
            for (const auto& [dg, tag] : cl->defaults)
                if (dg == g) return tag;
        return 0;
    };
    int written = 0;
    // Writes one reference (its entry found for the tag): whether it was written.
    auto put = [&](const Ref& r, uint32_t want, uint64_t wantLink) {
        if (want != r.tag) {
            wantLink = EntryOf(want, sets);
            if (!wantLink) {
                LOG("editor: %s: %s's entry was not found in the dictionary tables: left as it is", skin.c_str(),
                    g_optOf.count(want) ? g_optOf[want]->name.c_str() : "?");
                return false;
            }
        }
        uint64_t link = 0, tag = 0;
        if (!Get(r.at, link) || !Get(r.at + 8, tag)) return false;
        if (link == wantLink && tag == want) return false;
        if (!Write64(r.at, wantLink) || !Write64(r.at + 8, want)) return false;
        LOG("editor: %s: %p: %s -> %s", skin.c_str(), reinterpret_cast<void*>(r.at),
            g_optOf.count(static_cast<uint32_t>(tag)) ? g_optOf[static_cast<uint32_t>(tag)]->name.c_str() : "?",
            g_optOf.count(want) ? g_optOf[want]->name.c_str() : (cl && want == cl->filler ? "(filler)" : "?"));
        return true;
    };
    if (cl) {  // every group can be offered: the free slots hold what the set has no slot for
        if (count) {
            const auto li = g_looks.find(look);
            const bool woman = li != g_looks.end() && li->second.side == 'F';
            for (size_t g = 0; g < g_groups.size(); ++g) {
                bool menOnly = false;
                for (const char* k : kMenOnlyGroups) menOnly = menOnly || g_groups[g].key == k;
                (*count)[g] = woman && menOnly ? 0 : 1;
            }
        }
        if (write)
            for (Snap* s : sets) {
                std::vector<bool> has(g_groups.size(), false);
                std::vector<const Ref*> free;
                for (const Ref& r : s->refs) {
                    if (cl->free.count(r.tag)) free.push_back(&r);
                    else if (const auto gi = g_groupOf.find(r.tag); gi != g_groupOf.end()) has[gi->second] = true;
                }
                size_t next = 0;
                for (size_t g = 0; g < g_groups.size(); ++g) {
                    const uint32_t want = has[g] ? 0 : chosen(static_cast<int>(g));
                    if (!want) continue;
                    if (next >= free.size()) {
                        LOG("editor: %s: no free slot left for %s: left out", skin.c_str(), g_groups[g].key.c_str());
                        continue;
                    }
                    written += put(*free[next++], want, 0) ? 1 : 0;
                }
                for (; next < free.size(); ++next) written += put(*free[next], cl->filler, 0) ? 1 : 0;
            }
    }
    if (count && known && !cl)
        for (const Snap* s : earlier)
            for (const Ref& r : s->refs)
                if (const auto gi = g_groupOf.find(r.tag); gi != g_groupOf.end()) ++(*count)[gi->second];
    for (Snap* s : sets)
        for (const Ref& r : s->refs) {
            const auto gi = g_groupOf.find(r.tag);
            if (gi == g_groupOf.end()) continue;
            if (count && !cl) {
                ++(*count)[gi->second];
                if (g_optOf.count(r.tag) && g_optOf[r.tag]->name == kNoHairTag) g_ownHairSeen = true;
            }
            if (!write) continue;
            const uint32_t pick = chosen(gi->second);
            written += put(r, pick ? pick : r.tag, r.link) ? 1 : 0;
        }
    return written;
}

bool Fits(const Option& o, char side) { return o.side == '-' || side == '-' || o.side == side; }

void Refresh() {
    if (!g_refresh && g_refreshLooks < 600) {
        ++g_refreshLooks;
        if (HMODULE m = GetModuleHandleW(L"ModMenu.asi")) g_refresh = reinterpret_cast<ModMenu_RefreshFn>(GetProcAddress(m, "ModMenu_Refresh"));
    }
    if (g_refresh) g_refresh(kModName);
}

// Writes the Look page for the skin shown: its lists, values and name. Only what changed is written.
void WritePage(bool force) {
    bool changed = force;
    const char* hero = heroes::Name(static_cast<heroes::Hero>(g_page.hero));
    const auto li = g_looks.find(g_page.look);
    const char side = li != g_looks.end() ? li->second.side : '-';
    std::string shownText = g_page.custom                ? g_page.skin
                            : g_page.skin.empty()        ? Format(kShownOwn, hero)
                            : !g_page.editable           ? Format(kShownNotEditable, g_page.skin.c_str())
                            : g_page.unreadable          ? Format(kShownUnreadable, g_page.skin.c_str())
                            : !g_page.known              ? Format(kShownLoading, g_page.skin.c_str())
                                                         : g_page.skin;
    if (Wide(shownText) != g_page.shownText) {
        g_page.shownText = Wide(shownText);
        WritePrivateProfileStringW(kPageSection, kShownKey, g_page.shownText.c_str(), g_ini.c_str());
        changed = true;
    }
    g_page.shown.resize(g_groups.size());
    g_page.values.resize(g_groups.size(), -1);
    g_page.lists.resize(g_groups.size());
    const auto ci = g_choices.find(g_page.skin);
    for (size_t g = 0; g < g_groups.size(); ++g) {
        std::vector<int>& shown = g_page.shown[g];
        shown.clear();
        std::wstring list = Wide(g_page.custom ? kCustomDefaultName : kDefaultName) + L"=0";
        list.push_back(L'\0');
        const bool has = g_page.editable && (!g_page.known || (g < g_page.count.size() && g_page.count[g] > 0)) &&
                         (g_page.custom || !g_groups[g].customOnly);
        if (g_groups[g].customOnly && !g_page.custom && !g_page.skin.empty()) {
            list += L"# " + Wide(kCustomOnlyNote);
            list.push_back(L'\0');
        } else if (has) {
            for (const char* k : kOwnHairGroups)
                if (g_page.ownHair && g_groups[g].key == k) {
                    list += L"# " + Wide(kOwnHairNote);
                    list.push_back(L'\0');
                }
            for (size_t i = 0; i < g_groups[g].opts.size(); ++i)
                if (Fits(g_groups[g].opts[i], side)) {
                    shown.push_back(static_cast<int>(i));
                    list += Wide(g_groups[g].opts[i].shown) + L"=" + std::to_wstring(shown.size());
                    list.push_back(L'\0');
                }
        } else if (!g_page.skin.empty()) {
            list += L"# " + Wide(g_page.editable ? "this skin has none" : "this skin can't be edited");
            list.push_back(L'\0');
        }
        list.push_back(L'\0');
        if (list != g_page.lists[g]) {
            g_page.lists[g] = list;
            WriteList((kListPrefix + Wide(g_groups[g].key)).c_str(), list.c_str(), g_ini.c_str());
            changed = true;
        }
        int value = 0;
        if (ci != g_choices.end())
            if (const auto c = ci->second.find(g_groups[g].key); c != ci->second.end())
                for (size_t k = 0; k < shown.size(); ++k)
                    if (g_groups[g].opts[shown[k]].tag == c->second) value = static_cast<int>(k + 1);
        if (value != g_page.values[g]) {
            g_page.values[g] = value;
            WritePrivateProfileStringW(kPageSection, Wide(g_groups[g].key).c_str(), std::to_wstring(value).c_str(), g_ini.c_str());
            changed = true;
        }
    }
    if (changed) Refresh();
}

void Remember(const std::string& skin, const Group& g, uint32_t tag) {
    const std::wstring section = kSkinPrefix + Wide(skin);
    if (tag) {
        g_choices[skin][g.key] = tag;
        WritePrivateProfileStringW(section.c_str(), Wide(g.key).c_str(), Wide(g_optOf[tag]->name).c_str(), g_ini.c_str());
    } else {
        if (auto it = g_choices.find(skin); it != g_choices.end()) {
            it->second.erase(g.key);
            if (it->second.empty()) g_choices.erase(it);
        }
        WritePrivateProfileStringW(section.c_str(), Wide(g.key).c_str(), nullptr, g_ini.c_str());
    }
}

void ReadChoices() {
    std::vector<wchar_t> names(65536);
    const DWORD n = GetPrivateProfileSectionNamesW(names.data(), static_cast<DWORD>(names.size()), g_ini.c_str());
    const size_t prefix = wcslen(kSkinPrefix);
    for (const wchar_t* p = names.data(); p < names.data() + n && *p; p += wcslen(p) + 1) {
        if (_wcsnicmp(p, kSkinPrefix, prefix) != 0) continue;
        const std::string skin = Utf8(p + prefix);
        for (const Group& g : g_groups) {
            wchar_t buf[256];
            GetPrivateProfileStringW(p, Wide(g.key).c_str(), L"", buf, 256, g_ini.c_str());
            const std::string name = Utf8(buf);
            if (name.empty()) continue;
            const auto t = g_tagByName.find(name);
            if (t == g_tagByName.end() || g_groupOf[t->second] != &g - g_groups.data()) {
                LOG("editor: %s: %s=%s is not one of the Look page's options: left out", skin.c_str(), g.key.c_str(), name.c_str());
                continue;
            }
            g_choices[skin][g.key] = t->second;
        }
    }
}

}  // namespace

bool Install(const std::wstring& dataPath, const std::wstring& iniPath) {
    g_ini = iniPath;
    FILE* f = _wfopen(dataPath.c_str(), L"rb");
    if (!f) {
        LOG("editor: no %ls: the Look page has nothing to offer", dataPath.c_str());
        return false;
    }
    char line[1024];
    size_t lines = 0;
    std::unordered_map<std::string, int> groupIndex;
    while (std::fgets(line, sizeof line, f) && ++lines <= kMaxLines) {
        std::string s = line;
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
        if (s.empty() || s[0] == ';') continue;
        char word[16] = {}, key[64] = {};
        int used = 0;
        if (std::sscanf(s.c_str(), "%15s %63s %n", word, key, &used) < 2) continue;
        const std::string rest = s.substr(static_cast<size_t>(used));
        if (!std::strcmp(word, "group")) {
            groupIndex[key] = static_cast<int>(g_groups.size());
            g_groups.push_back({key, rest, {}});
        } else if (!std::strcmp(word, "opt")) {
            char side = 0, name[160] = {};
            unsigned tag = 0;
            int used2 = 0;
            const auto gi = groupIndex.find(key);
            if (gi == groupIndex.end() || std::sscanf(rest.c_str(), "%c %x %159s %n", &side, &tag, name, &used2) < 3 || !tag) continue;
            Option o{tag, name, rest.substr(static_cast<size_t>(used2)), side};
            if (o.shown.empty()) o.shown = o.name;
            g_groups[gi->second].opts.push_back(o);
            g_groupOf[tag] = gi->second;
            g_tagByName[o.name] = tag;
        } else if (!std::strcmp(word, "lists")) {
            LookLists l;
            const unsigned long long look = std::strtoull(key, nullptr, 16);
            const char* p = rest.c_str();
            if (*p) l.side = *p++;
            while (*p) {
                char* end = nullptr;
                const unsigned long long id = std::strtoull(p, &end, 16);
                if (end == p) break;
                if (id) l.lists.push_back(id);
                p = end;
            }
            if (look && !l.lists.empty()) g_looks[look] = l;
        } else if (!std::strcmp(word, "preset")) {  // preset <look> <group>=<option tag name>...
            const unsigned long long look = std::strtoull(key, nullptr, 16);
            char pick[256];
            int n = 0;
            for (const char* p = rest.c_str(); std::sscanf(p, "%255s%n", pick, &n) == 1; p += n) {
                char* eq = std::strchr(pick, '=');
                if (!eq) continue;
                *eq = 0;
                const auto gi = groupIndex.find(pick);
                const auto t = g_tagByName.find(eq + 1);
                if (gi != groupIndex.end() && t != g_tagByName.end() && g_groupOf[t->second] == gi->second) g_presets[look].push_back({gi->second, t->second});
                else LOG("editor: preset %llX: %s=%s is not one of the Look page's options: left out", look, pick, eq + 1);
            }
        } else if (!std::strcmp(word, "customonly")) {  // customonly <group>
            if (const auto gi = groupIndex.find(key); gi != groupIndex.end()) g_groups[gi->second].customOnly = true;
        } else if (!std::strcmp(word, "custom")) {  // custom <tag list> <filler tag> <free slots' tags...>
            CustomList& c = g_custom[std::strtoull(key, nullptr, 16)];
            const char* p = rest.c_str();
            char* end = nullptr;
            c.filler = static_cast<uint32_t>(std::strtoul(p, &end, 16));
            for (p = end; *p;) {
                const unsigned long v = std::strtoul(p, &end, 16);
                if (end == p) break;
                if (v) c.free.insert(static_cast<uint32_t>(v));
                p = end;
            }
        } else if (!std::strcmp(word, "default")) {  // default <tag list> <group>=<option tag name>...
            CustomList& c = g_custom[std::strtoull(key, nullptr, 16)];
            char pick[256];
            int n = 0;
            for (const char* p = rest.c_str(); std::sscanf(p, "%255s%n", pick, &n) == 1; p += n) {
                char* eq = std::strchr(pick, '=');
                if (!eq) continue;
                *eq = 0;
                const auto gi = groupIndex.find(pick);
                const auto t = g_tagByName.find(eq + 1);
                if (gi != groupIndex.end() && t != g_tagByName.end() && g_groupOf[t->second] == gi->second) c.defaults.push_back({gi->second, t->second});
                else LOG("editor: default %s: %s=%s is not one of the Look page's options: left out", key, pick, eq + 1);
            }
        } else if (!std::strcmp(word, "tags")) {
            const unsigned long long id = std::strtoull(key, nullptr, 16);
            std::unordered_set<uint32_t>& own = g_ownTags[id];
            for (const char* p = rest.c_str(); *p;) {
                char* end = nullptr;
                const unsigned long v = std::strtoul(p, &end, 16);
                if (end == p) break;
                if (v) own.insert(static_cast<uint32_t>(v));
                p = end;
            }
        }
    }
    std::fclose(f);
    for (const Group& g : g_groups)
        for (const Option& o : g.opts) g_optOf[o.tag] = &o;
    size_t opts = 0;
    for (const Group& g : g_groups) opts += g.opts.size();
    if (g_groups.empty() || !opts) {
        LOG("editor: %ls holds no options: the Look page has nothing to offer", dataPath.c_str());
        return false;
    }
    ReadChoices();
    for (auto it = g_custom.begin(); it != g_custom.end();) {  // a custom list needs its filler, free slots and lists line
        if (!it->second.filler || it->second.free.empty() || !g_looks.count(it->first)) {
            LOG("editor: custom tag list %llX: incomplete in Look.txt: left out", it->first);
            it = g_custom.erase(it);
        } else {
            ++it;
        }
    }
    LOG("editor: %zu option groups, %zu options, %zu skin looks with tag lists (%zu lists' own tags), %zu custom hero lists; %zu skins have choices",
        g_groups.size(), opts, g_looks.size(), g_ownTags.size(), g_custom.size(), g_choices.size());
    skins::SetBeforeRebuild(Prepare);
    g_on = true;
    return true;
}

void FromSave() {
    if (!g_on) return;
    g_choices.clear();
    ReadChoices();
    for (int& v : g_page.values) v = -1;  // written again from the choices
    if (g_page.hero) WritePage(true);
    g_changedAt = GetTickCount64();
    g_lastCheck = 0;
    LOG("editor: the loaded save's choices read: %zu skins have choices", g_choices.size());
}

std::string FromMenu() {
    if (!g_on || !g_page.hero) return "";
    std::string msg;
    bool putBack = false;
    for (size_t g = 0; g < g_groups.size() && g < g_page.values.size(); ++g) {
        wchar_t buf[32];
        GetPrivateProfileStringW(kPageSection, Wide(g_groups[g].key).c_str(), L"0", buf, 32, g_ini.c_str());
        const int value = _wtoi(buf);
        if (value == g_page.values[g]) continue;
        const char* label = g_groups[g].label.c_str();
        if (g_page.skin.empty() || !g_page.editable) {
            msg = g_page.skin.empty() ? Format(kMsgOwnLook, heroes::Name(static_cast<heroes::Hero>(g_page.hero)))
                                      : Format(kMsgNotEditable, g_page.skin.c_str());
            putBack = true;
            continue;
        }
        if (value > 0 && g_page.known && (g >= g_page.count.size() || !g_page.count[g])) {
            std::string lower = label;
            for (char& c : lower) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
            msg = Format(kMsgNoGroup, g_page.skin.c_str(), lower.c_str());
            putBack = true;
            continue;
        }
        const uint32_t tag = value > 0 && value <= static_cast<int>(g_page.shown[g].size()) ? g_groups[g].opts[g_page.shown[g][value - 1]].tag : 0;
        Remember(g_page.skin, g_groups[g], tag);
        g_page.values[g] = value;
        LOG("editor: %s: %s = %s", g_page.skin.c_str(), g_groups[g].key.c_str(), tag ? g_optOf[tag]->name.c_str() : kDefaultName);
        g_changedAt = GetTickCount64();
        g_lastCheck = 0;
    }
    if (!msg.empty()) LOG("editor: message: %s", msg.c_str());
    if (putBack) {
        for (int& v : g_page.values) v = -1;  // written again from the choices
        WritePage(true);
    }
    return msg;
}

std::string Frame(bool allowed, bool& rebuilt) {
    rebuilt = false;
    if (!g_on) return "";
    const ULONGLONG now = GetTickCount64();
    if (now - g_lastCheck < kCheckMs) return "";
    g_lastCheck = now;
    const heroes::Hero hero = heroes::InUse();
    if (hero == heroes::Hero::None) return "";
    std::string skin;
    unsigned long long look = 0;
    skins::Wearing(hero, skin, look);
    const bool customPage = skin.empty() && custom::Wanted(hero) && g_custom.count(custom::Tags(hero)) && g_looks.count(custom::Tags(hero));
    if (customPage) {  // the custom hero: the template's tag list (custom.h)
        skin = custom::Name(hero);
        look = custom::Tags(hero);
    } else if (skin.empty() && g_looks.count(skins::OwnLook(hero))) {  // the own look, edited as "<hero> (own look)"
        skin = Format(kOwnName, heroes::Name(hero));
        look = skins::OwnLook(hero);
    }
    const int h = static_cast<int>(hero);
    if (h != g_page.hero || skin != g_page.skin || look != g_page.look) {
        LOG("editor: the Look page now edits %s's %s%s", heroes::Name(hero), skin.empty() ? "own look" : skin.c_str(),
            !skin.empty() && !g_looks.count(look) ? " (not built from character options: can't be edited)" : "");
        g_page = Page{};
        g_page.hero = h;
        g_page.skin = skin;
        g_page.look = look;
        g_page.editable = !skin.empty() && g_looks.count(look);
        g_page.custom = customPage;
        g_needRebuild = false;
        // A look with first choices (a custom hero) gets them once, the first time it is edited.
        if (const auto pr = g_presets.find(look); g_page.editable && pr != g_presets.end()) {
            const std::wstring section = kSkinPrefix + Wide(skin);
            if (!GetPrivateProfileIntW(section.c_str(), kStartedKey, 0, g_ini.c_str())) {
                for (const auto& [g, tag] : pr->second) Remember(skin, g_groups[g], tag);
                WritePrivateProfileStringW(section.c_str(), kStartedKey, L"1", g_ini.c_str());
                g_changedAt = now;
                LOG("editor: %s: its first choices put on (%zu)", skin.c_str(), pr->second.size());
            }
        }
        WritePage(true);
    }
    // The heroes' own looks keep their changes in memory while another skin or hero is shown (so a switch or a
    // return to the own look shows them at once); only what the page edits is rebuilt.
    for (int o = 1; o <= 2; ++o) {
        const heroes::Hero oh = static_cast<heroes::Hero>(o);
        const unsigned long long own = skins::OwnLook(oh);
        const std::string name = Format(kOwnName, heroes::Name(oh));
        if (!allowed || own == g_page.look || !g_looks.count(own) || !g_choices.count(name)) continue;
        bool k = false;
        if (const int n = Apply(name, own, nullptr, k)) LOG("editor: %s: %d tags written (not shown now)", name.c_str(), n);
    }
    for (int o = 1; o <= 2 && allowed; ++o) {  // the other hero's custom look, ready for a switch
        const heroes::Hero oh = static_cast<heroes::Hero>(o);
        const unsigned long long tags = custom::Tags(oh);
        if (tags == g_page.look || !custom::Wanted(oh) || !g_custom.count(tags) || !g_looks.count(tags)) continue;
        bool k = false;
        if (const int n = Apply(custom::Name(oh), tags, nullptr, k)) LOG("editor: %s: %d tags written (not shown now)", custom::Name(oh).c_str(), n);
    }
    if (!g_page.editable) return "";
    bool known = false;
    std::vector<int> count;
    bool loaded = false;
    g_ownHairSeen = false;
    const int written = Apply(skin, look, &count, known, allowed, &loaded);  // not allowed: only read (which groups it has)
    if (loaded && !known && !g_page.unreadable) {
        g_page.unreadable = true;
        LOG("editor: %s: its tag lists are loaded but no tag set was found in them", skin.c_str());
        WritePage(false);
    }
    if (known && (!g_page.known || g_page.unreadable || count != g_page.count || g_ownHairSeen != g_page.ownHair)) {
        g_page.unreadable = false;
        g_page.ownHair = g_ownHairSeen;
        g_page.known = true;
        g_page.count = count;
        WritePage(false);
    }
    if (written) {
        g_needRebuild = true;
        LOG("editor: %s: %d tags written", skin.c_str(), written);
    }
    const bool shownNow = g_page.custom ? !skins::WornLook(hero) && custom::Applied(hero)
                                        : (skins::WornLook(hero) ? skins::WornLook(hero) : skins::OwnLook(hero)) == look;
    if (allowed && g_needRebuild && now - g_changedAt >= kSettleMs && !skins::RebuildPending() && shownNow) {
        g_needRebuild = false;
        LOG("editor: %s: rebuilding %s to show the changes", skin.c_str(), heroes::Name(hero));
        rebuilt = heroes::Rebuild();
        if (rebuilt) skins::Rebuilt();
    }
    return "";
}

void Prepare(unsigned long long look) {
    if (!g_on) return;
    for (int o = 1; o <= 2; ++o) {  // the own look of a custom hero: its template's choices
        const heroes::Hero oh = static_cast<heroes::Hero>(o);
        if (look != skins::OwnLook(oh) || !custom::Wanted(oh) || !g_custom.count(custom::Tags(oh))) continue;
        bool known = false;
        if (const int n = Apply(custom::Name(oh), custom::Tags(oh), nullptr, known)) LOG("editor: %s: %d tags written before the rebuild", custom::Name(oh).c_str(), n);
        if (custom::Tags(oh) == g_page.look) g_needRebuild = false;
        return;
    }
    if (!g_looks.count(look)) return;
    std::string skin = g_page.editable && look == g_page.look ? g_page.skin : "";
    for (int o = 1; o <= 2 && skin.empty(); ++o)
        if (look == skins::OwnLook(static_cast<heroes::Hero>(o))) skin = Format(kOwnName, heroes::Name(static_cast<heroes::Hero>(o)));
    if (skin.empty()) return;  // a skin the page doesn't edit yet: its choices go on once it does
    bool known = false;
    const int written = Apply(skin, look, nullptr, known);
    if (written) LOG("editor: %s: %d tags written before the skin's rebuild", skin.c_str(), written);
    if (look == g_page.look) g_needRebuild = false;
}

void RefreshMenu() { Refresh(); }

void PutBack(unsigned long long list) {
    if (!g_on) return;
    const auto it = g_snaps.find(list);
    if (it == g_snaps.end() || !it->second.set) return;
    // Only into the set of now (one loaded again holds the game's own tags already).
    const uintptr_t obj = skins::LoadedObject(list, kBuildTableClass);
    std::vector<Ref> refs;
    std::string why;
    uintptr_t empty = 0;
    if (!obj || FindSet(list, obj, it->second, refs, why, empty) != it->second.set) return;
    int n = 0;
    for (const Ref& r : it->second.refs) {
        uint64_t link = 0, tag = 0;
        if (!Get(r.at, link) || !Get(r.at + 8, tag) || (link == r.link && tag == r.tag)) continue;
        n += Write64(r.at, r.link) && Write64(r.at + 8, r.tag) ? 1 : 0;
    }
    LOG("editor: tag list %llX: its own %d tags put back", list, n);
}

void LogState(const char* why) {
    if (!g_on) return;
    LOG("editor (%s): the Look page edits %s%s; %zu skins have choices", why, g_page.skin.empty() ? "the own look" : g_page.skin.c_str(),
        g_page.known ? "" : " (its sets not read yet)", g_choices.size());
}

}  // namespace editor
