#include "heroes.h"

#include <windows.h>

#include <cstdio>
#include <cstring>

#include "camdata.h"
#include "herolink.h"
#include "log.h"
#include "sigscan.h"

namespace heroes {
namespace {

// ---- Knobs: the game's data (Steam 1.5.6) ----------------------------------------------------------------------------
// The game's switch routine: mov rbx,[player data]; take a reference on the chosen hero's handle; xchg it into player
// data +0xB0; then the game's apply step. Checked against the game's exe: one match.
constexpr const char* kSigSelect =
    "48 89 5C 24 08 57 48 83 EC 20 48 8B 1D ?? ?? ?? ?? 48 8B FA 48 85 DB 74 ?? 48 8B 0A 48 8D 05 ?? ?? ?? ?? 48 3B C8 "
    "74 ?? 48 B8 00 00 00 00 01 00 00 00 F0 48 0F C1 41 08 48 87 8B B0 00 00 00";
constexpr size_t kDataDisp = 13, kDataNext = 17;    // mov rbx, [rip+disp32]: the player-data pointer
constexpr size_t kEmptyDisp = 31, kEmptyNext = 35;  // lea rax, [rip+disp32]: the game's empty handle
constexpr uint32_t kPpmClass = 0x9713A15F;          // CRC32("PlayerProgressionManager"): its vtable's slot 8 returns it
constexpr size_t kTypeSlot = 8;                     // every game class: slot 8 = mov eax, <CRC32 of its name>; ret
constexpr uintptr_t kCurrent = 0xB0, kAlexios = 0xB8, kKassandra = 0xC0;
constexpr uintptr_t kCharacterHandle = 0x1A50;      // the player's character in the world (as the kit's player module)
constexpr uintptr_t kProgressList = 0x44C;          // pointer (not 8-aligned); the dword at +0x454 >> 17 = count
constexpr uintptr_t kProgressCount = 0x454;
constexpr int kCountShift = 17;
constexpr uintptr_t kProgressHero = 0x18;           // a progress object's hero handle...
constexpr uintptr_t kProgressFollows = 0x20;        // ...unless this byte is set: then "whoever is the hero in use"
constexpr uintptr_t kProgressXp = 0x664;            // XP (dword), for the log
constexpr int kMaxProgress = 16;
constexpr uint32_t kLoadedBit = 0x80000000u;        // handle +8: bit 31 = the object is loaded (the game's own check)

using SelectFn = uint8_t (*)(void*, uintptr_t*);  // returns the game's apply step's answer (al): 1 = player reset asked for
SelectFn g_select = nullptr;
uintptr_t g_global = 0;  // address of the player-data pointer
uintptr_t g_empty = 0;   // the game's empty handle (0 in the stand-in)
uintptr_t g_exe = 0, g_exeEnd = 0;
bool g_test = false;     // the stand-in game (TestHost)

}  // namespace
uint32_t ClassOf(uintptr_t obj);
namespace {

template <class T>
bool Get(uintptr_t at, T& out) {
    return at && camdata::SafeRead(at, &out, sizeof out);
}

uintptr_t Ppm() {
    uintptr_t p = 0;
    return Get(g_global, p) ? p : 0;
}

uintptr_t Field(uintptr_t ppm, uintptr_t off) {
    uintptr_t h = 0;
    return ppm && Get(ppm + off, h) ? h : 0;
}

bool Loaded(uintptr_t h) {
    uintptr_t obj = 0;
    uint32_t flags = 0;
    return h && h != g_empty && Get(h, obj) && Get(h + 8, flags) && obj && (flags & kLoadedBit);
}

// The player data, if it is what the switch routine expects (the stand-in's has no class).
uintptr_t CheckedPpm() {
    const uintptr_t ppm = Ppm();
    if (!ppm || g_test) return ppm;
    return ClassOf(ppm) == kPpmClass ? ppm : 0;
}

Hero Which(uintptr_t h, uintptr_t alexios, uintptr_t kassandra) {
    if (h && h == alexios) return Hero::Alexios;
    if (h && h == kassandra) return Hero::Kassandra;
    return Hero::None;
}

const char* Owner(uintptr_t h, uintptr_t alexios, uintptr_t kassandra) {
    if (!h) return "none";
    if (h == g_empty) return "empty";
    const Hero w = Which(h, alexios, kassandra);
    return w == Hero::None ? "another handle" : Name(w);
}

struct Progress {
    uintptr_t obj = 0, hero = 0;
    unsigned char follows = 0;
    uint32_t xp = 0;
};

// The per-hero progress list: how many objects it holds (-1 = unreadable); the first `max` are filled in.
int ReadProgress(uintptr_t ppm, Progress* out, int max) {
    uintptr_t arr = 0;
    uint32_t packed = 0;
    if (!Get(ppm + kProgressList, arr) || !Get(ppm + kProgressCount, packed)) return -1;
    if (!arr) return 0;
    const int count = static_cast<int>(packed >> kCountShift);
    for (int i = 0; i < count && i < max; ++i) {
        Progress& p = out[i];
        p = Progress{};
        if (!Get(arr + i * 8, p.obj) || !p.obj) continue;
        Get(p.obj + kProgressHero, p.hero);
        Get(p.obj + kProgressFollows, p.follows);
        Get(p.obj + kProgressXp, p.xp);
    }
    return count;
}

// Gives two progress objects each other's hero (the handles trade places, so no reference count changes).
bool TradeHeroes(uintptr_t a, uintptr_t b, uintptr_t heroA, uintptr_t heroB) {
    __try {
        InterlockedExchange64(reinterpret_cast<volatile LONG64*>(a + kProgressHero), static_cast<LONG64>(heroB));
        InterlockedExchange64(reinterpret_cast<volatile LONG64*>(b + kProgressHero), static_cast<LONG64>(heroA));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The game's switch routine; false = an exception inside it.
bool CallSelect(uintptr_t field, uint8_t& result) {
    __try {
        result = g_select(nullptr, reinterpret_cast<uintptr_t*>(field));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

}  // namespace

uint32_t ClassOf(uintptr_t obj) {
    uintptr_t vt = 0, fn = 0;
    unsigned char b[6];
    if (!Get(obj, vt) || vt < g_exe || vt >= g_exeEnd) return 0;
    if (!Get(vt + kTypeSlot * 8, fn) || fn < g_exe || fn >= g_exeEnd || !camdata::SafeRead(fn, b, sizeof b)) return 0;
    if (b[0] == 0xE9) {  // many classes reach their type function through a jump (EntityBuilder, BuildTable: game test 0.2.0)
        int32_t rel = 0;
        memcpy(&rel, b + 1, 4);
        fn = fn + 5 + rel;
        if (fn < g_exe || fn >= g_exeEnd || !camdata::SafeRead(fn, b, sizeof b)) return 0;
    }
    if (b[0] != 0xB8 || b[5] != 0xC3) return 0;
    uint32_t crc = 0;
    memcpy(&crc, b + 1, 4);
    return crc;
}

bool IsTest() { return g_test; }

const char* Name(Hero h) {
    return h == Hero::Alexios ? "Alexios" : h == Hero::Kassandra ? "Kassandra" : "nobody";
}

bool Install() {
    const HMODULE exe = GetModuleHandleW(nullptr);
    g_exe = reinterpret_cast<uintptr_t>(exe);
    const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(exe);
    const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(g_exe + dos->e_lfanew);
    g_exeEnd = g_exe + nt->OptionalHeader.SizeOfImage;
    if (auto test = reinterpret_cast<SelectFn>(GetProcAddress(exe, "SurvivalTest_SelectHero"))) {
        using DataFn = uintptr_t* (*)();
        auto data = reinterpret_cast<DataFn>(GetProcAddress(exe, "SurvivalTest_PlayerData"));
        g_global = data ? reinterpret_cast<uintptr_t>(data()) : 0;
        g_select = g_global ? test : nullptr;
        g_test = true;
        LOG("heroes: using the TestHost stand-in switch routine%s", g_global ? "" : " (no stand-in player data: off)");
        return g_select != nullptr;
    }
    int count = 0;
    bool hooked = false;
    const uintptr_t fn = sigscan::FindFunction(kSigSelect, &count, &hooked);
    if (count != 1) {
        LOG("heroes: the game's switch routine has %d matches (need 1): Character Editor is off (another game version?)", count);
        return false;
    }
    int32_t disp = 0;
    memcpy(&disp, reinterpret_cast<const void*>(fn + kDataDisp), 4);
    g_global = fn + kDataNext + disp;
    memcpy(&disp, reinterpret_cast<const void*>(fn + kEmptyDisp), 4);
    g_empty = fn + kEmptyNext + disp;
    g_select = reinterpret_cast<SelectFn>(fn);
    herolink::Init();  // the second way to the hero, for when the usual link is empty
    LOG("heroes: the game's switch routine at exe+0x%llX%s (player data at exe+0x%llX, empty handle exe+0x%llX)",
        static_cast<unsigned long long>(fn - g_exe), hooked ? " (hooked by another plugin)" : "",
        static_cast<unsigned long long>(g_global - g_exe), static_cast<unsigned long long>(g_empty - g_exe));
    return true;
}

bool Available() { return g_select != nullptr; }

Hero InUse() {
    if (!g_select) return Hero::None;
    const uintptr_t ppm = CheckedPpm();
    if (!ppm) return Hero::None;
    return Which(Field(ppm, kCurrent), Field(ppm, kAlexios), Field(ppm, kKassandra));
}

Hero Other() {
    const Hero h = InUse();
    return h == Hero::Alexios ? Hero::Kassandra : h == Hero::Kassandra ? Hero::Alexios : Hero::None;
}

uintptr_t Character() {
    if (!g_select) return 0;
    const uintptr_t ppm = CheckedPpm();
    const uintptr_t h = Field(ppm, kCharacterHandle);
    uintptr_t ch = 0;
    if (Loaded(h) && Get(h, ch) && ch && herolink::Plausible(ch)) return ch;
    // On some game starts the usual link holds other data: then the game's own way, through the current world.
    return ppm && !g_test ? herolink::FromWorld(ppm, "heroes") : 0;
}

void LogState(const char* why) {
    if (!g_select) return;
    const uintptr_t ppm = Ppm();
    if (!ppm) {
        LOG("heroes: %s: no player data (title screen or loading)", why);
        return;
    }
    const uintptr_t cur = Field(ppm, kCurrent), alx = Field(ppm, kAlexios), kas = Field(ppm, kKassandra);
    LOG("heroes: %s: player data %p (%s), character %p, in use: %s; Alexios %s, Kassandra %s", why, reinterpret_cast<void*>(ppm),
        g_test ? "stand-in" : ClassOf(ppm) == kPpmClass ? "PlayerProgressionManager" : "UNEXPECTED class",
        reinterpret_cast<void*>(Character()), Owner(cur, alx, kas), Loaded(alx) ? "loaded" : "NOT loaded",
        Loaded(kas) ? "loaded" : "NOT loaded");
    Progress list[kMaxProgress];
    const int n = ReadProgress(ppm, list, kMaxProgress);
    if (n < 0) LOG("heroes:   progress list: unreadable");
    for (int i = 0; i < n && i < kMaxProgress; ++i) {
        const Progress& p = list[i];
        if (!p.obj) LOG("heroes:   progress %d: none", i);
        else
            LOG("heroes:   progress %d: object %p belongs to %s, XP %u", i, reinterpret_cast<void*>(p.obj),
                p.follows ? "whoever is in use" : Owner(p.hero, alx, kas), p.xp);
    }
}

Result Switch() {
    Result r;
    if (!g_select) return r;
    r.outcome = Outcome::NoData;
    const uintptr_t ppm = Ppm();
    if (!ppm || !Character()) {
        LOG("heroes: no switch: no player data or character right now");
        return r;
    }
    if (!g_test && ClassOf(ppm) != kPpmClass) {
        LOG("heroes: no switch: the player data is not a PlayerProgressionManager (class %08X)", ClassOf(ppm));
        r.outcome = Outcome::UnknownHero;
        return r;
    }
    const uintptr_t cur = Field(ppm, kCurrent), alx = Field(ppm, kAlexios), kas = Field(ppm, kKassandra);
    const Hero from = Which(cur, alx, kas);
    if (from == Hero::None) {
        LOG("heroes: no switch: the hero in use (+0xB0 %p) is neither Alexios (%p) nor Kassandra (%p)", reinterpret_cast<void*>(cur),
            reinterpret_cast<void*>(alx), reinterpret_cast<void*>(kas));
        r.outcome = Outcome::UnknownHero;
        return r;
    }
    r.to = from == Hero::Alexios ? Hero::Kassandra : Hero::Alexios;
    const uintptr_t target = r.to == Hero::Kassandra ? kas : alx;
    const uintptr_t field = ppm + (r.to == Hero::Kassandra ? kKassandra : kAlexios);
    if (!Loaded(target)) {
        LOG("heroes: no switch: %s's handle %p is not loaded (the game would not rebuild the player)", Name(r.to),
            reinterpret_cast<void*>(target));
        r.outcome = Outcome::NotLoaded;
        return r;
    }
    // Exactly one progress object for each hero, none following the hero in use (as in every save tested).
    Progress list[kMaxProgress], mine, theirs;
    const int n = ReadProgress(ppm, list, kMaxProgress);
    int forCur = 0, forTarget = 0, follow = 0;
    for (int i = 0; i < n && i < kMaxProgress; ++i) {
        if (!list[i].obj) continue;
        if (list[i].follows) ++follow;
        else if (list[i].hero == cur) mine = list[i], ++forCur;
        else if (list[i].hero == target) theirs = list[i], ++forTarget;
    }
    if (n < 0 || n > kMaxProgress || forCur != 1 || forTarget != 1 || follow || (mine.obj & 7) || (theirs.obj & 7)) {
        LOG("heroes: no switch: the progress list holds %d object(s): %d for %s, %d for %s, %d following the hero in use "
            "(need 1, 1 and 0)", n, forCur, Name(from), forTarget, Name(r.to), follow);
        LogState("progress list");
        r.outcome = Outcome::ProgressUnclear;
        return r;
    }
    LogState("before the switch");
    r.outcome = Outcome::Failed;
    if (!TradeHeroes(mine.obj, theirs.obj, cur, target)) {
        LOG("heroes: moving the progress FAILED (an exception); nothing switched");
        return r;
    }
    uintptr_t nowMine = 0, nowTheirs = 0;
    Get(mine.obj + kProgressHero, nowMine);
    Get(theirs.obj + kProgressHero, nowTheirs);
    if (nowMine != target || nowTheirs != cur) {
        TradeHeroes(mine.obj, theirs.obj, target, cur);  // put them back as they were
        LOG("heroes: the progress did not move as written (read back %p / %p); put back, nothing switched",
            reinterpret_cast<void*>(nowMine), reinterpret_cast<void*>(nowTheirs));
        return r;
    }
    LOG("heroes: the progress (XP %u) now belongs to %s, the other one (XP %u) to %s", mine.xp, Name(r.to), theirs.xp, Name(from));
    uint8_t applied = 0;
    if (!CallSelect(field, applied)) {
        LOG("heroes: the game's switch routine FAILED (an exception inside it): quit without saving");
        return r;
    }
    LOG("heroes: switched from %s to %s (the game's answer %u: 1 = player reset asked for)", Name(from), Name(r.to), applied);
    r.outcome = applied ? Outcome::Switched : Outcome::NotApplied;
    return r;
}

bool Rebuild() {
    if (!g_select) return false;
    const uintptr_t ppm = CheckedPpm();
    if (!ppm || !Character()) return false;
    const uintptr_t cur = Field(ppm, kCurrent), alx = Field(ppm, kAlexios), kas = Field(ppm, kKassandra);
    const Hero h = Which(cur, alx, kas);
    if (h == Hero::None) return false;
    uint8_t applied = 0;
    if (!CallSelect(ppm + (h == Hero::Kassandra ? kKassandra : kAlexios), applied)) {
        LOG("heroes: the rebuild of %s FAILED (an exception in the game's routine)", Name(h));
        return false;
    }
    LOG("heroes: asked the game to rebuild %s (its answer %u: 1 = player reset asked for)", Name(h), applied);
    return true;
}

}  // namespace heroes
