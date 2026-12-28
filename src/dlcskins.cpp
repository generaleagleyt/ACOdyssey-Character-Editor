#include "dlcskins.h"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "dlcforge.h"
#include "log.h"
#include "modforge.h"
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
constexpr char kMsgModsMade[] = "Character Editor made these mod skins: %s.";
constexpr char kMsgModsLeftOut[] = "Left out of the mod skins: %s (plugins\\CharacterEditor\\DlcSkins.log says why).";
constexpr char kMsgModsRenamed[] = "A skin's name cannot hold = ; [ or ], so these are shown as: %s.";
constexpr char kMsgMore[] = " and %zu more";
constexpr char kMsgHeroAfter[] = "%s (%s)";  // a mod skin's name and its hero
constexpr size_t kMaxMessageNames = 6;     // names in one message, at most

// The mod skins (modforge.h): skin mods the player put into plugins\CharacterEditor\Mod skins, made into the forge.
constexpr wchar_t kModFolderName[] = L"CharacterEditor\\Mod skins";   // in the plugins folder
constexpr wchar_t kModListName[] = L"CharacterEditor\\ModSkins.txt";  // the mod skins made: the skins list reads it after Skins.txt
constexpr wchar_t kSkinsListName[] = L"CharacterEditor\\Skins.txt";   // a mod skin may not take one of its names
constexpr char kModBuilderVersion[] = "1";  // raise it when the mod skins come out as other bytes from the same files
constexpr char kModHeading[] = "Mod skins";  // their heading in the heroes' lists
constexpr char kOwnLookName[] = "Own look";  // the first entry of each hero's list (settings.cpp): not a skin's name
constexpr char kWhyNotSkin[] = "not a skin mod: it holds no Kassandra or Alexios look (install it the usual way)";
constexpr char kWhyNoName[] = "its name has nothing left once = ; [ ] and the like are taken out: rename it";
constexpr char kWhyTaken[] = "another skin of %s has this name: rename the file or folder";
constexpr char kWhyTooMany[] = "more than %zu mod skins";
constexpr unsigned kAlexiosBit = 2, kKassandraBit = 4;  // a skins list section's heroes (skins.h: bit index = heroes::Hero)

// The armour fit (armourfit.h): its list, and the switch in CharacterEditor.ini (read at start: the forge is made then).
constexpr wchar_t kFitName[] = L"CharacterEditor\\ArmourFit.txt";  // in the plugins folder
constexpr wchar_t kIniName[] = L"CharacterEditor.ini";
constexpr wchar_t kFitSection[] = L"Shapes", kFitKey[] = L"FitArmour";
constexpr int kFitDefault = 1;

constexpr char kTestExport[] = "SurvivalTest_GetHandle";        // the stand-in game's (TestHost) export
constexpr wchar_t kTestGameVar[] = L"CHARACTEREDITOR_TEST_GAME";  // its test game folder

std::once_flag g_once;
std::unordered_set<unsigned long long> g_shown;  // the DLC looks Character Editor's forge holds
std::unordered_map<unsigned long long, unsigned long long> g_gear[3];  // per hero (1 Alexios, 2 Kassandra): skin look -> gear look
std::wstring g_statePath, g_recipePath;

