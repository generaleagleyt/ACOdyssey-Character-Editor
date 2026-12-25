#include "dlcskins.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "dlcforge.h"
#include "log.h"
#include "startup.h"

namespace dlcskins {
namespace {

// ---- Tuning ----
// Raise it when the builder makes other bytes from the same inputs (a fix): every PC then makes its forge again.
constexpr char kBuilderVersion[] = "6";  // 2: "own" and "gear" lines (the gear skins); 3: each copy's own name key; 4: gear copies renamed;
                                         // 5: the armour fit and the marker record; 6: no stronger ties on bones townsfolk leave unposed
constexpr wchar_t kRecipeName[] = L"CharacterEditor\\DlcSkins.txt";  // in the plugins folder
constexpr wchar_t kStateName[] = L"CharacterEditor\\DlcSkins.ini";
constexpr wchar_t kReportName[] = L"CharacterEditor\\DlcSkins.log";
constexpr wchar_t kTempSuffix[] = L".hstmp";  // the forge being made (renamed into place once checked)
constexpr wchar_t kMutexName[] = L"Local\\HeroSwitchDlcSkins";  // the development name, kept: one maker at a time (two copies of the game)
constexpr DWORD kMutexWaitMs = 180000;
constexpr int kMaxChain = 99;  // DataPC_patch_01 .. _99
constexpr wchar_t kStateSection[] = L"Forge";

// ---- Messages (shown once in the game; the log has the details) ----
constexpr char kMsgMade[] = "Character Editor made its skins from your game files: %zu Fate of Atlantis skins and %zu that can wear your gear.";
constexpr char kMsgSome[] = "Character Editor made %zu of its %zu Fate of Atlantis skins and %zu of its %zu gear skins from your game files (plugins\\CharacterEditor\\DlcSkins.log says why).";
constexpr char kMsgFailed[] = "Character Editor could not make its DLC skins: %s (plugins\\CharacterEditor\\DlcSkins.log).";
constexpr char kMsgFitAll[] = " %zu pieces of armour and clothing now follow the body shapes.";
constexpr char kMsgFitSome[] = " %zu of %zu pieces of armour and clothing follow the body shapes (DlcSkins.log says why).";
constexpr char kMsgFitNone[] = " Armour and clothing could not be fitted to the body shapes (DlcSkins.log says why).";

// The armour fit (armourfit.h): its list, and the switch in CharacterEditor.ini (read at start: the forge is made then).
constexpr wchar_t kFitName[] = L"CharacterEditor\\ArmourFit.txt";  // in the plugins folder
constexpr wchar_t kIniName[] = L"CharacterEditor.ini";
constexpr wchar_t kFitSection[] = L"Shapes", kFitKey[] = L"FitArmour";
constexpr int kFitDefault = 1;

std::once_flag g_once;
std::unordered_set<unsigned long long> g_shown;  // the DLC looks Character Editor's forge holds
std::unordered_map<unsigned long long, unsigned long long> g_gear[3];  // per hero (1 Alexios, 2 Kassandra): skin look -> gear look
std::wstring g_statePath, g_recipePath;

std::wstring GameDir() {
    wchar_t path[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring p(path, n);
    const size_t slash = p.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring(L".") : p.substr(0, slash);
}
std::wstring PatchName(int n) {
    wchar_t b[40];
    std::swprintf(b, 40, L"DataPC_patch_%02d.forge", n);
    return b;
}
std::string Narrow(const std::wstring& w) {
    std::string s;
    for (wchar_t c : w) s += c < 128 ? static_cast<char>(c) : '?';
    return s;
}
std::string Now() {
    SYSTEMTIME t;
    GetLocalTime(&t);
    char b[32];
    std::snprintf(b, sizeof b, "%04u-%02u-%02u %02u:%02u:%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    return b;
}
bool ReadAll(const std::wstring& path, std::string& out) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return false;
    out.clear();
    char buf[1 << 16];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) out.append(buf, n);
    std::fclose(f);
    return true;
}
bool Attributes(const std::wstring& path, uint64_t& size, uint64_t& time) {
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a)) return false;
    size = (static_cast<uint64_t>(a.nFileSizeHigh) << 32) | a.nFileSizeLow;
    time = (static_cast<uint64_t>(a.ftLastWriteTime.dwHighDateTime) << 32) | a.ftLastWriteTime.dwLowDateTime;
    return true;
}

