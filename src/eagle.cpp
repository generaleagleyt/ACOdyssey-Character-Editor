#include "eagle.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>

#include "camdata.h"
#include "log.h"
#include "sigscan.h"

namespace eagle {
namespace {

// Tuning (one place).
constexpr ULONGLONG kCheckMs = 1000;      // how often the two waits are looked at
constexpr float kNeverSeconds = 100000;   // the wait that means "never" (28 hours)
constexpr float kGameWait[2] = {10, 20};  // the game's own (1.5.6), used only if ours were already there at the first look
constexpr float kMostSeconds = 3600;      // a wait above this (or below 0) is not the game's: nothing is written

// mov rcx, [GamePlaySettings]; mov [rsp+..], r14; mov r14, [rcx+1148h] (the eagle's timer routine)
constexpr const char* kSig = "48 8B 0D ?? ?? ?? ?? 4C 89 B4 24 ?? ?? ?? ?? 4C 8B B1 48 11 00 00";
constexpr size_t kGlobalDisp = 3, kGlobalNext = 7;
constexpr uintptr_t kFalconry = 0x1148;             // GamePlaySettings: its FalconrySettings
constexpr uintptr_t kWaits = 0x110;                 // FalconrySettings: shortest, longest wait (two floats)
constexpr uint32_t kFalconryClass = 0xF0499142;     // CRC32("FalconrySettings")
constexpr size_t kTypeSlot = 8 * sizeof(uintptr_t); // a class's type function: mov eax, <CRC32 of its name>; ret

struct Waits {
    float s[2];
};

uintptr_t g_global = 0;  // holds the pointer to GamePlaySettings
uintptr_t g_test = 0;    // the stand-in game's FalconrySettings
std::atomic<bool> g_lands{true};
bool g_known = false;    // g_game holds the game's own waits
Waits g_game{};
bool g_refused = false;  // logged: the numbers there are not waits
ULONGLONG g_lastCheck = 0;

template <class T>
bool Get(uintptr_t at, T& out) {
    return at >= 0x10000 && camdata::SafeRead(at, &out, sizeof out);
}

bool IsFalconry(uintptr_t obj) {
    uintptr_t vt = 0, fn = 0;
    unsigned char code[6] = {};
    if (!Get(obj, vt) || !Get(vt + kTypeSlot, fn) || !Get(fn, code)) return false;
    uint32_t cls = 0;
    memcpy(&cls, code + 1, sizeof cls);
    return code[0] == 0xB8 && code[5] == 0xC3 && cls == kFalconryClass;
}

// The loaded settings object; 0 = none yet (the game is starting).
uintptr_t Settings() {
    if (g_test) return g_test;
    uintptr_t play = 0, falconry = 0;
    if (!Get(g_global, play) || !Get(play + kFalconry, falconry)) return 0;
    return IsFalconry(falconry) ? falconry : 0;
}

bool Ours(const Waits& w) { return w.s[0] == kNeverSeconds && w.s[1] == kNeverSeconds; }
bool Plausible(const Waits& w) { return w.s[0] >= 0 && w.s[0] <= w.s[1] && w.s[1] <= kMostSeconds; }

}  // namespace

bool Install() {
    const HMODULE exe = GetModuleHandleW(nullptr);
    using TestFn = uintptr_t (*)();
    if (auto test = reinterpret_cast<TestFn>(GetProcAddress(exe, "SurvivalTest_FalconrySettings"))) {
        g_test = test();
        LOG("eagle: using the TestHost stand-in settings");
        return true;
    }
    int count = 0;
    const uintptr_t at = sigscan::Find(kSig, &count);
    if (count != 1) {
        LOG("eagle: the eagle's timer code has %d matches (need 1): the eagle setting does nothing (another game version?)", count);
        return false;
    }
    int32_t disp = 0;
    memcpy(&disp, reinterpret_cast<const void*>(at + kGlobalDisp), sizeof disp);
    g_global = at + kGlobalNext + disp;
    LOG("eagle: the eagle's timer code at exe+0x%llX, the game's settings pointer at exe+0x%llX",
        static_cast<unsigned long long>(at - reinterpret_cast<uintptr_t>(exe)),
        static_cast<unsigned long long>(g_global - reinterpret_cast<uintptr_t>(exe)));
    return true;
}

void Set(bool lands) {
    if (g_lands.exchange(lands) != lands) LOG("eagle: lands when the hero stands still: %s", lands ? "yes (the game's)" : "no");
}

void Frame() {
    const ULONGLONG now = GetTickCount64();
    if ((!g_global && !g_test) || now - g_lastCheck < kCheckMs) return;
    g_lastCheck = now;
    const bool lands = g_lands;
    const uintptr_t obj = Settings();
    Waits w{};
    if (!obj || !Get(obj + kWaits, w)) return;
    if (!Ours(w)) {
        if (!Plausible(w)) {
            if (!g_refused) LOG("eagle: the settings hold %.3f and %.3f, not waits: nothing is written", w.s[0], w.s[1]);
            g_refused = true;
            return;
        }
        if (!g_known) LOG("eagle: the game's waits before the eagle lands: %.1f to %.1f s", w.s[0], w.s[1]);
        g_game = w;
        g_known = true;
    }
    if (lands != Ours(w)) return;  // already as wanted
    Waits want{{kNeverSeconds, kNeverSeconds}};
    if (lands) want = g_known ? g_game : Waits{{kGameWait[0], kGameWait[1]}};
    const bool ok = camdata::SafeWrite(obj + kWaits, &want, sizeof want);
    LOG("eagle: waits set to %.1f and %.1f s%s", want.s[0], want.s[1], ok ? "" : ": NOT written");
}

}  // namespace eagle