std::wstring GameDir() {
    // The stand-in game (TestHost, test/run_all.py) names a test game folder: its own folder holds no game files.
    // Never in the game: only an exe with the stand-in's export.
    if (GetProcAddress(GetModuleHandleW(nullptr), kTestExport)) {
        wchar_t test[MAX_PATH];
        const DWORD n = GetEnvironmentVariableW(kTestGameVar, test, MAX_PATH);
        if (n > 0 && n < MAX_PATH) return std::wstring(test, n);
    }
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
    long long mods = 0, modsOf = 0;    // the mod skins made / wanted (the Mod skins folder's entries)
    bool Forge() const { return skins > 0 || gears > 0 || fits > 0 || mods > 0; }  // a forge was made
};
// The [Forge] keys of the state file, as written (UTF-8: a mod skin's name can be in the message).
std::unordered_map<std::string, std::string> ReadKeys(const std::wstring& path) {
    std::unordered_map<std::string, std::string> keys;
    std::string bytes;
    if (!ReadAll(path, bytes)) return keys;
    if (bytes.size() >= 2 && static_cast<unsigned char>(bytes[0]) == 0xFF && static_cast<unsigned char>(bytes[1]) == 0xFE)  // saved as UTF-16
        bytes = modforge::Utf8(std::wstring(reinterpret_cast<const wchar_t*>(bytes.data() + 2), (bytes.size() - 2) / 2));
    else if (bytes.compare(0, 3, "\xEF\xBB\xBF") == 0)
        bytes.erase(0, 3);
    const std::string section = "[" + Narrow(kStateSection) + "]";
    bool in = false;
    for (size_t p = 0; p < bytes.size();) {
        size_t e = bytes.find('\n', p);
        if (e == std::string::npos) e = bytes.size();
        std::string line = bytes.substr(p, e - p);
        p = e + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (!line.empty() && line[0] == '[') {
            in = !_stricmp(line.c_str(), section.c_str());
            continue;
        }
        const size_t eq = line.find('=');
        if (in && eq != std::string::npos && line[0] != ';') keys[line.substr(0, eq)] = line.substr(eq + 1);
    }
    return keys;
}
State ReadState() {
    State s;
    if (GetFileAttributesW(g_statePath.c_str()) == INVALID_FILE_ATTRIBUTES) return s;
    auto k = ReadKeys(g_statePath);
    auto num = [&](const char* key) { return std::strtoll(k[key].c_str(), nullptr, 10); };
    s.fingerprint = k["Fingerprint"];
    s.file = k["File"];
    s.size = std::strtoull(k["Size"].c_str(), nullptr, 10);
    s.time = std::strtoull(k["Time"].c_str(), nullptr, 10);
    s.skins = k["Skins"].empty() ? -1 : num("Skins");
    s.of = num("Of");
    s.gears = num("Gear");
    s.gearsOf = num("GearOf");
    s.fits = num("Fitted");
    s.fitsOf = num("FitOf");
    s.mods = num("ModSkins");
    s.modsOf = num("ModSkinsOf");
    s.made = k["Made"];
    s.error = k["Error"];
    s.message = k["Message"];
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
                 "Skins=%lld\r\nOf=%lld\r\nGear=%lld\r\nGearOf=%lld\r\nFitted=%lld\r\nFitOf=%lld\r\nModSkins=%lld\r\nModSkinsOf=%lld\r\nMade=%s\r\n"
                 "Error=%s\r\nMessage=%s\r\n",
                 s.fingerprint.c_str(), s.file.c_str(), static_cast<unsigned long long>(s.size), static_cast<unsigned long long>(s.time), s.skins, s.of,
                 s.gears, s.gearsOf, s.fits, s.fitsOf, s.mods, s.modsOf, s.made.c_str(), s.error.c_str(), s.message.c_str());
    std::fclose(f);
}
void WriteReport(const std::wstring& path, const std::vector<std::string>& lines) {
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return;
    for (const std::string& l : lines) std::fprintf(f, "%s\r\n", l.c_str());
    std::fclose(f);
}

