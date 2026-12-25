#include "custom.h"

#include <windows.h>

#include <cstdint>
#include <cstdio>

#include "camdata.h"
#include "editor.h"
#include "links.h"
#include "log.h"
#include "skins.h"
#include "tagtables.h"

namespace custom {
namespace {

// ---- Tuning ----
constexpr ULONGLONG kCheckMs = 250;  // how often the links are checked

// ---- The records (file ids; found live 2026-12-23) ----
struct Ids {
    unsigned long long body, head;  // the hero's own body and head links (their _VisualMaster's list)
    unsigned long long loader;      // the template body (ACD_CH?_SHR_PLACEHOLDER_VisualLoader) the body link points at
    unsigned long long tags;        // its tag list (ACD_CH?_SHR_PLACEHOLDER_BuildTags_Master): the Look page's
    // The template body's own clothes: its link to ACD_CH?_TPL_TEMPLATE_Outfit, pointed at its body sizes table
    // (ACD_CH?_SHR_Generic_BodySizes, already in its list: gives no pieces) while the hero is custom. The hero's own
    // outfit dresses them; the template's would add pieces of its own (game test 2026-12-24: a women's dress the
    // template's women's tables picked under the Ethereal outfit, a random helmet; live: that link off = gone).
    unsigned long long clothes, sizes;
};
constexpr Ids kIds[3] = {
    {},
    {0xFADB72D947ull, 0x155A87080BAull, 0x148149574ACull, 0x148149574B8ull, 0x10BD1A66BB5ull, 0x10BD1A6F6C9ull},    // Alexios: CHM template
    {0x103E739C908ull, 0x16424DFAD4Bull, 0x148149686F8ull, 0x1481496C8C0ull, 0x183AA782920ull, 0x10BD1A7740Dull},   // Kassandra: CHF template
};
constexpr unsigned long long kHairTypes = 0x178ECD1C0DFull;  // ACD_CHS_PLA_HairTypes: the head link points at it
constexpr char kNameFormat[] = "%s (custom)";

// ---- Messages ----
constexpr char kMsgFailed[] = "Custom %s couldn't be put on, so %s's own look stays (see CharacterEditor.log)";

struct Link {
    uintptr_t place = 0, game = 0, ours = 0;  // the list's slot, the game's handle in it, ours (with our reference)
};
struct State {
    uintptr_t look = 0;  // the own look's object the links were found in (0 = not applied)
    Link body, head;
    bool failed = false;  // tried and couldn't (until the next loading screen or a setting change)
    uintptr_t loader = 0;  // the template body's object its clothes link was found in (0 = not off)
    Link clothes;
    bool clothesFailed = false;  // its clothes link couldn't be pointed (until the next loading screen)
};

bool g_on[3] = {};
State g_s[3];
ULONGLONG g_lastCheck = 0;
bool g_needRebuild = false;  // the hero in use changed look: rebuilt once no rebuild is pending

template <class T>
bool Get(uintptr_t at, T& out) {
    return at >= 0x10000 && camdata::SafeRead(at, &out, sizeof out);
}

std::string Fmt(const char* f, const char* a, const char* b = "") {
    char buf[200];
    std::snprintf(buf, sizeof buf, f, a, b);
    return buf;
}

// Both links still point at ours, in the own look's object of now.
bool StillApplied(int h) {
    const State& s = g_s[h];
    if (!s.look || skins::LoadedObject(skins::OwnLook(static_cast<heroes::Hero>(h)), tagtables::kBuildTableClass) != s.look) return false;
    uintptr_t b = 0, d = 0;
    return Get(s.body.place, b) && b == s.body.ours && Get(s.head.place, d) && d == s.head.ours;
}

// Points one link (the slot holding `from`'s handle) at `to`'s handle. False = not done (why says why).
bool Point(uintptr_t obj, unsigned long long from, uintptr_t to, Link& l, const char* whose, std::string& why) {
    int index = 0;
    const uintptr_t at = links::Find(obj, from, index, whose);
    uintptr_t game = 0;
    if (!at || !Get(at, game)) return why = "its link wasn't found", false;
    if (!skins::PointAt(at, to)) return why = "its link couldn't be written", false;
    l = {at, game, to};
    return true;
}

void Unpoint(Link& l) {
    if (l.place) skins::Unpoint(l.place, l.game, l.ours);
    l = {};
}

// The template body's clothes link points at ours, in its object of now.
bool ClothesOff(int h) {
    const State& s = g_s[h];
    uintptr_t now = 0;
    return s.loader && skins::LoadedObject(kIds[h].loader, tagtables::kBuildTableClass) == s.loader && Get(s.clothes.place, now) &&
           now == s.clothes.ours;
}

// Points the template body's clothes link at its body sizes table. True = it was pointed now (a rebuild shows it).
bool ClothesOffNow(int h) {
    State& s = g_s[h];
    if (ClothesOff(h) || s.clothesFailed) return false;
    s.loader = 0;
    s.clothes = {};
    const char* name = heroes::Name(static_cast<heroes::Hero>(h));
    const uintptr_t loader = skins::LoadedObject(kIds[h].loader, tagtables::kBuildTableClass);
    const uintptr_t sizes = skins::LoadedHandle(kIds[h].sizes, tagtables::kBuildTableClass);
    std::string why;
    if (!loader) why = "the template body isn't loaded";
    else if (!sizes) why = "its body sizes table isn't loaded: " + skins::RecordState(kIds[h].sizes);
    else Point(loader, kIds[h].clothes, sizes, s.clothes, Fmt("%s's template body", name).c_str(), why);
    if (!why.empty()) {
        s.clothesFailed = true;
        LOG("custom: %s: the template body's own clothes: %s: they stay (a dress or helmet of its own may show)", name, why.c_str());
        return false;
    }
    s.loader = loader;
    LOG("custom: %s: the template body's own clothes are off (its outfit link %p)", name, reinterpret_cast<void*>(s.clothes.place));
    return true;
}

// The template body's clothes link back (only in its object of now: one loaded again has the game's own).
void ClothesBack(int h) {
    State& s = g_s[h];
    if (s.loader && skins::LoadedObject(kIds[h].loader, tagtables::kBuildTableClass) == s.loader) Unpoint(s.clothes);
    s.clothes = {};
    s.loader = 0;
}

// Puts the hero's links back (only where ours still are, in the object of now: one loaded again has the game's own).
void Release(int h, const char* why) {
    State& s = g_s[h];
    if (!s.look) return;
    const heroes::Hero hero = static_cast<heroes::Hero>(h);
    if (skins::LoadedObject(skins::OwnLook(hero), tagtables::kBuildTableClass) == s.look) {
        Unpoint(s.body);
        Unpoint(s.head);
    } else {
        s.body = {};
        s.head = {};
    }
    ClothesBack(h);
    s.look = 0;
    if (!Wanted(hero)) editor::PutBack(kIds[h].tags);  // the template's own tags back (each body has its own template)
    LOG("custom: %s's own look is back (%s)", heroes::Name(hero), why);
}

// Points the hero's links at the template. False = not done (logged).
bool Apply(int h) {
    State& s = g_s[h];
    const heroes::Hero hero = static_cast<heroes::Hero>(h);
    const char* name = heroes::Name(hero);
    const uintptr_t obj = skins::LoadedObject(skins::OwnLook(hero), tagtables::kBuildTableClass);
    const uintptr_t loader = skins::LoadedHandle(kIds[h].loader, tagtables::kBuildTableClass);
    const uintptr_t hair = skins::LoadedHandle(kHairTypes, tagtables::kBuildTableClass);
    std::string why;
    if (!obj) why = "the own look isn't loaded";
    else if (!loader) why = "the template body isn't loaded: " + skins::RecordState(kIds[h].loader);
    else if (!hair) why = "the hair table isn't loaded: " + skins::RecordState(kHairTypes);
    if (!why.empty()) {
        LOG("custom: %s: %s: not now", name, why.c_str());
        return false;
    }
    Link body, head;
    const std::string whose = Fmt("%s's look", name);
    std::string bwhy, hwhy;
    if (!Point(obj, kIds[h].body, loader, body, whose.c_str(), bwhy)) {
        LOG("custom: %s: the body: %s: not put on", name, bwhy.c_str());
        return false;
    }
    if (!Point(obj, kIds[h].head, hair, head, whose.c_str(), hwhy)) {
        LOG("custom: %s: the head: %s: not put on (the body link put back)", name, hwhy.c_str());
        Unpoint(body);
        return false;
    }
    s.look = obj;
    s.body = body;
    s.head = head;
    LOG("custom: %s is custom now (body link %p, head link %p)", name, reinterpret_cast<void*>(body.place), reinterpret_cast<void*>(head.place));
    return true;
}

}  // namespace

void Set(bool alexios, bool kassandra) {
    const bool want[3] = {false, alexios, kassandra};
    for (int h = 1; h <= 2; ++h)
        if (g_on[h] != want[h]) {
            g_on[h] = want[h];
            g_s[h].failed = false;
            LOG("custom: %s's own look: %s", heroes::Name(static_cast<heroes::Hero>(h)), want[h] ? "custom" : "the original");
            g_lastCheck = 0;
        }
}

bool Wanted(heroes::Hero h) {
    const int i = static_cast<int>(h);
    if (i < 1 || i > 2 || !g_on[i]) return false;
    std::string name;
    unsigned long long look = 0;
    return !skins::Wearing(h, name, look);
}

bool Applied(heroes::Hero h) {
    const int i = static_cast<int>(h);
    return i >= 1 && i <= 2 && StillApplied(i);
}

unsigned long long Tags(heroes::Hero h) {
    const int i = static_cast<int>(h);
    return i >= 1 && i <= 2 ? kIds[i].tags : 0;
}

std::string Name(heroes::Hero h) { return Fmt(kNameFormat, heroes::Name(h)); }

std::string Frame(bool allowed, bool& rebuilt) {
    rebuilt = false;
    const ULONGLONG now = GetTickCount64();
    if (!allowed || now - g_lastCheck < kCheckMs) return "";
    g_lastCheck = now;
    std::string msg;
    const heroes::Hero inUse = heroes::InUse();
    for (int h = 1; h <= 2; ++h) {
        const heroes::Hero hero = static_cast<heroes::Hero>(h);
        State& s = g_s[h];
        const bool want = Wanted(hero), on = StillApplied(h);
        if (want == on) {
            // Custom and still applied: the template body's clothes stay off (again after it loaded anew).
            if (want && ClothesOffNow(h) && hero == inUse && !skins::WornLook(hero)) g_needRebuild = true;
            continue;
        }
        if (!want) {
            Release(h, g_on[h] ? "a skin is worn" : "the setting is off");
        } else {
            if (s.look) {  // ours were written over, or the look loaded again: found again
                LOG("custom: %s's links aren't ours any more (the look loaded again?): put on again", heroes::Name(hero));
                ClothesBack(h);
                s = State{};
            }
            if (s.failed) continue;
            if (!Apply(h)) {
                s.failed = true;
                msg = Fmt(kMsgFailed, heroes::Name(hero), heroes::Name(hero));
                continue;
            }
            ClothesOffNow(h);
            editor::Prepare(skins::OwnLook(hero));  // its Look page choices into the template before it shows
        }
        // Only the hero in use wearing the own look shows it now; the other one at the next switch.
        if (hero == inUse && !skins::WornLook(hero)) g_needRebuild = true;
    }
    if (g_needRebuild && !skins::RebuildPending()) {
        g_needRebuild = false;
        LOG("custom: rebuilding %s to show the change", heroes::Name(inUse));
        rebuilt = heroes::Rebuild();
        if (rebuilt) skins::Rebuilt();
    }
    return msg;
}

void AfterLoadingScreen() {
    for (State& s : g_s) s.failed = s.clothesFailed = false;
}

void LogState(const char* why) {
    for (int h = 1; h <= 2; ++h) {
        const heroes::Hero hero = static_cast<heroes::Hero>(h);
        if (g_on[h] || g_s[h].look)
            LOG("custom (%s): %s: setting %s, wanted %s, applied %s, the template body's own clothes %s", why, heroes::Name(hero), g_on[h] ? "on" : "off",
                Wanted(hero) ? "yes" : "no", StillApplied(h) ? "yes" : "no", ClothesOff(h) ? "off" : "on");
    }
}

}  // namespace custom
