#include "lookcam.h"

#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "ModMenuAPI.h"
#include "camdata.h"
#include "camhold.h"
#include "log.h"

namespace lookcam {
namespace {

// ---- Tuning ----
// The close-up's place, from the hero's pivot: sideways, back (negative = behind), up, in metres. Game test
// 2026-12-23 ("view G", "perfect"): the original game's standing camera (ACD_Ground#0, level points (0, -3.5, 0))
// x 0.28, 5 cm up. Closer (x 0.24) the hero faded out.
constexpr float kCloseUp[3] = {0.0f, -0.98f, 0.05f};
constexpr char kModName[] = "Character Editor";  // [Mod] Name= of our menu file
constexpr char kPageName[] = "Look";        // the page that gets the close-up
constexpr int kShownDuringPlay = 2;         // ModMenu_ShownPage: open during play
constexpr ULONGLONG kSettleAfterTakeMs = 400;  // after taking the hold, before writing: a Camera Editor step in flight ends
                                               // (its worker looks for work every 250 ms)
constexpr ULONGLONG kTakeRetryMs = 2000;
constexpr ULONGLONG kSearchAfterPlayMs = 3000;  // the search ahead after a loading screen: this long into play
                                               // (the game builds its camera objects as the area starts)    // another mod holds the camera: ask again this often

struct Obj {
    uintptr_t addr;
    float found[camdata::kFloats];    // what it held before the close-up (put back after)
};

std::atomic<bool> g_on{true};
// The objects, found by a background search (a few seconds over all memory).
std::mutex g_mx;
std::vector<uintptr_t> g_objects;
bool g_haveObjects = false;
std::atomic<bool> g_searching{false};
// The close-up in place (render thread only).
std::vector<Obj> g_written;
float g_closeUp[camdata::kFloats];
bool g_held = false, g_wantedLast = false, g_loggedBusy = false;
bool g_gaveUp = false;
bool g_used = false;  // the close-up was on this session: after a loading screen, search again at once (the search
                      // takes seconds in the game; then the next close-up comes without the wait)  // nothing could be written: no close-up until the next loading screen
ULONGLONG g_takenAt = 0, g_lastTry = 0, g_seenLoading = 0, g_playSince = 0;

ModMenu_ShownPageFn ShownPageFn() {
    static ModMenu_ShownPageFn fn = nullptr;
    static int looked = 0;
    if (!fn && looked < 600) {
        if (HMODULE m = GetModuleHandleW(L"ModMenu.asi")) fn = reinterpret_cast<ModMenu_ShownPageFn>(GetProcAddress(m, "ModMenu_ShownPage"));
        ++looked;
    }
    return fn;
}

// A Third Person Camera Editor older than 0.2.0 doesn't know the camera hold: it would take the close-up for the
// game's camera and keep it after. With one installed there is no close-up.
bool OldCameraEditor() {
    HMODULE m = GetModuleHandleW(L"ThirdPersonCameraEditor.asi");
    return m && !GetProcAddress(m, "TPCE_HonoursCameraHold");
}

bool LookPageShown() {
    ModMenu_ShownPageFn fn = ShownPageFn();
    if (!fn) return false;
    char mod[64], page[64];
    return fn(mod, sizeof mod, page, sizeof page) == kShownDuringPlay && !_stricmp(mod, kModName) && !_stricmp(page, kPageName);
}

DWORD WINAPI Search(LPVOID) {
    camdata::ScanStats st;
    std::vector<uintptr_t> found = camdata::FindObjects(&st);
    LOG("lookcam: %zu camera object(s) found (%.1f s)", found.size(), st.seconds);
    {
        std::lock_guard<std::mutex> lk(g_mx);
        g_objects = std::move(found);
        g_haveObjects = true;
    }
    g_searching = false;
    return 0;
}

void StartSearch() {
    if (g_searching.exchange(true)) return;
    if (HANDLE t = CreateThread(nullptr, 0, Search, nullptr, 0, nullptr)) CloseHandle(t);
    else g_searching = false;
}

// The close-up in: what each object holds is kept, then the close-up written.
void Write() {
    std::vector<uintptr_t> objects;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        objects = g_objects;
    }
    size_t failed = 0;
    for (uintptr_t a : objects) {
        Obj o{a, {}};
        if (!camdata::Read(a, o.found) || !camdata::Write(a, g_closeUp)) {
            ++failed;
            continue;
        }
        g_written.push_back(o);
    }
    LOG("lookcam: close-up on (%zu camera object(s), %zu not written)", g_written.size(), failed);
}

// The numbers found put back, where the close-up is still there (the game may have reused an object meanwhile).
void PutBack(const char* why) {
    size_t back = 0, changed = 0;
    float now[camdata::kFloats];
    for (const Obj& o : g_written) {
        if (!camdata::Read(o.addr, now) || std::memcmp(now, g_closeUp, sizeof now) != 0) {
            ++changed;
            continue;
        }
        if (camdata::Write(o.addr, o.found)) ++back;
    }
    if (!g_written.empty()) LOG("lookcam: close-up off (%s): %zu camera object(s) put back, %zu changed meanwhile (left)", why, back, changed);
    g_written.clear();
}

void Release(const char* why) {
    PutBack(why);
    if (g_held) camhold::Give();
    g_held = false;
    g_takenAt = 0;
}

}  // namespace