// ---- The mod skins ----
// The skin names of a skins list (Skins.txt, ModSkins.txt) per hero (1 Alexios, 2 Kassandra), cleaned as skins.cpp
// cleans them.
void ListNames(const std::wstring& path, std::vector<std::string> names[3]) {
    std::string bytes;
    if (!ReadAll(path, bytes)) return;
    unsigned heroes = kAlexiosBit | kKassandraBit;
    for (size_t p = 0; p < bytes.size();) {
        size_t e = bytes.find('\n', p);
        if (e == std::string::npos) e = bytes.size();
        std::string line = bytes.substr(p, e - p);
        p = e + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.empty() || line[0] == ';' || line[0] == '#' || !line.compare(0, 5, "keep ")) continue;
        if (line[0] == '[') {
            const std::string section = line.substr(1, line.find(']') - 1);
            heroes = !_stricmp(section.c_str(), "Alexios") ? kAlexiosBit : !_stricmp(section.c_str(), "Kassandra") ? kKassandraBit : kAlexiosBit | kKassandraBit;
            continue;
        }
        char* end = nullptr;
        const unsigned long long id = std::strtoull(line.c_str(), &end, 16);
        if (!id || !end || *end != ' ') continue;
        std::string name;
        for (const char* c = end + 1; *c; ++c)
            if (static_cast<unsigned char>(*c) >= 32 && *c != '=' && *c != '[' && *c != ']' && *c != ';') name += *c;
        while (!name.empty() && (name.front() == '#' || name.front() == ' ')) name.erase(0, 1);
        if (name.empty()) continue;
        if (heroes & kAlexiosBit) names[1].push_back(name);
        if (heroes & kKassandraBit) names[2].push_back(name);
    }
}
bool Has(const std::vector<std::string>& names, const std::string& name) {
    for (const std::string& n : names)
        if (modforge::SameName(n, name)) return true;
    return false;
}

// What the Mod skins folder holds: the skins to make, and what is left out before making (and why).
struct ModPlan {
    std::deque<modforge::Source> sources;  // (the wants point into it)
    std::vector<dlcforge::ModSkinIn> wants;
    std::vector<dlcforge::ModSkinLeftOut> leftOut;
    std::vector<std::string> renamed;  // names shown with other signs
    std::vector<std::string> log;      // for the report
    std::vector<std::string> inputs;   // for the fingerprint: each entry, its files, their sizes and times
    size_t entries = 0;                // the folder's entries (but files ignored)
};
ModPlan PlanMods(const std::wstring& folder, const std::wstring& skinsList) {
    ModPlan p;
    std::vector<std::string> taken[3];
    ListNames(skinsList, taken);
    taken[1].push_back(kOwnLookName);
    taken[2].push_back(kOwnLookName);
    for (modforge::Source& s : modforge::Scan(folder)) {
        const std::string raw = modforge::Utf8(s.name);
        if (s.ignore) {
            p.log.push_back("  " + raw + ": " + s.why);
            continue;
        }
        ++p.entries;
        std::string in = raw + "|" + s.why;
        for (const modforge::SourceForge& g : s.forges) in += "|" + g.rel + "|" + std::to_string(g.size) + "|" + std::to_string(g.time);
        p.inputs.push_back(in);
        if (!s.why.empty()) {
            p.leftOut.push_back({"", raw, s.why});
            continue;
        }
        std::vector<uint64_t> looks;
        std::string why;
        if (!modforge::HeroLooks(s, looks, why)) {
            p.leftOut.push_back({"", raw, why});
            continue;
        }
        if (looks.empty()) {
            p.leftOut.push_back({"", raw, kWhyNotSkin});
            continue;
        }
        bool signs = false;
        const std::string name = modforge::CleanName(s.name, signs);
        if (name.empty()) {
            p.leftOut.push_back({"", raw, kWhyNoName});
            continue;
        }
        if (name != raw) p.log.push_back("  " + raw + ": shown as \"" + name + "\"" + (signs ? " (a name cannot hold = ; [ or ])" : ""));
        if (signs) p.renamed.push_back(name);
        p.sources.push_back(std::move(s));
        for (uint64_t look : looks) {
            const int h = look == modforge::kAlexiosLook ? 1 : 2;
            const char* hero = h == 1 ? "Alexios" : "Kassandra";
            char b[200];
            if (Has(taken[h], name)) {
                std::snprintf(b, sizeof b, kWhyTaken, hero);
                p.leftOut.push_back({hero, name, b});
            } else if (p.wants.size() >= modforge::kMaxSkins) {
                std::snprintf(b, sizeof b, kWhyTooMany, modforge::kMaxSkins);
                p.leftOut.push_back({hero, name, b});
            } else {
                taken[h].push_back(name);
                p.wants.push_back({&p.sources.back(), look, hero, name});
            }
        }
    }
    return p;
}