// FNV-1a, 64 bits: what the forge was made from, in one number.
struct Fingerprint {
    uint64_t h = 14695981039346656037ull;
    void Add(const void* p, size_t n) {
        for (const auto* b = static_cast<const unsigned char*>(p); n--; ++b) h = (h ^ *b) * 1099511628211ull;
    }
    void Add(const std::string& s) { Add(s.data(), s.size() + 1); }  // with its end, so "ab"+"c" differs from "a"+"bc"
    void Add(uint64_t v) { Add(&v, sizeof v); }
};

// A forge Character Editor made: it holds files with Character Editor's own ids (its marker, DLC copies), which no
// other forge has (its fitted meshes keep the game's ids).
bool IsOurs(const std::wstring& path) {
    std::vector<uint64_t> ids;
    if (!dlcforge::ForgeIds(path, ids)) return false;
    for (uint64_t id : ids)
        if (dlcforge::OurId(id)) return true;
    return false;
}

// The patch chain: which numbers are there, where it first breaks, and which forges are Character Editor's.
struct Chain {
    bool exists[kMaxChain + 2] = {};
    int end = 1;               // the first number missing (the chain the game reads: 01 .. end-1)
    std::vector<int> ours;     // Character Editor's forges, by number (normally one)
};
Chain ReadChain(const std::wstring& game) {
    Chain c;
    for (int n = 1; n <= kMaxChain; ++n) {
        const std::wstring p = game + L"\\" + PatchName(n);
        if (GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        c.exists[n] = true;
        if (n >= 2 && IsOurs(p)) c.ours.push_back(n);
    }
    while (c.end <= kMaxChain && c.exists[c.end]) ++c.end;
    return c;
}

// The game has opened its files when its own patch can no longer be opened alone.
bool GameHasFilesOpen(const std::wstring& game) {
    HANDLE h = CreateFileW((game + L"\\DataPC_patch_01.forge").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_SHARING_VIOLATION;
    CloseHandle(h);
    return false;
}

struct State {
    std::string fingerprint, file, error, made, message;
    uint64_t size = 0, time = 0;
    long long skins = -1, of = 0;  // -1: never made
    long long gears = 0, gearsOf = 0;  // the gear skins made / in the recipe
    long long fits = 0, fitsOf = 0;    // the gear meshes fitted / in the fit list
    bool Forge() const { return skins > 0 || gears > 0 || fits > 0; }  // a forge was made
};
std::string Get(const wchar_t* key) {
    wchar_t b[1024];
    GetPrivateProfileStringW(kStateSection, key, L"", b, 1024, g_statePath.c_str());
    return Narrow(b);
}
State ReadState() {
    State s;
    if (GetFileAttributesW(g_statePath.c_str()) == INVALID_FILE_ATTRIBUTES) return s;
    s.fingerprint = Get(L"Fingerprint");
    s.file = Get(L"File");
    s.size = std::strtoull(Get(L"Size").c_str(), nullptr, 10);
    s.time = std::strtoull(Get(L"Time").c_str(), nullptr, 10);
    const std::string skins = Get(L"Skins");
    s.skins = skins.empty() ? -1 : std::strtoll(skins.c_str(), nullptr, 10);
    s.of = std::strtoll(Get(L"Of").c_str(), nullptr, 10);
    s.gears = std::strtoll(Get(L"Gear").c_str(), nullptr, 10);
    s.gearsOf = std::strtoll(Get(L"GearOf").c_str(), nullptr, 10);
    s.fits = std::strtoll(Get(L"Fitted").c_str(), nullptr, 10);
    s.fitsOf = std::strtoll(Get(L"FitOf").c_str(), nullptr, 10);
    s.made = Get(L"Made");
    s.error = Get(L"Error");
    s.message = Get(L"Message");
    return s;
}
void WriteState(const State& s) {
    FILE* f = _wfopen(g_statePath.c_str(), L"wb");
    if (!f) {
        LOG("DLC skins: %ls could not be written", g_statePath.c_str());
        return;
    }
    std::fprintf(f,
                 "; Made by Character Editor: what its DLC skins forge was made from, so it is made again only when one of them changes.\r\n"
                 "; Delete this file to have it made again at the next start.\r\n[Forge]\r\nFingerprint=%s\r\nFile=%s\r\nSize=%llu\r\nTime=%llu\r\n"
                 "Skins=%lld\r\nOf=%lld\r\nGear=%lld\r\nGearOf=%lld\r\nFitted=%lld\r\nFitOf=%lld\r\nMade=%s\r\nError=%s\r\nMessage=%s\r\n",
                 s.fingerprint.c_str(), s.file.c_str(), static_cast<unsigned long long>(s.size), static_cast<unsigned long long>(s.time), s.skins, s.of,
                 s.gears, s.gearsOf, s.fits, s.fitsOf, s.made.c_str(), s.error.c_str(), s.message.c_str());
    std::fclose(f);
}
void WriteReport(const std::wstring& path, const std::vector<std::string>& lines) {
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return;
    for (const std::string& l : lines) std::fprintf(f, "%s\r\n", l.c_str());
    std::fclose(f);
}

// The looks the game will find: those of Character Editor's forge at `n` (0 = none), and the gear skins among them.
void Use(const std::wstring& game, int n) {
    g_shown.clear();
    for (auto& m : g_gear) m.clear();
    if (!n) {
        LOG("DLC skins: none (no forge of Character Editor's in the patch chain)");
        return;
    }
    std::vector<uint64_t> ids;
    if (dlcforge::ForgeIds(game + L"\\" + PatchName(n), ids))
        for (uint64_t id : ids)
            if (dlcforge::OurId(id) && id != dlcforge::kMarkerId) g_shown.insert(id);
    dlcforge::Recipe recipe;
    std::string error;
    size_t gears = 0;
    if (!g_recipePath.empty() && dlcforge::ReadRecipe(g_recipePath, recipe, error))
        for (const dlcforge::RecipeGear& g : recipe.gears) {
            const int h = g.hero == "Alexios" ? 1 : g.hero == "Kassandra" ? 2 : 0;
            if (h && g_shown.count(g.gear)) {
                g_gear[h][g.look] = g.gear;
                ++gears;
            }
        }
    LOG("DLC skins: %ls holds %zu copies (%zu gear skins)", PatchName(n).c_str(), g_shown.size(), gears);
}

void Body(const std::wstring& game, const std::wstring& plugins, const char* version) {
    const DWORD t0 = GetTickCount();
    g_statePath = plugins + kStateName;

    HANDLE mutex = CreateMutexW(nullptr, FALSE, kMutexName);
    const DWORD waited = mutex ? WaitForSingleObject(mutex, kMutexWaitMs) : WAIT_FAILED;
    if (waited != WAIT_OBJECT_0 && waited != WAIT_ABANDONED) {
        LOG("DLC skins: another copy of the game is still making them: using what is there");
        const Chain c = ReadChain(game);
        Use(game, !c.ours.empty() && c.ours.front() < c.end ? c.ours.front() : 0);
        if (mutex) CloseHandle(mutex);
        return;
    }
    struct Unlock {
        HANDLE m;
        ~Unlock() {
            ReleaseMutex(m);
            CloseHandle(m);
        }
    } unlock{mutex};

    const Chain chain = ReadChain(game);
    int current = 0;  // Character Editor's forge where the game reads it (all numbers before it there)
    for (int n : chain.ours)
        if (n < chain.end) {
            current = n;
            break;
        }
    for (int n = chain.end + 1; n <= kMaxChain; ++n)
        if (chain.exists[n])
            LOG("DLC skins: %ls comes after a gap in the patch chain (%ls is missing)%s", PatchName(n).c_str(), PatchName(chain.end).c_str(),
                std::find(chain.ours.begin(), chain.ours.end(), n) != chain.ours.end() ? ": Character Editor's own, made again where the game reads it"
                                                                                        : ": the game may never read it");
    for (int n = current + 1; current && n < chain.end; ++n)
        LOG("DLC skins: %ls (another mod's) comes after Character Editor's %ls", PatchName(n).c_str(), PatchName(current).c_str());

    const std::wstring recipePath = plugins + kRecipeName;
    g_recipePath = recipePath;
    std::string recipeBytes;
    if (!ReadAll(recipePath, recipeBytes)) {
        LOG("DLC skins: no recipe (%ls): none made", recipePath.c_str());
        Use(game, current);
        return;
    }
    if (!chain.exists[1]) {
        LOG("DLC skins: no DataPC_patch_01.forge in %ls: none made", game.c_str());
        Use(game, current);
        return;
    }
    const int slot = current ? current : chain.end;
    if (slot > kMaxChain) {
        LOG("DLC skins: the patch chain is full: none made");
        Use(game, 0);
        return;
    }

    // The armour fit: on unless switched off; its list (none = no fit).
    const bool fitOn = GetPrivateProfileIntW(kFitSection, kFitKey, kFitDefault, (plugins + kIniName).c_str()) != 0;
    const std::wstring fitPath = plugins + kFitName;
    std::string fitBytes;
    const bool fitList = fitOn && ReadAll(fitPath, fitBytes);
    if (!fitOn) LOG("DLC skins: the armour fit is off ([%ls] %ls=0)", kFitSection, kFitKey);
    else if (!fitList) LOG("DLC skins: no armour fit list (%ls): no armour fitted", fitPath.c_str());

    // What the forge is made from.
    Fingerprint fp;
    fp.Add(std::string(kBuilderVersion));
    fp.Add(recipeBytes);
    fp.Add(fitList ? fitBytes : std::string("no fit"));
    fp.Add(static_cast<uint64_t>(slot));
    std::vector<std::wstring> oursPaths;
    for (int n : chain.ours) oursPaths.push_back(game + L"\\" + PatchName(n));
    size_t inputs = 0;
    for (const dlcforge::GameForge& g : dlcforge::GameForges(game)) {
        bool own = false;
        for (const std::wstring& p : oursPaths) own = own || !_wcsicmp(p.c_str(), g.path.c_str());
        if (own) continue;
        fp.Add(g.key);
        fp.Add(g.rel);
        fp.Add(g.size);
        fp.Add(g.time);
        ++inputs;
    }
    char fpText[24];
    std::snprintf(fpText, sizeof fpText, "%016llX", static_cast<unsigned long long>(fp.h));

    State old = ReadState();
    const std::wstring target = game + L"\\" + PatchName(slot);
    uint64_t size = 0, time = 0;
    const bool have = current && Attributes(target, size, time);
    const bool upToDate = old.fingerprint == fpText && old.error.empty() && old.skins >= 0 &&
                          (!old.Forge() ? chain.ours.empty()
                                        : have && chain.ours.size() == 1 && old.file == Narrow(PatchName(slot)) && old.size == size && old.time == time);
    if (upToDate) {
        LOG("DLC skins: up to date (%lld of %lld skins, %lld of %lld gear skins, %lld of %lld meshes fitted; made %s from %zu forges)", old.skins,
            old.of, old.gears, old.gearsOf, old.fits, old.fitsOf, old.made.c_str(), inputs);
        Use(game, current);
        return;
    }
    LOG("DLC skins: to be made (%s): %ls", old.skins < 0 ? "never made" : old.fingerprint != fpText ? "what they are made from changed" : !old.error.empty() ? "the last try failed" : "the forge changed",
        PatchName(slot).c_str());
    if (GameHasFilesOpen(game)) {
        LOG("DLC skins: the game has opened its files already: they are made at the next start");
        Use(game, current);
        return;
    }

    // Make it.
    State s;
    s.fingerprint = fpText;
    s.made = Now();
    std::vector<std::string> report;
    report.push_back("Character Editor " + std::string(version) + ": DLC skins made " + s.made + " into " + Narrow(PatchName(slot)));
    dlcforge::Recipe recipe;
    std::string recipeError;
    dlcforge::Result r;
    dlcforge::FitList fit;
    std::string fitError;
    const bool fitting = fitList && dlcforge::ReadFitList(fitPath, fit, fitError);
    if (fitList && !fitting) report.push_back("armour fit: none: " + Narrow(fitPath) + ": " + fitError);
    if (!dlcforge::ReadRecipe(recipePath, recipe, recipeError)) {
        r.error = Narrow(recipePath) + ": " + recipeError;
    } else {
        const std::wstring tmp = target + kTempSuffix;
        DeleteFileW(tmp.c_str());  // a try that never finished
        dlcforge::Options o;
        o.game = game;
        o.slot = slot;
        o.out = tmp;
        o.stamp = static_cast<uint32_t>(std::time(nullptr));
        o.fit = fitting ? &fit : nullptr;
        r = dlcforge::Build(recipe, o);
        if (fitList && !fitting) r.fitsOf = 1;  // (a list that could not be read: "could not be fitted")
        if (r.written && (!r.looks.empty() || !r.gears.empty() || r.fits)) {
            const bool free = GetFileAttributesW(target.c_str()) == INVALID_FILE_ATTRIBUTES;
            if (!free && !IsOurs(target)) {
                r.error = Narrow(PatchName(slot)) + " is another mod's now: left as it is";
            } else if (!MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                char b[160];
                std::snprintf(b, sizeof b, "the new forge could not be put in place (Windows error %lu)", GetLastError());
                r.error = b;
            }
        }
        if (!r.error.empty() || (r.looks.empty() && r.gears.empty() && !r.fits)) DeleteFileW(tmp.c_str());
    }
    s.of = static_cast<long long>(recipe.skins.size());
    s.gearsOf = static_cast<long long>(recipe.gears.size());
    s.fitsOf = static_cast<long long>(r.fitsOf);
    for (const std::string& l : r.report) report.push_back(l);
    int now = current;
    if (!r.error.empty()) {
        s.error = r.error;
        s.skins = old.skins;
        s.gears = old.gears;
        s.fits = old.fits;
        s.file = old.file;
        report.push_back("NOT MADE: " + r.error + (current ? "; the forge made before stays" : ""));
        char b[512];
        std::snprintf(b, sizeof b, kMsgFailed, r.error.c_str());
        s.message = b;
    } else {
        // Character Editor's other forges (an old place) go; the one made is the only one.
        for (int n : chain.ours) {
            const std::wstring p = game + L"\\" + PatchName(n);
            if ((n != slot || (r.looks.empty() && r.gears.empty() && !r.fits)) && IsOurs(p)) {
                const bool gone = DeleteFileW(p.c_str()) != 0;
                report.push_back((gone ? "removed Character Editor's old " : "could not remove Character Editor's old ") + Narrow(PatchName(n)));
            }
        }
        s.skins = static_cast<long long>(r.looks.size());
        s.gears = static_cast<long long>(r.gears.size());
        s.fits = static_cast<long long>(r.fits);
        if (!s.Forge()) {
            now = 0;
            report.push_back("no skin could be made and no armour fitted: no forge");
        } else {
            now = slot;
            s.file = Narrow(PatchName(slot));
            Attributes(target, s.size, s.time);
            report.push_back("wrote " + s.file + ": " + std::to_string(r.bytes) + " bytes");
            char b[320], f[200] = "";
            const bool changed = s.skins != old.skins || s.gears != old.gears || s.fits != old.fits || s.fitsOf != old.fitsOf;
            if (changed && s.skins == s.of && s.gears == s.gearsOf)
                std::snprintf(b, sizeof b, kMsgMade, static_cast<size_t>(s.skins), static_cast<size_t>(s.gears));
            else if (changed)
                std::snprintf(b, sizeof b, kMsgSome, static_cast<size_t>(s.skins), static_cast<size_t>(s.of), static_cast<size_t>(s.gears),
                              static_cast<size_t>(s.gearsOf));
            else b[0] = 0;
            if (changed && s.fitsOf) {
                if (s.fits == s.fitsOf) std::snprintf(f, sizeof f, kMsgFitAll, static_cast<size_t>(s.fits));
                else if (s.fits) std::snprintf(f, sizeof f, kMsgFitSome, static_cast<size_t>(s.fits), static_cast<size_t>(s.fitsOf));
                else std::snprintf(f, sizeof f, "%s", kMsgFitNone);
            }
            s.message = std::string(b) + f;
        }
    }
    char took[48];
    std::snprintf(took, sizeof took, "took %lu ms", GetTickCount() - t0);
    report.push_back(took);
    for (const std::string& l : report) LOG("DLC skins: %s", l.c_str());
    WriteReport(plugins + kReportName, report);
    WriteState(s);
    Use(game, now);
}

int Guarded(const std::wstring* game, const std::wstring* plugins, const char* version) {
    __try {
        Body(*game, *plugins, version);
        return 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 1;
    }
}

}  // namespace

void Prepare(const char* version, const char* who) {
    std::call_once(g_once, [&] {
        LOG("DLC skins: checked by %s", who);
        PrepareIn(GameDir(), startup::PluginDir(), version);
    });
}

void PrepareIn(const std::wstring& game, const std::wstring& plugins, const char* version) {
    static std::once_flag once;  // (inside Prepare's: once per process too)
    std::call_once(once, [&] {
        int crashed = 0;
        try {
            crashed = Guarded(&game, &plugins, version);
        } catch (...) {
            crashed = 2;
        }
        if (crashed) {
            g_shown.clear();
            LOG("DLC skins: the maker failed unexpectedly (%s): none shown", crashed == 1 ? "a fault" : "an exception");
        }
    });
}

bool Shown(unsigned long long look) { return !dlcforge::OurId(look) || g_shown.count(look) != 0; }

unsigned long long GearOf(int hero, unsigned long long look) {
    if (hero < 1 || hero > 2) return 0;
    const auto it = g_gear[hero].find(look);
    return it == g_gear[hero].end() ? 0 : it->second;
}

std::string TakeMessage() {
    if (g_statePath.empty()) return {};
    const std::string m = Get(L"Message");
    if (!m.empty()) WritePrivateProfileStringW(kStateSection, L"Message", L"", g_statePath.c_str());
    return m;
}

}  // namespace dlcskins
