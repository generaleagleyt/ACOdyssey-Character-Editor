#include "skins.h"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>

#include "camdata.h"
#include "log.h"
#include "crashnote.h"
#include "dlcskins.h"
#include "sigscan.h"

namespace skins {
namespace {

// ---- Knobs: the game's data (Steam 1.5.6) ----------------------------------------------------------------------------
// The record lookup GetHandle(manager, file id, object, class): finds (or makes) a record's handle and adds a handle
// reference. Its body (the game calls it through a jump); the keep-loaded twin differs from "E9 D5 00 00 00" on.
// Checked against the game's exe: one match.
constexpr const char* kSigGetHandle =
    "48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 20 44 89 CD 4C 89 C7 49 89 D6 48 89 CE 48 85 D2 75 11 "
    "4D 85 C0 75 11 48 8D 05 ?? ?? ?? ?? E9 D5 00 00 00 48 85 FF 74 62";
// Its keep-loaded twin GetHandleKeep (the same, but it adds a keep-loaded reference: the count that keeps a record in
// memory). One match (exe+0xAB08750).
constexpr const char* kSigGetHandleKeep =
    "48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 20 44 89 CD 4C 89 C7 49 89 D6 48 89 CE 48 85 D2 75 11 "
    "4D 85 C0 75 11 48 8D 05 ?? ?? ?? ?? E9 C7 00 00 00 48 85 FF 74 59";
constexpr size_t kEmptyDisp = 46, kEmptyNext = 50;  // lea rax, [rip+disp32]: the empty handle ("nothing"), in both
// The game's load request RequestLoad(priority, file id, &owner handle, &callback, user data, group, mode): queues a
// record to be loaded; a loader job loads it on a worker thread (with what the serving forge's prefetch table lists
// for it) and calls the callback. Its body (exe+0xAA83420; the game calls it through a jump at exe+0xA00EA0). One
// match. It reads the loader from [rip+disp32] (mov rcx at +0x46): 0 there = the loader isn't up, nothing is asked.
// Game test (2026-12-18): Layla's and young Kassandra's looks loaded in 0.01-0.02 s.
constexpr const char* kSigRequestLoad =
    "48 83 EC 58 41 83 79 08 01 0F 94 D0 88 44 24 40 0F B6 84 24 90 00 00 00 88 44 24 38 48 8B 84 24 88 00 00 00 48 89 "
    "44 24 30 48 8B 84 24 80 00 00 00 48 89 44 24 28 49 8B 01 4D 89 C1 49 89 D0 48 89 44 24 20 89 CA 48 8B 0D ?? ?? ?? ?? "
    "E8";
constexpr size_t kLoaderDisp = 0x49, kLoaderNext = 0x4D;
// The game's keep-loaded release ReleaseKeep(handle): drops one keep-loaded reference; at none left it tells the
// record manager, which may unload the record. Its body (exe+0xA8CA010; the game calls it through a jump at
// exe+0x9AB7A0). One match. Its first instruction after the push compares with the empty handle (lea at +5).
constexpr const char* kSigReleaseKeep =
    "53 48 83 EC 30 48 8D 05 ?? ?? ?? ?? 48 89 CB 48 39 C1 0F 84 ?? ?? ?? ?? 48 89 74 24 48 48 89 7C 24 50 4C 89 64 24 58 "
    "49 BC FF FF FF 00 FF FF FF 7F 4C 89 74 24 28 4C 89 7C 24 20 49 BF 00 00 00 00 00 00 00 80 48 89 6C 24 40 66 0F 1F 44 "
    "00 00 48 8B 73 08 48 8D 7E FF F7 C7 FF FF FF 00";
constexpr size_t kReleaseEmptyDisp = 8, kReleaseEmptyNext = 12;
// A call of the lookup with the record manager: mov r9d, <class>; lea rcx, [rip+manager]; mov r8, rax; xor edx, edx;
// call <the lookup's jump>. One match; the call must lead to the body above.
constexpr const char* kSigManager = "41 B9 F7 3B A1 78 48 8D 0D ?? ?? ?? ?? 4C 8B C0 33 D2 E8";
constexpr size_t kManagerDisp = 9, kManagerNext = 13, kCallAt = 18;
constexpr uint32_t kEntityBuilderClass = 0x971A842E;  // CRC32("EntityBuilder"): a character record
constexpr uint32_t kBuildTableClass = 0x22ECBE63;     // CRC32("BuildTable"): a look record
// The heroes' character records and their own looks (index = heroes::Hero).
constexpr unsigned long long kBuilder[3] = {0, 0x7C19C4ECA7ull, 0x103E739C7D0ull};  // ACD_CHM_PLA_Alexios, ACD_CHF_PLA_Kassandra
constexpr unsigned long long kOwnLook[3] = {0, 0x7C19C4ECE2ull, 0x103E739C903ull};  // their _VisualMaster look records
constexpr uintptr_t kLookList = 0x64;    // EntityBuilder: pointer (not 8-aligned) to its look list...
constexpr uintptr_t kLookCount = 0x6C;   // ...and the list's size word (the count in the low 16 bits)
constexpr uint32_t kLoadedBit = 0x80000000u;  // handle +8: bit 31 = the record is loaded
constexpr uint32_t kKeepMask = 0xFFFFFFu;     // handle +8: the low 24 bits count keep-loaded references
constexpr LONG64 kHandleRef = 1ll << 32;      // handle +8: one handle reference (the high dword counts them)
constexpr uintptr_t kHandleId = 0x10;         // handle +0x10: the record's file id
constexpr int kRequestPriority = 17;          // the loader's priority value (the game uses 0, 12, 13, 17; 17 game-tested)
constexpr unsigned char kRequestMode = 0;     // the request's last byte: the game's loader passes 0

// ---- Tuning ----------------------------------------------------------------------------------------------------------
constexpr ULONGLONG kCheckMs = 100;           // how often the heroes' looks are checked (also: is the asked-for skin loaded)
constexpr ULONGLONG kLoadWaitMs = 20000;      // a chosen skin not loaded this long after asking: given up (message)
constexpr ULONGLONG kSlowLoadMs = 2000;       // a load taking longer than this gets a "Loading..." message
constexpr ULONGLONG kReleaseLogMs = 5000;     // a let-go skin's state is logged this long after (did the game unload it?)
// A skin no hero wears is let go only once the game has reported the rebuild that took it off as finished
// (PlayerVisualSwapCompleteEvent, SwapFinished()), and this long after that report and after it came off: game test 14
// (2026-12-18) froze the game (43 GB of memory) when a mod skin was let go in the same frame the rebuild that took it off
// was asked for, before the game had finished it; another mod skin, let go the same way, was unloaded without trouble.
constexpr ULONGLONG kLetGoAfterSwapMs = 3000;
// A rebuild the game has not reported finished this long after it was asked for is taken as finished (logged).
constexpr ULONGLONG kSwapReportWaitMs = 15000;
constexpr size_t kMaxSkins = 500;             // lines read from the skins list
constexpr size_t kMaxNameChars = 60;          // a skin's name is cut here (letters: a name may be in any language, UTF-8)
constexpr size_t kMaxLineBytes = 4 * kMaxNameChars;  // a name's bytes read, at most (then cut by letters)
constexpr size_t kMaxPins = 1024;             // "keep" lines read from the skins lists (the mod skins' shaders too: up to 128 skins)
constexpr size_t kMaxHeadings = 64;           // "# <text>" lines read from the skins list
constexpr wchar_t kRebuildNoteName[] = L"Rebuilding.txt";  // next to the skins list: a skin rebuild in progress
constexpr char kHeadingMark = '#';            // a skins list line starting with it is a heading (so a name may not)
// A new choice takes effect (is loaded and put on) once it has stayed the same this long: the Mod Menu (1.1.0) steps
// through a list about every 0.33 s while its arrow is held, so holding skips past skins without loading each one,
// and a tap shows the skin. (The looks are checked every kCheckMs, so it shows at the first check after this.)
constexpr ULONGLONG kChoiceSettleMs = 400;
constexpr unsigned kAlexiosOnly = 1u << 1, kKassandraOnly = 1u << 2, kBothHeroes = kAlexiosOnly | kKassandraOnly;  // Skin::heroes
constexpr char kGearSuffix[] = " (with gear)";  // a skin's gear version, in messages and the log

// ---- Messages --------------------------------------------------------------------------------------------------------
constexpr char kMsgWears[] = "%s now wears %s.";
constexpr char kMsgOwn[] = "%s wears %s own look again.";
constexpr char kMsgNextSwitch[] = "%s will wear %s after the next switch.";
constexpr char kMsgLoading[] = "Loading the skin \"%s\"...";
constexpr char kMsgLoadFailed[] = "The skin \"%s\" did not load: is Character Editor's skin file installed? (see plugins\\CharacterEditor.log)";
constexpr char kMsgNotLoaded[] = "The skin \"%s\" is not in the game: is Character Editor's skin file installed? (see plugins\\CharacterEditor.log)";
constexpr const char* kPronoun[3] = {"their", "his", "her"};

using GetHandleFn = uintptr_t (*)(uintptr_t manager, unsigned long long id, uintptr_t object, uint32_t classId);
// The callback the loader calls on its worker thread: (state, group, &record handle, &owner handle, user data).
using LoadedFn = void (*)(int state, void* group, uintptr_t* record, uintptr_t* owner, uint64_t userData);
struct Callback {
    LoadedFn fn;
    int kind;  // 1 = called back even if the record did not load (the game passes 0)
    int pad;
};
using RequestFn = unsigned char (*)(int priority, unsigned long long id, uintptr_t* owner, const Callback* cb, uint64_t userData,
                                    void* group, unsigned char mode);
using ReleaseFn = void (*)(uintptr_t handle);

// One skin's loading state.
struct State {
    uintptr_t handle = 0;       // its handle (GetHandle: one handle reference, held for good); 0 = not looked up yet
    bool kept = false;          // a keep-loaded reference of ours is on it (GetHandleKeep): the game keeps it loaded
    ULONGLONG askedAt = 0;      // a load request is out since then (0 = none)
    bool queued = false;        // the loader took the request (else it is asked again at the next check)
    bool slowSaid = false;      // the "Loading..." message was shown for this request
    bool failed = false;        // the last request was given up: not asked again until chosen again or a loading screen
    ULONGLONG releasedAt = 0;   // our keep-loaded reference was dropped then (its state is logged a while later)
    ULONGLONG unwornSince = 0;  // kept, but no hero wants or wears it since then (0 = wanted or worn)
};

// A record a skin needs that does not load with it ("keep" lines of the skins list): asked for with the skin, waited
// for (the skin is put on only once all of them are loaded) and never let go once asked for. Two kinds:
// - the skin's own shader (a material template, and its compiled shader). The game keeps all of its own shaders loaded
//   (in its shared and DX11 files; none was seen loading or unloading in game test 12), while it unloads meshes,
//   textures and materials all the time. Letting go of a mod skin whose look carried its author's own shader froze the game
//   (memory growing to 51 GB) in tests 14 and 15 (2026-12-18); another, with more pieces but no shader of its own,
//   unloaded cleanly. The skin tool puts such pieces in files of their own.
// - pieces of a game look that nothing loads with it in Greece: those only its own world's load lists name (Isu
//   noble's belt-rope and necklace skeletons, ear piece; make_game_skins.py writes these lines), and records a file
//   of the look links that only a DLC world's files hold (Isu noble's tattoo picks one of six skin markings, five of
//   them only in Atlantis's file). The game reads such a piece as loaded in the rebuild and crashes if it is not
//   (exe+0xBCB6B08, a null object behind a keep-loaded handle; game tests 17-20, 2026-12-18/19: the crash note's
//   handle named marking 02).
struct Pin {
    unsigned long long id = 0;  // its file id
    uint32_t cls = 0;           // its class (the lookup makes the handle with it)
    unsigned long long look = 0;  // the look of the skin it goes with
    size_t skin = 0;            // that skin (index in g_list)
    std::string label;          // its name in the log
    uintptr_t handle = 0;       // its handle (from the keep-loaded lookup: our reference, never dropped)
    bool asked = false;         // its load request was taken
    bool loadedSaid = false;    // its being loaded was logged
};
std::vector<Pin> g_pins;
std::vector<Heading> g_headings;  // "# <text>" lines of the skins list
std::wstring g_notePath;          // the rebuild note (kRebuildNoteName)
LastCrash g_crash;                // the note found at start

GetHandleFn g_lookup = nullptr, g_keep = nullptr;
RequestFn g_request = nullptr;
ReleaseFn g_releaseKeep = nullptr;
uintptr_t g_manager = 0, g_empty = 0, g_loaderAt = 0;  // g_loaderAt: where the game keeps its loader (0 = TestHost)
std::vector<Skin> g_list;
std::vector<State> g_state;
std::atomic<int> g_called[kMaxSkins];  // the loader's callback state per skin (-1 = no call since the last look)
uintptr_t g_builder[3] = {}, g_own[3] = {};
int g_choice[3] = {};
bool g_wearGear[3] = {};              // per hero: wear the chosen skin's gear version (SetGear())
std::vector<int> g_gearIndex[3];      // per hero, per skin of the list: its gear version's place in g_list (-1 = none)
ULONGLONG g_choiceAt[3] = {};         // when the hero's choice last changed (Choose())
void (*g_beforeRebuild)(unsigned long long look) = nullptr;  // the editor's (SetBeforeRebuild)
std::unordered_map<unsigned long long, uintptr_t> g_records;  // LoadedObject's handles (one handle reference each, held for good)
bool g_rebuildPending = false;        // a rebuild was asked for (a skin change here, or a switch: Rebuilt()) and the
ULONGLONG g_rebuildAskedAt = 0;       //   game has not reported it finished yet
ULONGLONG g_swapDoneAt = 0;           // the game's last "finished rebuilding the player" (SwapFinished())
bool g_announce[3] = {};              // the player changed this hero's choice: say what happens
std::string g_note[3];                // the last state logged per hero (each change is logged once)
ULONGLONG g_lastCheck = 0;

template <class T>
bool Get(uintptr_t at, T& out) {
    return at && camdata::SafeRead(at, &out, sizeof out);
}

std::string Hex(unsigned long long id) {
    char buf[24];
    std::snprintf(buf, sizeof buf, "%llX", id);
    return buf;
}

std::string Format(const char* fmt, const char* a, const char* b) {
    char buf[300];
    std::snprintf(buf, sizeof buf, fmt, a, b);
    return buf;
}

std::string Seconds(ULONGLONG ms) {
    char buf[24];
    std::snprintf(buf, sizeof buf, "%.2f s", ms / 1000.0);
    return buf;
}

uintptr_t CallLookup(GetHandleFn fn, unsigned long long id, uint32_t classId) {
    uintptr_t h = 0;
    __try {
        h = fn(g_manager, id, 0, classId);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    return h == g_empty ? 0 : h;
}

uintptr_t Lookup(unsigned long long id, uint32_t classId) { return CallLookup(g_lookup, id, classId); }

bool OnDemand() { return g_keep && g_request && g_releaseKeep; }

// A handle's state in words, for the log.
std::string HandleText(uintptr_t h) {
    uintptr_t obj = 0;
    uint64_t w = 0;
    char buf[160];
    if (!Get(h, obj) || !Get(h + 8, w)) return "its handle is unreadable";
    std::snprintf(buf, sizeof buf, "%s (%u handle refs, %u keep-loaded refs)", obj && (w & kLoadedBit) ? "loaded" : "not loaded",
                  static_cast<unsigned>(w >> 32), static_cast<unsigned>(w & kKeepMask));
    return buf;
}

// Why a handle is not one of a loaded record of the class with the expected file id; "" = it is (the stand-in's
// records have no classes).
std::string Refused(uintptr_t h, unsigned long long id, uint32_t classId) {
    uintptr_t obj = 0;
    uint32_t flags = 0;
    unsigned long long hid = 0;
    char buf[160];
    if (!h) return "no handle (the lookup gave nothing)";
    if (!Get(h, obj) || !Get(h + 8, flags) || !Get(h + kHandleId, hid)) return "its handle is unreadable";
    if (hid != id) {
        std::snprintf(buf, sizeof buf, "its handle names another record (%llX)", hid);
        return buf;
    }
    if (!obj || !(flags & kLoadedBit)) return "not loaded";
    const uint32_t cls = heroes::IsTest() ? classId : heroes::ClassOf(obj);
    if (cls != classId) {
        std::snprintf(buf, sizeof buf, "of another class (%08X, expected %08X)", cls, classId);
        return buf;
    }
    return "";
}

void Note(int h, const std::string& note) {
    if (note == g_note[h]) return;
    g_note[h] = note;
    LOG("skins: %s: %s", heroes::Name(static_cast<heroes::Hero>(h)), note.c_str());
}

// The place in hero h's character record that holds the look it is built with (item 0 of its look list).
uintptr_t LookPlace(int h) {
    if (!g_builder[h]) g_builder[h] = Lookup(kBuilder[h], kEntityBuilderClass);
    if (!g_own[h]) g_own[h] = Lookup(kOwnLook[h], kBuildTableClass);
    if (const std::string why = Refused(g_builder[h], kBuilder[h], kEntityBuilderClass); !why.empty()) {
        Note(h, "its character record (" + Hex(kBuilder[h]) + "): " + why);
        return 0;
    }
    uintptr_t builder = 0, list = 0;
    uint32_t size = 0;
    if (!Get(g_builder[h], builder) || !Get(builder + kLookList, list) || !Get(builder + kLookCount, size) || !list || !(size & 0xFFFF)) {
        Note(h, "its character record has no look list");
        return 0;
    }
    return list;
}

// A name already in one of these heroes' lists (Skin::heroes bits): each hero's list needs different names.
bool Taken(const std::string& name, unsigned heroes) {
    for (const Skin& s : g_list)
        if ((s.heroes & heroes) && !_stricmp(s.name.c_str(), name.c_str())) return true;
    return false;
}

// Puts a look's handle into a look place (with a handle reference for the record's hold on it). False = an exception.
bool WritePlace(uintptr_t place, uintptr_t look, bool addRef) {
    __try {
        if (addRef) InterlockedExchangeAdd64(reinterpret_cast<volatile LONG64*>(look + 8), kHandleRef);
        InterlockedExchange64(reinterpret_cast<volatile LONG64*>(place), static_cast<LONG64>(look));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int SkinOf(uintptr_t handle) {
    for (size_t i = 0; i < g_state.size(); ++i)
        if (g_state[i].handle && g_state[i].handle == handle) return static_cast<int>(i);
    return -1;
}

const char* NameOf(int h, uintptr_t handle) {
    if (handle == g_own[h]) return "own look";
    const int i = SkinOf(handle);
    return i >= 0 ? g_list[i].name.c_str() : "something else";
}

uintptr_t HandleOf(size_t i) {
    if (!g_state[i].handle) g_state[i].handle = Lookup(g_list[i].look, kBuildTableClass);
    return g_state[i].handle;
}

bool LoadedSkin(size_t i) { return Refused(HandleOf(i), g_list[i].look, kBuildTableClass).empty(); }

bool LoadedHandle(uintptr_t h);

// The rebuild note: "<hero> <look> <name>", written right before a skin rebuild, removed once the game finished it.
void WriteRebuildNote(int h, size_t i) {
    if (g_notePath.empty()) return;
    if (FILE* f = _wfopen(g_notePath.c_str(), L"wb")) {
        std::fprintf(f, "%d %llX %s\r\n", h, g_list[i].look, g_list[i].name.c_str());
        std::fclose(f);
    }
}

void ClearRebuildNote() {
    if (!g_notePath.empty()) DeleteFileW(g_notePath.c_str());
}

// s cut after `letters` letters (UTF-8: a letter's bytes stay together).
std::string Cut(const std::string& s, size_t letters) {
    size_t i = 0;
    for (size_t n = 0; i < s.size(); ++i) {
        if ((static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) continue;  // (a letter's later bytes)
        if (n++ == letters) break;
    }
    return s.substr(0, i);
}

void ReadRebuildNote() {
    g_crash = {};
    FILE* f = g_notePath.empty() ? nullptr : _wfopen(g_notePath.c_str(), L"rb");
    if (!f) return;
    char line[256] = {};
    int h = 0, at = 0;
    unsigned long long look = 0;
    if (std::fgets(line, sizeof line, f) && std::sscanf(line, "%d %llx %n", &h, &look, &at) >= 2 && h >= 1 && h <= 2 && look) {
        g_crash.hero = h;
        g_crash.look = look;
        for (const char* c = line + at; *c && *c != '\r' && *c != '\n' && g_crash.name.size() < kMaxLineBytes; ++c) g_crash.name += *c;
        g_crash.name = Cut(g_crash.name, kMaxNameChars);
        LOG("skins: the game closed while %s was putting on %s (look %llX) last time: its rebuild was never reported finished",
            heroes::Name(static_cast<heroes::Hero>(h)), g_crash.name.c_str(), look);
    } else {
        LOG("skins: a rebuild note that is not \"<hero> <look> <name>\" was left; removed");
    }
    std::fclose(f);
    ClearRebuildNote();
}

// The first of skin i's pieces ("keep" lines) that is not loaded yet, or "" when all are.
std::string PieceNotLoaded(size_t i) {
    for (const Pin& p : g_pins)
        if (p.skin == i && !(p.handle && LoadedHandle(p.handle))) return "its " + p.label + " (" + Hex(p.id) + ") is not loaded";
    return "";
}

// The loader's callback (its worker thread): only noted here, logged on the render thread.
void OnLoaded(int state, void*, uintptr_t*, uintptr_t*, uint64_t userData) {
    if (userData < kMaxSkins) g_called[userData].store(state);
}
const Callback kCallback = {&OnLoaded, 0, 0};

// Our keep-loaded reference on skin i (once). False = none (the lookup failed or gave another handle).
bool Keep(size_t i) {
    State& s = g_state[i];
    if (s.kept) return true;
    const uintptr_t h = CallLookup(g_keep, g_list[i].look, kBuildTableClass);
    if (!h) return false;
    if (h != HandleOf(i)) {  // the record's handle changed meanwhile: give the reference back
        LOG("skins: %s: the keep-loaded lookup gave another handle (%p, not %p); not kept", g_list[i].name.c_str(),
            reinterpret_cast<void*>(h), reinterpret_cast<void*>(s.handle));
        __try {
            g_releaseKeep(h);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        return false;
    }
    s.kept = true;
    s.releasedAt = 0;
    return true;
}

bool CallRelease(uintptr_t h) {
    __try {
        g_releaseKeep(h);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Drops our keep-loaded reference on skin i: the game may unload it.
void Release(size_t i, const char* why, ULONGLONG now) {
    State& s = g_state[i];
    if (!s.kept) return;
    s.kept = false;
    const bool ok = CallRelease(s.handle);
    s.releasedAt = ok ? now : 0;
    LOG("skins: %s: let go (%s)%s: %s", g_list[i].name.c_str(), why, ok ? "" : " - the release FAILED (an exception)", HandleText(s.handle).c_str());
}

bool CallRequest(unsigned long long id, uintptr_t* owner, uint64_t userData, unsigned char& made) {
    __try {
        made = g_request(kRequestPriority, id, owner, &kCallback, userData, nullptr, kRequestMode);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool LoadedHandle(uintptr_t h) {
    uintptr_t obj = 0;
    uint32_t flags = 0;
    return Get(h, obj) && Get(h + 8, flags) && obj && (flags & kLoadedBit);
}

// Skin i's pinned records (its shader): our keep-loaded reference on each (never dropped: they stay loaded for the
// rest of the session), and each asked for once, before the skin itself (owner: hero h's character record).
void KeepPins(size_t i, int h) {
    for (Pin& p : g_pins) {
        if (p.skin != i || p.asked) continue;
        if (!p.handle) {
            p.handle = CallLookup(g_keep, p.id, p.cls);
            if (!p.handle) {
                LOG("skins: %s: its %s (%llX): no keep-loaded reference (the lookup gave nothing); asked again with the skin",
                    g_list[i].name.c_str(), p.label.c_str(), p.id);
                continue;
            }
            LOG("skins: %s: its %s (%llX) is kept loaded for the rest of the session: %s",
                g_list[i].name.c_str(), p.label.c_str(), p.id, HandleText(p.handle).c_str());
        }
        if (LoadedHandle(p.handle)) {
            p.asked = p.loadedSaid = true;
            LOG("skins: %s: its %s: loaded already", g_list[i].name.c_str(), p.label.c_str());
            continue;
        }
        uintptr_t owner = g_builder[h] ? g_builder[h] : g_empty;
        unsigned char made = 0;
        const bool ok = CallRequest(p.id, &owner, kMaxSkins, made);  // user data past the skins: the callback leaves it
        p.asked = ok && made;
        LOG("skins: %s: its %s (%llX): asked the game's loader for it: %s; %s", g_list[i].name.c_str(), p.label.c_str(), p.id,
            !ok ? "an EXCEPTION inside the request" : made ? "queued" : "not taken (asked again with the skin)", HandleText(p.handle).c_str());
    }
}

// Asks the game's loader for skin i (for hero h: the owner of the request). Our keep-loaded reference goes on first,
// so the skin stays loaded once the request is done. Its pinned records (its shader) are asked for first.
void Ask(size_t i, int h, ULONGLONG now) {
    State& s = g_state[i];
    if (!s.askedAt) {
        s.askedAt = now;
        s.slowSaid = false;
    }
    s.queued = false;
    if (!Keep(i)) {
        LOG("skins: %s: no keep-loaded reference (%s); not asked", g_list[i].name.c_str(), HandleText(s.handle).c_str());
        return;
    }
    uintptr_t loader = 0;
    if (g_loaderAt && (!Get(g_loaderAt, loader) || !loader)) {
        LOG("skins: %s: the game's loader is not up; asked again at the next check", g_list[i].name.c_str());
        return;
    }
    KeepPins(i, h);
    if (LoadedSkin(i)) {  // loaded already (another character wears it): only its pieces were missing
        s.queued = true;
        LOG("skins: %s (%llX): loaded already; waiting for its pieces", g_list[i].name.c_str(), g_list[i].look);
        return;
    }
    uintptr_t owner = g_builder[h] ? g_builder[h] : g_empty;
    unsigned char made = 0;
    const bool ok = CallRequest(g_list[i].look, &owner, i, made);
    s.queued = ok && made;
    LOG("skins: %s (%llX): asked the game's loader for it (for %s): %s; %s", g_list[i].name.c_str(), g_list[i].look,
        heroes::Name(static_cast<heroes::Hero>(h)), !ok ? "an EXCEPTION inside the request" : made ? "queued" : "not taken (asked again at the next check)",
        HandleText(s.handle).c_str());
}

// Each callback the loader made since the last check, and each let-go skin's state a while after, to the log.
void LogLoaderNews(ULONGLONG now) {
    for (Pin& p : g_pins)
        if (p.asked && !p.loadedSaid && LoadedHandle(p.handle)) {
            p.loadedSaid = true;
            LOG("skins: %s: its %s: loaded (kept for the rest of the session): %s", g_list[p.skin].name.c_str(), p.label.c_str(),
                HandleText(p.handle).c_str());
        }
    for (size_t i = 0; i < g_state.size(); ++i) {
        const int called = g_called[i].exchange(-1);
        if (called != -1) LOG("skins: %s: the game's loader called back (state %d): %s", g_list[i].name.c_str(), called, HandleText(g_state[i].handle).c_str());
        State& s = g_state[i];
        if (s.releasedAt && now - s.releasedAt >= kReleaseLogMs) {
            s.releasedAt = 0;
            LOG("skins: %s, %s after letting go: %s", g_list[i].name.c_str(), Seconds(kReleaseLogMs).c_str(), HandleText(s.handle).c_str());
        }
    }
}

bool InAPlace(uintptr_t handle) {
    for (int h = 1; h <= 2; ++h) {
        const uintptr_t place = LookPlace(h);
        uintptr_t item = 0;
        if (place && Get(place, item) && item == handle) return true;
    }
    return false;
}

std::string WornMessage(int h, uintptr_t want, bool mine) {
    const heroes::Hero hero = static_cast<heroes::Hero>(h);
    return want == g_own[h] ? Format(kMsgOwn, heroes::Name(hero), kPronoun[h]) : Format(mine ? kMsgWears : kMsgNextSwitch, heroes::Name(hero), NameOf(h, want));
}

bool FindBody(const char* what, const char* sig, bool function, uintptr_t& at, bool& hooked) {
    int count = 0;
    hooked = false;
    at = function ? sigscan::FindFunction(sig, &count, &hooked) : sigscan::Find(sig, &count);
    if (count == 1) return true;
    LOG("skins: the game's %s has %d matches (need 1): skins are not loaded on demand (only skins the game has loaded can be worn)", what, count);
    return false;
}

// The game's loader request, keep-loaded lookup and release (or the TestHost stand-ins). None = no loading on demand.
void FindLoader(HMODULE exe) {
    const auto testKeep = reinterpret_cast<GetHandleFn>(GetProcAddress(exe, "SurvivalTest_GetHandleKeep"));
    const auto testRequest = reinterpret_cast<RequestFn>(GetProcAddress(exe, "SurvivalTest_RequestLoad"));
    const auto testRelease = reinterpret_cast<ReleaseFn>(GetProcAddress(exe, "SurvivalTest_ReleaseKeep"));
    if (testKeep || testRequest || testRelease) {
        if (testKeep && testRequest && testRelease) {
            g_keep = testKeep;
            g_request = testRequest;
            g_releaseKeep = testRelease;
        }
        LOG("skins: loading on demand: %s", OnDemand() ? "using the TestHost stand-in loader" : "the TestHost has no stand-in loader: off");
        return;
    }
    const uintptr_t base = reinterpret_cast<uintptr_t>(exe);
    uintptr_t keep = 0, request = 0, release = 0;
    bool hookedKeep = false, hookedRequest = false, hookedRelease = false;
    if (!FindBody("keep-loaded lookup", kSigGetHandleKeep, true, keep, hookedKeep) || !FindBody("load request", kSigRequestLoad, false, request, hookedRequest) ||
        !FindBody("keep-loaded release", kSigReleaseKeep, true, release, hookedRelease))
        return;
    int32_t disp = 0;
    memcpy(&disp, reinterpret_cast<const void*>(keep + kEmptyDisp), 4);
    const uintptr_t keepEmpty = keep + kEmptyNext + disp;
    memcpy(&disp, reinterpret_cast<const void*>(release + kReleaseEmptyDisp), 4);
    const uintptr_t releaseEmpty = release + kReleaseEmptyNext + disp;
    if (keepEmpty != g_empty || releaseEmpty != g_empty) {
        LOG("skins: the keep-loaded lookup / release name another empty handle (exe+0x%llX / exe+0x%llX, not exe+0x%llX): skins are not loaded on demand",
            static_cast<unsigned long long>(keepEmpty - base), static_cast<unsigned long long>(releaseEmpty - base),
            static_cast<unsigned long long>(g_empty - base));
        return;
    }
    memcpy(&disp, reinterpret_cast<const void*>(request + kLoaderDisp), 4);
    g_loaderAt = request + kLoaderNext + disp;
    g_keep = reinterpret_cast<GetHandleFn>(keep);
    g_request = reinterpret_cast<RequestFn>(request);
    g_releaseKeep = reinterpret_cast<ReleaseFn>(release);
    LOG("skins: loading on demand: the game's keep-loaded lookup at exe+0x%llX%s, load request at exe+0x%llX (loader at exe+0x%llX), keep-loaded "
        "release at exe+0x%llX%s",
        static_cast<unsigned long long>(keep - base), hookedKeep ? " (hooked by another plugin)" : "", static_cast<unsigned long long>(request - base),
        static_cast<unsigned long long>(g_loaderAt - base), static_cast<unsigned long long>(release - base),
        hookedRelease ? " (hooked by another plugin)" : "");
}

// A skins list's skins, headings and keep lines, added to those read before. False = no such file.
bool ReadList(const std::wstring& listPath, size_t& hidden) {
    FILE* f = _wfopen(listPath.c_str(), L"rb");
    if (!f) return false;
    const size_t had = g_list.size();
    char line[512];
    unsigned heroes = kBothHeroes;  // the section the lines are in (before any: both)
    while (g_list.size() < kMaxSkins && std::fgets(line, sizeof line, f)) {
        if (line[0] == ';') continue;
        if (line[0] == kHeadingMark) {  // a heading of this section's heroes' lists
            std::string text;
            for (const char* c = line + 1; *c && *c != '\r' && *c != '\n'; ++c)
                if (static_cast<unsigned char>(*c) >= 32 && *c != '=' && *c != '[' && *c != ']' && *c != ';' && text.size() < kMaxLineBytes)
                    text += *c;
            text = Cut(text, kMaxNameChars);
            while (!text.empty() && text.front() == ' ') text.erase(0, 1);
            while (!text.empty() && text.back() == ' ') text.pop_back();
            if (g_headings.size() < kMaxHeadings) g_headings.push_back({g_list.size(), heroes, text});
            continue;
        }
        if (line[0] == '[') {  // [Alexios], [Kassandra] or [Both]
            std::string section(line + 1);
            section = section.substr(0, section.find(']'));
            heroes = !_stricmp(section.c_str(), "Alexios") ? kAlexiosOnly : !_stricmp(section.c_str(), "Kassandra") ? kKassandraOnly : kBothHeroes;
            if (heroes == kBothHeroes && _stricmp(section.c_str(), "Both"))
                LOG("skins: [%s] in the skins list is not [Alexios], [Kassandra] or [Both]: its skins are for both", section.c_str());
            continue;
        }
        if (!std::strncmp(line, "keep ", 5)) {  // keep <file id> <class> for <look file id> <label>
            Pin p;
            int at = 0;
            if (std::sscanf(line + 5, "%llx %x for %llx %n", &p.id, &p.cls, &p.look, &at) < 3 || !p.id || !p.look) {
                LOG("skins: a keep line that is not \"keep <file id> <class> for <look file id> <label>\": left out");
                continue;
            }
            for (const char* c = line + 5 + at; *c && *c != '\r' && *c != '\n'; ++c)
                if (static_cast<unsigned char>(*c) >= 32 && p.label.size() < kMaxNameChars) p.label += *c;
            if (p.label.empty()) p.label = "shader";
            if (g_pins.size() < kMaxPins) g_pins.push_back(p);
            else LOG("skins: more than %zu keep lines: keep %llX left out", kMaxPins, static_cast<unsigned long long>(p.id));
            continue;
        }
        char* end = nullptr;
        const unsigned long long id = std::strtoull(line, &end, 16);
        if (!id || !end || *end != ' ') continue;
        if (!dlcskins::Shown(id)) {  // a DLC or mod skin that could not be made on this PC
            ++hidden;
            continue;
        }
        std::string name = end + 1;
        while (!name.empty() && (name.back() == '\n' || name.back() == '\r' || name.back() == ' ')) name.pop_back();
        std::string clean;  // a name the ini and the Mod Menu can hold
        for (char c : name)
            if (static_cast<unsigned char>(c) >= 32 && c != '=' && c != '[' && c != ']' && c != ';') clean += c;
        while (!clean.empty() && (clean.front() == kHeadingMark || clean.front() == ' ')) clean.erase(0, 1);  // else a heading
        clean = Cut(clean, kMaxNameChars);
        while (!clean.empty() && clean.back() == ' ') clean.pop_back();
        if (clean.empty()) continue;
        const std::string base = Cut(clean, kMaxNameChars - 5);
        for (int n = 2; Taken(clean, heroes); ++n) clean = base + " (" + std::to_string(n) + ")";  // names must differ
        g_list.push_back({id, clean, heroes});
    }
    std::fclose(f);
    LOG("skins: %zu skin(s) in %ls", g_list.size() - had, listPath.c_str());
    return true;
}

}  // namespace

bool Install(const std::wstring& listPath, const std::wstring& modListPath) {
    g_list.clear();
    g_pins.clear();
    for (auto& v : g_gearIndex) v.clear();
    g_headings.clear();
    const size_t slash = listPath.find_last_of(L"\\/");
    g_notePath = (slash == std::wstring::npos ? std::wstring() : listPath.substr(0, slash + 1)) + kRebuildNoteName;
    ReadRebuildNote();
    size_t hidden = 0;
    const bool haveList = ReadList(listPath, hidden);
    const bool haveMods = !modListPath.empty() && ReadList(modListPath, hidden);  // the mod skins (made at start: dlcskins.h)
    if (haveList || haveMods) {
        if (hidden) LOG("skins: %zu DLC or mod skin(s) left out: not made on this PC (plugins\\CharacterEditor\\DlcSkins.log says why)", hidden);
        size_t head = 0;
        for (size_t i = 0; i <= g_list.size(); ++i) {
            for (; head < g_headings.size() && g_headings[head].before == i; ++head)
                LOG("skins:   heading \"%s\" (for %s)", g_headings[head].text.c_str(),
                    g_headings[head].heroes == kAlexiosOnly ? "Alexios" : g_headings[head].heroes == kKassandraOnly ? "Kassandra" : "both heroes");
            if (i < g_list.size())
                LOG("skins:   %zu: %s (look %llX, for %s)", i + 1, g_list[i].name.c_str(), g_list[i].look,
                    g_list[i].heroes == kAlexiosOnly ? "Alexios" : g_list[i].heroes == kKassandraOnly ? "Kassandra" : "both heroes");
        }
        for (size_t k = 0; k < g_pins.size();) {  // each keep line goes with the skin of its look
            Pin& p = g_pins[k];
            size_t i = 0;
            while (i < g_list.size() && g_list[i].look != p.look) ++i;
            if (i == g_list.size()) {
                LOG("skins: keep %llX (%s): no skin with the look %llX in the list; left out", p.id, p.label.c_str(), p.look);
                g_pins.erase(g_pins.begin() + k);
                continue;
            }
            p.skin = i;
            LOG("skins:   %s keeps %s (%llX, class %08X) loaded once chosen, for the rest of the session", g_list[i].name.c_str(),
                p.label.c_str(), p.id, p.cls);
            ++k;
        }
        // Each skin's gear version (dlcskins::GearOf: made on this PC with the DLC skins) is an entry of the list in
        // no hero's list (heroes 0): chosen in place of the skin when the hero wears gear, loaded and let go like any
        // skin, with the skin's keep lines.
        const size_t listed = g_list.size(), pins = g_pins.size();
        size_t gears = 0;
        for (int h = 1; h <= 2; ++h) g_gearIndex[h].assign(listed, -1);
        for (size_t i = 0; i < listed; ++i)
            for (int h = 1; h <= 2; ++h) {
                const unsigned long long gear = (g_list[i].heroes >> h & 1) ? dlcskins::GearOf(h, g_list[i].look) : 0;
                if (!gear || g_list.size() >= kMaxSkins) continue;
                g_gearIndex[h][i] = static_cast<int>(g_list.size());
                g_list.push_back({gear, g_list[i].name + kGearSuffix, 0});
                for (size_t k = 0; k < pins && g_pins.size() < kMaxPins; ++k)
                    if (g_pins[k].skin == i) {
                        Pin p = g_pins[k];
                        p.skin = g_list.size() - 1;
                        g_pins.push_back(p);
                    }
                ++gears;
            }
        LOG("skins: %zu skin(s) have a version that wears the hero's gear", gears);
    } else {
        LOG("skins: no skins list (%ls): no skins installed", listPath.c_str());
    }
    g_state.assign(g_list.size(), State{});
    for (auto& c : g_called) c.store(-1);

    const HMODULE exe = GetModuleHandleW(nullptr);
    if (auto test = reinterpret_cast<GetHandleFn>(GetProcAddress(exe, "SurvivalTest_GetHandle"))) {
        g_lookup = test;
        LOG("skins: using the TestHost stand-in record lookup");
        FindLoader(exe);
        return true;
    }
    int count = 0;
    bool hooked = false;
    const uintptr_t body = sigscan::FindFunction(kSigGetHandle, &count, &hooked);
    if (count != 1) {
        LOG("skins: the game's record lookup has %d matches (need 1): skins are off", count);
        return false;
    }
    const uintptr_t at = sigscan::Find(kSigManager, &count);
    if (count != 1) {
        LOG("skins: the record manager's reference has %d matches (need 1): skins are off", count);
        return false;
    }
    int32_t disp = 0;
    memcpy(&disp, reinterpret_cast<const void*>(at + kCallAt + 1), 4);
    uintptr_t target = at + kCallAt + 5 + disp;
    if (*reinterpret_cast<const unsigned char*>(target) == 0xE9) {  // the game's jump to the body
        memcpy(&disp, reinterpret_cast<const void*>(target + 1), 4);
        target = target + 5 + disp;
    }
    if (target != body && !hooked) {
        LOG("skins: the record manager's call leads to exe+0x%llX, not to the lookup: skins are off",
            static_cast<unsigned long long>(target - reinterpret_cast<uintptr_t>(exe)));
        return false;
    }
    memcpy(&disp, reinterpret_cast<const void*>(at + kManagerDisp), 4);
    g_manager = at + kManagerNext + disp;
    memcpy(&disp, reinterpret_cast<const void*>(body + kEmptyDisp), 4);
    g_empty = body + kEmptyNext + disp;
    g_lookup = reinterpret_cast<GetHandleFn>(body);
    const uintptr_t base = reinterpret_cast<uintptr_t>(exe);
    LOG("skins: the game's record lookup at exe+0x%llX%s, record manager exe+0x%llX, empty handle exe+0x%llX",
        static_cast<unsigned long long>(body - base), hooked ? " (hooked by another plugin)" : "",
        static_cast<unsigned long long>(g_manager - base), static_cast<unsigned long long>(g_empty - base));
    FindLoader(exe);
    return true;
}

bool Available() { return g_lookup != nullptr; }

const std::vector<Skin>& List() { return g_list; }
const std::vector<Heading>& Headings() { return g_headings; }

// The n-th skin of a hero's list -> 1 + its place in g_list (its gear version's when the hero wears gear); 0 = own look.
int Resolve(int h, int heroChoice) {
    for (size_t i = 0, n = 0; heroChoice > 0 && i < g_list.size(); ++i)
        if ((g_list[i].heroes >> h & 1) && ++n == static_cast<size_t>(heroChoice)) {
            const int gear = g_wearGear[h] && i < g_gearIndex[h].size() ? g_gearIndex[h][i] : -1;
            return (gear >= 0 ? gear : static_cast<int>(i)) + 1;
        }
    return 0;
}

void SetGear(heroes::Hero hero, bool on) {
    const int h = static_cast<int>(hero);
    if (h < 1 || h > 2 || g_wearGear[h] == on) return;
    g_wearGear[h] = on;
    LOG("skins: %s's skins %s", heroes::Name(hero), on ? "wear the equipped gear (where the skin has a gear version)" : "cover the gear");
}

bool HasGear(size_t i, heroes::Hero hero) {
    const int h = static_cast<int>(hero);
    return h >= 1 && h <= 2 && i < g_gearIndex[h].size() && g_gearIndex[h][i] >= 0;
}

void Choose(heroes::Hero hero, int heroChoice, bool announce) {
    const int h = static_cast<int>(hero);
    if (h < 1 || h > 2) return;
    const int choice = Resolve(h, heroChoice);
    if (choice == g_choice[h]) return;
    LOG("skins: %s is to wear %s", heroes::Name(hero), choice ? g_list[choice - 1].name.c_str() : "the own look");
    g_choice[h] = choice;
    g_choiceAt[h] = GetTickCount64();
    g_announce[h] = announce;
    if (choice) g_state[choice - 1].failed = false;  // chosen again: asked for again
    g_lastCheck = 0;  // at the next frame
}

void Rebuilt() {
    g_rebuildPending = true;
    g_rebuildAskedAt = GetTickCount64();
}

void SwapFinished() {
    const ULONGLONG now = GetTickCount64();
    if (g_rebuildPending) LOG("skins: the game finished the rebuild %s after it was asked for", Seconds(now - g_rebuildAskedAt).c_str());
    g_rebuildPending = false;
    g_swapDoneAt = now;
    crashnote::Disarm();
    ClearRebuildNote();
}

const LastCrash& CrashedLastTime() { return g_crash; }

unsigned long long LookOf(heroes::Hero hero, int heroChoice) {
    const int h = static_cast<int>(hero);
    if (h < 1 || h > 2) return 0;
    const int choice = Resolve(h, heroChoice);
    return choice ? g_list[choice - 1].look : 0;
}

bool Wearing(heroes::Hero hero, std::string& name, unsigned long long& look) {
    const int h = static_cast<int>(hero);
    name.clear();
    look = 0;
    if (h < 1 || h > 2 || g_choice[h] < 1 || g_choice[h] > static_cast<int>(g_list.size())) return false;
    const Skin& s = g_list[g_choice[h] - 1];
    look = s.look;
    name = s.name;
    const size_t n = std::strlen(kGearSuffix);
    if (name.size() > n && !name.compare(name.size() - n, n, kGearSuffix)) name.resize(name.size() - n);
    return true;
}

unsigned long long WornLook(heroes::Hero hero) {
    const int h = static_cast<int>(hero);
    if (h < 1 || h > 2 || !g_lookup) return 0;
    const uintptr_t place = LookPlace(h);
    uintptr_t item = 0;
    unsigned long long id = 0;
    if (!place || !Get(place, item) || !item || item == g_own[h] || !Get(item + kHandleId, id)) return 0;
    return id;
}

bool RebuildPending() { return g_rebuildPending; }

uintptr_t LoadedObject(unsigned long long id, uint32_t classId) {
    if (!g_lookup) return 0;
    uintptr_t& h = g_records[id];
    if (!h) h = Lookup(id, classId);
    uintptr_t obj = 0;
    uint64_t word = 0;
    if (!h || !Get(h, obj) || !Get(h + 8, word) || !(word & kLoadedBit)) return 0;
    return obj;
}

uintptr_t LoadedHandle(unsigned long long id, uint32_t classId) {
    if (!LoadedObject(id, classId)) return 0;
    return g_records[id];
}

bool PointAt(uintptr_t place, uintptr_t handle) { return place && handle && WritePlace(place, handle, true); }

bool Unpoint(uintptr_t place, uintptr_t gameHandle, uintptr_t ourHandle) {
    uintptr_t now = 0;
    if (!place || !Get(place, now) || now != ourHandle || !WritePlace(place, gameHandle, false)) return false;
    __try {
        InterlockedExchangeAdd64(reinterpret_cast<volatile LONG64*>(ourHandle + 8), -kHandleRef);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return true;
}

unsigned long long OwnLook(heroes::Hero hero) {
    const int h = static_cast<int>(hero);
    return h >= 1 && h <= 2 ? kOwnLook[h] : 0;
}

std::string RecordState(unsigned long long id) {
    const auto it = g_records.find(id);
    if (it == g_records.end() || !it->second) return "no handle (the lookup gave nothing)";
    char buf[40];
    std::snprintf(buf, sizeof buf, "handle %p: ", reinterpret_cast<void*>(it->second));
    return buf + HandleText(it->second);
}

void SetBeforeRebuild(void (*fn)(unsigned long long look)) { g_beforeRebuild = fn; }

void AfterLoadingScreen() {
    for (State& s : g_state) s.failed = false;
}

std::string Frame(bool allowed, bool& rebuilt) {
    rebuilt = false;
    if (!g_lookup) return "";
    const ULONGLONG now = GetTickCount64();
    if (now - g_lastCheck < kCheckMs) return "";
    g_lastCheck = now;
    LogLoaderNews(now);
    const heroes::Hero inUse = heroes::InUse();
    if (!allowed || inUse == heroes::Hero::None) return "";
    std::string msg;
    std::vector<char> wanted(g_list.size(), 0);
    for (int h = 1; h <= 2; ++h)
        if (g_choice[h] >= 1 && g_choice[h] <= static_cast<int>(g_list.size())) wanted[g_choice[h] - 1] = 1;
    for (int h = 1; h <= 2; ++h) {
        const heroes::Hero hero = static_cast<heroes::Hero>(h);
        const bool mine = hero == inUse;
        if (now - g_choiceAt[h] < kChoiceSettleMs) continue;  // still changing: the player is stepping through the list
        const uintptr_t place = LookPlace(h);
        uintptr_t item = 0;
        if (!place || !Get(place, item)) continue;
        if (const std::string why = Refused(g_own[h], kOwnLook[h], kBuildTableClass); !why.empty()) {
            Note(h, "its own look (" + Hex(kOwnLook[h]) + "): " + why + "; nothing changed");
            continue;
        }
        if (item != g_own[h] && SkinOf(item) < 0) {  // not put there by us: leave it alone
            char buf[160];
            std::snprintf(buf, sizeof buf, "its look place holds %p, neither its own look nor a skin; nothing changed", reinterpret_cast<void*>(item));
            Note(h, buf);
            continue;
        }
        uintptr_t want = g_own[h];
        std::string missing;  // the chosen skin, when it is not worn
        const int choice = g_choice[h];
        if (choice >= 1 && choice <= static_cast<int>(g_list.size())) {
            const size_t i = static_cast<size_t>(choice - 1);
            const Skin& s = g_list[i];
            State& st = g_state[i];
            const uintptr_t handle = HandleOf(i);
            const std::string refused = Refused(handle, s.look, kBuildTableClass);
            // Loaded, but a piece it needs is not (yet): wait for it, as for the skin (never put on without it).
            const std::string piece = refused.empty() && OnDemand() ? PieceNotLoaded(i) : "";
            const std::string why = refused.empty() ? piece : refused;
            if (why.empty()) {
                if (OnDemand()) Keep(i);
                if (st.askedAt) LOG("skins: %s: loaded, %s after asking: %s", s.name.c_str(), Seconds(now - st.askedAt).c_str(), HandleText(handle).c_str());
                st.askedAt = 0;
                want = handle;
            } else {
                // Not loaded: ask for it (once; again if the loader did not take it) and wait, wearing what the hero
                // wears now (or the own look, if that is this skin, unloaded meanwhile).
                const bool canAsk = OnDemand() && handle && (why == "not loaded" || !piece.empty()) && !st.failed;
                if (canAsk && st.askedAt && now - st.askedAt >= kLoadWaitMs) {
                    st.failed = true;
                    st.askedAt = 0;
                    LOG("skins: %s: not loaded %s after asking: given up (asked again when chosen again or after a loading screen): %s",
                        s.name.c_str(), Seconds(kLoadWaitMs).c_str(), HandleText(handle).c_str());
                    if (!wanted[i] || !InAPlace(handle)) Release(i, "it did not load", now);
                    if (g_announce[h]) msg = Format(kMsgLoadFailed, s.name.c_str(), "");
                    g_announce[h] = false;
                    missing = " (the chosen skin " + s.name + " did not load)";
                } else if (canAsk) {
                    if (!st.askedAt || !st.queued) Ask(i, h, now);
                    if (g_announce[h] && !st.slowSaid && now - st.askedAt >= kSlowLoadMs) {
                        st.slowSaid = true;
                        msg = Format(kMsgLoading, s.name.c_str(), "");
                    }
                    missing = " (the chosen skin " + s.name + " is loading" + (piece.empty() ? "" : "; " + piece) + ")";
                } else {
                    missing = " (the chosen skin " + s.name + ": " + why + (st.failed ? ", did not load" : "") + ")";
                    if (g_announce[h]) msg = Format(OnDemand() ? kMsgLoadFailed : kMsgNotLoaded, s.name.c_str(), "");
                    g_announce[h] = false;
                }
                // Meanwhile: what the hero wears now, if it is loaded (the own look always is: checked above).
                const int worn = SkinOf(item);
                if (item == g_own[h] || (worn >= 0 && item != handle && LoadedSkin(static_cast<size_t>(worn)))) {
                    Note(h, std::string("wears ") + NameOf(h, item) + missing);
                    continue;
                }
                want = g_own[h];
            }
        }
        if (item == want) {
            Note(h, std::string("wears ") + NameOf(h, want) + missing);
            if (g_announce[h]) msg = WornMessage(h, want, mine);
            g_announce[h] = false;
            continue;
        }
        if (mine && g_rebuildPending) {  // one rebuild at a time: the next look goes on once the game reports this one done
            Note(h, std::string("wears ") + NameOf(h, item) + "; " + NameOf(h, want) + " goes on once the game has finished the last rebuild");
            continue;
        }
        if (!WritePlace(place, want, want != g_own[h])) {  // the own look keeps the reference its record had
            Note(h, "writing its look place FAILED (an exception); nothing changed");
            continue;
        }
        LOG("skins: %s: %s -> %s%s (look place %p)%s", heroes::Name(hero), NameOf(h, item), NameOf(h, want), missing.c_str(),
            reinterpret_cast<void*>(place), mine ? "; rebuilding" : "; shows after the next switch");
        g_note[h].clear();
        if (mine) {
            const std::string what = std::string(heroes::Name(hero)) + " with " + NameOf(h, want);
            crashnote::Arm(what.c_str());
            if (const int worn = SkinOf(want); worn >= 0) WriteRebuildNote(h, static_cast<size_t>(worn));
            if (g_beforeRebuild) {  // the editor's choices into the look's sets first: this rebuild shows them
                unsigned long long id = 0;
                if (Get(want + kHandleId, id)) g_beforeRebuild(id);
            }
            rebuilt = heroes::Rebuild();
            if (!rebuilt) {
                ClearRebuildNote();
                crashnote::Disarm();
            }
            Rebuilt();
        }
        if (g_announce[h] && missing.empty()) {
            msg = WornMessage(h, want, mine);
            g_announce[h] = false;
        }
    }
    // Skins nobody wants or wears any more: let go, so the game can unload them; not while a rebuild is under way.
    if (g_rebuildPending && now - g_rebuildAskedAt >= kSwapReportWaitMs) {
        LOG("skins: the game has not reported the rebuild finished %s after it was asked for; taken as finished", Seconds(kSwapReportWaitMs).c_str());
        ClearRebuildNote();
        g_rebuildPending = false;
        g_swapDoneAt = now;
    }
    for (size_t i = 0; i < g_state.size(); ++i) {
        State& s = g_state[i];
        if (!s.kept) continue;
        if (wanted[i] || InAPlace(s.handle)) {
            if (s.unwornSince) LOG("skins: %s: worn again; kept", g_list[i].name.c_str());
            s.unwornSince = 0;
            continue;
        }
        if (s.askedAt) {  // asked for, then not chosen any more: never let go while the game's loader is at it
            if (LoadedSkin(i)) {
                LOG("skins: %s: loaded, %s after asking (not chosen any more)", g_list[i].name.c_str(), Seconds(now - s.askedAt).c_str());
                s.askedAt = 0;
            } else if (now - s.askedAt < kLoadWaitMs) {
                continue;
            } else {
                LOG("skins: %s: not loaded %s after asking (not chosen any more); let go", g_list[i].name.c_str(), Seconds(kLoadWaitMs).c_str());
                s.askedAt = 0;
            }
        }
        if (!s.unwornSince) {
            s.unwornSince = now;
            LOG("skins: %s: no hero wears it; let go %s after the game has finished the change", g_list[i].name.c_str(), Seconds(kLetGoAfterSwapMs).c_str());
        }
        if (!g_rebuildPending && now - s.unwornSince >= kLetGoAfterSwapMs && now - g_swapDoneAt >= kLetGoAfterSwapMs) {
            s.unwornSince = 0;
            Release(i, "no hero wears it, the change is done", now);
        }
    }
    return msg;
}

void LogState(const char* why) {
    if (!g_lookup) return;
    for (size_t i = 0; i < g_list.size(); ++i) {
        std::string refused = Refused(HandleOf(i), g_list[i].look, kBuildTableClass);
        if (refused.empty() && OnDemand()) refused = PieceNotLoaded(i);
        LOG("skins: %s: skin %zu, %s (%llX): %s%s", why, i + 1, g_list[i].name.c_str(), g_list[i].look,
            refused.empty() ? "loaded, can be worn" : refused.c_str(), !refused.empty() && OnDemand() ? " (loaded when chosen)" : "");
    }
    for (int h = 1; h <= 2; ++h) {
        const uintptr_t place = LookPlace(h);
        uintptr_t item = 0;
        if (place) Get(place, item);
        LOG("skins: %s: %s: chosen %s, wears %s", why, heroes::Name(static_cast<heroes::Hero>(h)),
            g_choice[h] ? g_list[g_choice[h] - 1].name.c_str() : "own look", place ? NameOf(h, item) : "(no look place)");
    }
}

}  // namespace skins