void Set(bool on) {
    if (g_on.exchange(on) != on) LOG("lookcam: the Look page's close-up camera is %s", on ? "on" : "off");
}

void Frame(bool inPlay, ULONGLONG loadingSince) {
    static bool filled = false;
    if (!filled) {
        for (int p = 0; p < 12; ++p) std::memcpy(g_closeUp + p * 3, kCloseUp, sizeof kCloseUp);
        filled = true;
    }
    const ULONGLONG now = GetTickCount64();
    const bool want = g_on && inPlay && LookPageShown();
    if (!inPlay) g_playSince = 0;
    else if (!g_playSince) g_playSince = now;
    if (loadingSince != g_seenLoading) {  // a loading screen: the objects may be new
        g_seenLoading = loadingSince;
        Release("a loading screen");
        std::lock_guard<std::mutex> lk(g_mx);
        g_objects.clear();
        g_haveObjects = false;
        g_gaveUp = false;
    }
    if (want != g_wantedLast) {
        LOG("lookcam: the Look page is %s", want ? "shown: close-up wanted" : "no longer shown");
        g_wantedLast = want;
        g_loggedBusy = false;
    }
    if (!want) {
        if (g_held || !g_written.empty()) Release("the Look page is no longer shown");
        bool have;
        {
            std::lock_guard<std::mutex> lk(g_mx);
            have = g_haveObjects;
        }
        if (g_used && g_on && inPlay && !have && !g_gaveUp && now - g_playSince >= kSearchAfterPlayMs) StartSearch();  // ready for the next time
        return;
    }
    if (!g_written.empty() || g_gaveUp) return;  // on, or not possible here
    bool have;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        have = g_haveObjects;
    }
    if (!have) {
        StartSearch();
        return;
    }
    if (!g_held) {
        if (OldCameraEditor()) {
            if (!g_loggedBusy) LOG("lookcam: the Third Person Camera Editor installed is older than 0.2.0 (no camera hold): no close-up");
            g_loggedBusy = true;
            return;
        }
        if (g_lastTry && now - g_lastTry < kTakeRetryMs) return;
        g_lastTry = now;
        if (!camhold::Take("Character Editor")) {
            std::string who;
            camhold::HeldByOther(&who);
            if (!g_loggedBusy) LOG("lookcam: %s holds the camera: no close-up until it gives it back", who.c_str());
            g_loggedBusy = true;
            return;
        }
        g_held = true;
        g_takenAt = now;
        return;
    }
    if (now - g_takenAt < kSettleAfterTakeMs) return;
    Write();
    g_used = true;
    if (g_written.empty()) {
        LOG("lookcam: no camera object could be changed: no close-up until the next loading screen");
        g_gaveUp = true;
        Release("nothing written");
    }
}

}  // namespace lookcam