// ModSkins.txt: the mod skins made, in the skins list's form (skins.cpp reads it after Skins.txt). None = no file.
bool WriteModList(const std::wstring& path, const std::vector<dlcforge::ModSkinOut>& mods) {
    if (mods.empty()) return DeleteFileW(path.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND;
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return false;
    std::fprintf(f,
                 "; Made by Character Editor: the skins it made from the skin mods in plugins\\CharacterEditor\\Mod skins (made again\r\n"
                 "; whenever they change: edits here are lost). <look file id> <name> per hero; keep: a skin's own shader files.\r\n");
    for (const char* hero : {"Alexios", "Kassandra"}) {
        bool any = false;
        for (const dlcforge::ModSkinOut& m : mods) {
            if (m.hero != hero) continue;
            if (!any) std::fprintf(f, "[%s]\r\n# %s\r\n", hero, kModHeading);
            any = true;
            std::fprintf(f, "%llX %s\r\n", static_cast<unsigned long long>(m.look), m.name.c_str());
        }
    }
    for (const dlcforge::ModSkinOut& m : mods)
        for (const modforge::Keep& k : m.keeps)
            std::fprintf(f, "keep %llX %08X for %llX %s\r\n", static_cast<unsigned long long>(k.id), k.cls, static_cast<unsigned long long>(m.look),
                         k.label.c_str());
    const bool ok = std::fflush(f) == 0;
    std::fclose(f);
    return ok;
}

std::string NameList(const std::vector<std::string>& names) {
    std::string out;
    for (size_t i = 0; i < names.size() && i < kMaxMessageNames; ++i) out += (i ? ", " : "") + names[i];
    if (names.size() > kMaxMessageNames) {
        char b[48];
        std::snprintf(b, sizeof b, kMsgMore, names.size() - kMaxMessageNames);
        out += b;
    }
    return out;
}
void AddSentence(std::string& msg, const char* format, const std::vector<std::string>& names) {
    if (names.empty()) return;
    const std::string list = NameList(names);
    std::vector<char> b(std::strlen(format) + list.size() + 1);
    std::snprintf(b.data(), b.size(), format, list.c_str());
    while (!msg.empty() && msg.back() == ' ') msg.pop_back();
    msg += (msg.empty() ? "" : " ") + std::string(b.data());
}
std::string WithHero(const std::string& name, const std::string& hero) {
    if (hero.empty()) return name;
    std::vector<char> b(name.size() + hero.size() + sizeof kMsgHeroAfter);
    std::snprintf(b.data(), b.size(), kMsgHeroAfter, name.c_str(), hero.c_str());
    return b.data();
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
    size_t mods = 0;
    if (dlcforge::ForgeIds(game + L"\\" + PatchName(n), ids))
        for (uint64_t id : ids)
            if ((dlcforge::OurId(id) || modforge::OurId(id)) && id != dlcforge::kMarkerId) {
                g_shown.insert(id);
                mods += modforge::OurId(id) ? 1 : 0;
            }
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
    LOG("DLC skins: %ls holds %zu copies (%zu gear skins) and %zu files of mod skins", PatchName(n).c_str(), g_shown.size() - mods, gears, mods);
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

    // The mod skins: what the player put into the Mod skins folder (made there for them to find).
    const std::wstring modFolder = plugins + kModFolderName, modListPath = plugins + kModListName;
    CreateDirectoryW(modFolder.c_str(), nullptr);
    ModPlan mods = PlanMods(modFolder, plugins + kSkinsListName);
    if (mods.entries) LOG("DLC skins: %zu mod skin(s) in %ls (%zu left out before making)", mods.wants.size(), modFolder.c_str(), mods.leftOut.size());

    const std::wstring recipePath = plugins + kRecipeName;
    g_recipePath = recipePath;
    std::string recipeBytes;
    const bool haveRecipe = ReadAll(recipePath, recipeBytes);
    State old = ReadState();
    if (!haveRecipe && !mods.entries && old.mods <= 0) {  // (mod skins made before and all gone: their forge goes)
        LOG("DLC skins: no recipe (%ls) and no mod skins: none made", recipePath.c_str());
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
    if (mods.entries) {  // (only then: a PC without mod skins keeps its forge)
        fp.Add(std::string("mod skins ") + kModBuilderVersion);
        std::string skinsBytes;
        ReadAll(plugins + kSkinsListName, skinsBytes);  // (a mod skin may not take one of its names)
        fp.Add(skinsBytes);
        for (const std::string& in : mods.inputs) fp.Add(in);
    }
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

    const std::wstring target = game + L"\\" + PatchName(slot);
    uint64_t size = 0, time = 0;
    const bool have = current && Attributes(target, size, time);
    const bool upToDate = old.fingerprint == fpText && old.error.empty() && old.skins >= 0 &&
                          (!old.Forge() ? chain.ours.empty()
                                        : have && chain.ours.size() == 1 && old.file == Narrow(PatchName(slot)) && old.size == size && old.time == time) &&
                          (old.mods <= 0 || GetFileAttributesW(modListPath.c_str()) != INVALID_FILE_ATTRIBUTES);
    if (upToDate) {
        LOG("DLC skins: up to date (%lld of %lld skins, %lld of %lld gear skins, %lld of %lld meshes fitted, %lld of %lld mod skins; made %s from %zu forges)",
            old.skins, old.of, old.gears, old.gearsOf, old.fits, old.fitsOf, old.mods, old.modsOf, old.made.c_str(), inputs);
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
    if (mods.entries) {
        report.push_back("mod skins folder: " + std::to_string(mods.entries) + " entries, " + std::to_string(mods.wants.size()) + " skin(s) to make");
        for (const std::string& l : mods.log) report.push_back(l);
        for (const dlcforge::ModSkinLeftOut& m : mods.leftOut)
            report.push_back("  left out: " + (m.hero.empty() ? std::string() : m.hero + ": ") + m.name + " (" + m.why + ")");
    }
    if (!haveRecipe) report.push_back("no recipe (" + Narrow(recipePath) + "): no DLC skins");
    if (haveRecipe && !dlcforge::ReadRecipe(recipePath, recipe, recipeError)) {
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
        o.mods = mods.wants.empty() ? nullptr : &mods.wants;
        r = dlcforge::Build(recipe, o);
        if (fitList && !fitting) r.fitsOf = 1;  // (a list that could not be read: "could not be fitted")
        if (r.written && (!r.looks.empty() || !r.gears.empty() || r.fits || !r.mods.empty())) {
            const bool free = GetFileAttributesW(target.c_str()) == INVALID_FILE_ATTRIBUTES;
            if (!free && !IsOurs(target)) {
                r.error = Narrow(PatchName(slot)) + " is another mod's now: left as it is";
            } else if (!MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                char b[160];
                std::snprintf(b, sizeof b, "the new forge could not be put in place (Windows error %lu)", GetLastError());
                r.error = b;
            }
        }
        if (!r.error.empty() || (r.looks.empty() && r.gears.empty() && !r.fits && r.mods.empty())) DeleteFileW(tmp.c_str());
    }
    s.of = static_cast<long long>(recipe.skins.size());
    s.gearsOf = static_cast<long long>(recipe.gears.size());
    s.fitsOf = static_cast<long long>(r.fitsOf);
    s.modsOf = static_cast<long long>(mods.entries);
    for (const std::string& l : r.report) report.push_back(l);
    int now = current;
    if (!r.error.empty()) {
        s.error = r.error;
        s.skins = old.skins;
        s.gears = old.gears;
        s.fits = old.fits;
        s.mods = old.mods;
        s.file = old.file;
        report.push_back("NOT MADE: " + r.error + (current ? "; the forge made before stays" : ""));
        char b[512];
        std::snprintf(b, sizeof b, kMsgFailed, r.error.c_str());
        s.message = b;
    } else {
        // Character Editor's other forges (an old place) go; the one made is the only one.
        for (int n : chain.ours) {
            const std::wstring p = game + L"\\" + PatchName(n);
            if ((n != slot || (r.looks.empty() && r.gears.empty() && !r.fits && r.mods.empty())) && IsOurs(p)) {
                const bool gone = DeleteFileW(p.c_str()) != 0;
                report.push_back((gone ? "removed Character Editor's old " : "could not remove Character Editor's old ") + Narrow(PatchName(n)));
            }
        }
        s.skins = static_cast<long long>(r.looks.size());
        s.gears = static_cast<long long>(r.gears.size());
        s.fits = static_cast<long long>(r.fits);
        s.mods = static_cast<long long>(r.mods.size());
        // The mod skins' list (the names it had: which skins are new).
        std::vector<std::string> before[3];
        ListNames(modListPath, before);
        if (!WriteModList(modListPath, r.mods)) {
            report.push_back("could not write " + Narrow(modListPath) + ": the mod skins are not listed");
            s.mods = 0;
        }
        std::vector<std::string> made, leftOut, renamed;  // (made and renamed: only the skins new in the list)
        for (const dlcforge::ModSkinOut& m : r.mods) {
            if (Has(before[m.hero == "Alexios" ? 1 : 2], m.name)) continue;
            made.push_back(WithHero(m.name, m.hero));
            if (Has(mods.renamed, m.name) && !Has(renamed, m.name)) renamed.push_back(m.name);
        }
        for (const auto* list : {&mods.leftOut, &r.modsLeftOut})
            for (const dlcforge::ModSkinLeftOut& m : *list) leftOut.push_back(WithHero(m.name, m.hero));
        if (!s.Forge()) {
            now = 0;
            report.push_back("no skin could be made and no armour fitted: no forge");
            AddSentence(s.message, kMsgModsLeftOut, leftOut);
        } else {
            now = slot;
            s.file = Narrow(PatchName(slot));
            Attributes(target, s.size, s.time);
            report.push_back("wrote " + s.file + ": " + std::to_string(r.bytes) + " bytes");
            char b[320], f[200] = "";
            const bool changed = s.skins != old.skins || s.gears != old.gears || s.fits != old.fits || s.fitsOf != old.fitsOf;
            if (changed && !s.of && !s.gearsOf)
                b[0] = 0;  // (no recipe: mod skins only)
            else if (changed && s.skins == s.of && s.gears == s.gearsOf)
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
            while (!s.message.empty() && s.message.front() == ' ') s.message.erase(0, 1);
            AddSentence(s.message, kMsgModsMade, s.mods ? made : std::vector<std::string>());
            AddSentence(s.message, kMsgModsLeftOut, leftOut);
            AddSentence(s.message, kMsgModsRenamed, s.mods ? renamed : std::vector<std::string>());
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

bool Shown(unsigned long long look) { return !(dlcforge::OurId(look) || modforge::OurId(look)) || g_shown.count(look) != 0; }

unsigned long long GearOf(int hero, unsigned long long look) {
    if (hero < 1 || hero > 2) return 0;
    const auto it = g_gear[hero].find(look);
    return it == g_gear[hero].end() ? 0 : it->second;
}

std::string TakeMessage() {
    if (g_statePath.empty()) return {};
    State s = ReadState();
    const std::string m = s.message;
    if (!m.empty()) {
        s.message.clear();
        WriteState(s);
    }
    return m;
}

}  // namespace dlcskins
