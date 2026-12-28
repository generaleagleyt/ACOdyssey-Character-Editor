// DlcForgeTool.exe: the in-game DLC skins builder (dlcforge.cpp) run outside the game, for the developer: its file
// must be byte for byte the one tools\build_dlc_forge.py writes for the same recipe, slot and stamp. Not shipped.
//
// Usage: DlcForgeTool <DlcSkins.txt | -> --out <new .forge> --as DataPC_patch_NN.forge --stamp N [--game DIR] [--fit ArmourFit.txt]
//                     [--mod-skin NAME=<.forge or folder>]... [--python-ids] [--skins-list FILE]
//        DlcForgeTool --prepare <game folder> <plugins folder>   (Character Editor's start-up step on a test folder; it writes
//                                                                  there: never give it the real game folder)
// "-" = no recipe (mod skins only). --mod-skin: a mod skin (modforge.h), one per hero look in it; --python-ids: their ids
// and names as make_skins_forge.py --on-demand --skin NAME=... gives them (to compare the files byte for byte);
// --skins-list: the skins made, as that script's --skins-list writes it.
#include <windows.h>

#include <cstdio>
#include <cwchar>
#include <deque>
#include <string>
#include <vector>

#include "dlcforge.h"
#include "dlcskins.h"
#include "log.h"

namespace {
constexpr wchar_t kDefaultGame[] = L"F:\\SteamLibrary\\steamapps\\common\\Assassins Creed Odyssey";

int Usage() {
    std::fwprintf(stderr, L"usage: DlcForgeTool <DlcSkins.txt | -> --out <new .forge> --as DataPC_patch_NN.forge --stamp N [--game DIR] [--fit ArmourFit.txt]\n"
                          L"                    [--mod-skin NAME=<.forge or folder>]... [--python-ids] [--skins-list FILE]\n");
    return 2;
}
}  // namespace

// Character Editor's start-up step, then what the skins list would show and the message the player would get.
int Prepare(const std::wstring& game, std::wstring plugins) {
    if (!plugins.empty() && plugins.back() != L'\\') plugins += L'\\';
    const std::wstring logPath = plugins + L"DlcForgeTool.log";
    DeleteFileW(logPath.c_str());
    dlcskins::PrepareIn(game, plugins, "test");
    logx::Commit(logPath);
    LOG("--- end");
    dlcforge::Recipe recipe;
    std::string error;
    size_t shown = 0;
    if (dlcforge::ReadRecipe(plugins + L"CharacterEditor\\DlcSkins.txt", recipe, error))
        for (const dlcforge::RecipeSkin& s : recipe.skins) shown += dlcskins::Shown(s.look) ? 1 : 0;
    std::printf("skins shown: %zu of %zu\n", shown, recipe.skins.size());
    // The mod skins listed (ModSkins.txt): each with whether its look is in the forge.
    if (FILE* f = _wfopen((plugins + L"CharacterEditor\\ModSkins.txt").c_str(), L"rb")) {
        char line[512];
        std::string hero;
        while (std::fgets(line, sizeof line, f)) {
            std::string l(line);
            while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
            if (l.empty() || l[0] == ';' || l[0] == '#') continue;
            if (l[0] == '[') {
                hero = l.substr(1, l.find(']') - 1);
                continue;
            }
            unsigned long long id = 0;
            int at = 0;
            if (!l.compare(0, 5, "keep ")) {
                std::printf("mod skin keeps: %s\n", l.c_str() + 5);
            } else if (std::sscanf(l.c_str(), "%llx %n", &id, &at) >= 1 && at) {
                std::printf("mod skin: %s: %s (look %llX, %s)\n", hero.c_str(), l.c_str() + at, id, dlcskins::Shown(id) ? "in the forge" : "NOT IN THE FORGE");
            }
        }
        std::fclose(f);
    } else {
        std::printf("mod skins: none listed\n");
    }
    std::printf("message: %s\n", dlcskins::TakeMessage().c_str());
    std::printf("again: %s\n", dlcskins::TakeMessage().empty() ? "no message (given once)" : "THE MESSAGE CAME TWICE");
    return 0;
}

int wmain(int argc, wchar_t** argv) {
    if (argc == 4 && std::wstring(argv[1]) == L"--prepare") return Prepare(argv[2], argv[3]);
    std::wstring recipePath, out, slotName, fitPath, listPath, game = kDefaultGame;
    long long stamp = -1;
    bool pythonIds = false;
    std::deque<modforge::Source> sources;
    std::vector<dlcforge::ModSkinIn> mods;
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        const bool more = i + 1 < argc;
        if (a == L"--mod-skin" && more) {
            const std::wstring v = argv[++i];
            const size_t eq = v.find(L'=');
            modforge::Source src;
            if (eq == 0 || eq == std::wstring::npos || !modforge::SourceAt(v.substr(eq + 1), src) || !src.why.empty()) {
                std::fwprintf(stderr, L"--mod-skin %ls: give NAME=<a .forge file or a folder with .forge files>%hs%hs\n", v.c_str(),
                              src.why.empty() ? "" : ": ", src.why.c_str());
                return 2;
            }
            std::vector<uint64_t> looks;
            std::string why;
            if (!modforge::HeroLooks(src, looks, why) || looks.empty()) {
                std::fwprintf(stderr, L"--mod-skin %ls: %hs\n", v.c_str(), why.empty() ? "no hero look in it" : why.c_str());
                return 2;
            }
            sources.push_back(std::move(src));
            for (uint64_t l : looks)
                mods.push_back({&sources.back(), l, l == modforge::kAlexiosLook ? "Alexios" : "Kassandra", modforge::Utf8(v.substr(0, eq))});
        } else if (a == L"--python-ids") pythonIds = true;
        else if (a == L"--skins-list" && more) listPath = argv[++i];
        else if (a == L"--out" && more) out = argv[++i];
        else if (a == L"--as" && more) slotName = argv[++i];
        else if (a == L"--stamp" && more) stamp = _wtoi64(argv[++i]);
        else if (a == L"--game" && more) game = argv[++i];
        else if (a == L"--fit" && more) fitPath = argv[++i];
        else if (recipePath.empty() && a.rfind(L"--", 0) != 0) recipePath = a;
        else return Usage();
    }
    // --as DataPC_patch_NN.forge -> NN
    constexpr wchar_t kSlotPrefix[] = L"DataPC_patch_";
    const size_t prefix = std::wcslen(kSlotPrefix);
    const int slot = _wcsnicmp(slotName.c_str(), kSlotPrefix, prefix) == 0 ? _wtoi(slotName.c_str() + prefix) : 0;
    if (recipePath.empty() || out.empty() || stamp < 0 || stamp > 0xFFFFFFFFll || slot < 2) return Usage();
    for (const std::wstring& p : {out, listPath})
        if (!p.empty() && GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) {
            std::fwprintf(stderr, L"%ls exists; give a new path\n", p.c_str());
            return 2;
        }
    dlcforge::Recipe recipe;
    std::string error;
    if (recipePath != L"-" && !dlcforge::ReadRecipe(recipePath, recipe, error)) {
        std::fprintf(stderr, "recipe: %s\n", error.c_str());
        return 2;
    }
    dlcforge::FitList fit;
    if (!fitPath.empty() && !dlcforge::ReadFitList(fitPath, fit, error)) {
        std::fprintf(stderr, "fit list: %s\n", error.c_str());
        return 2;
    }
    const DWORD t0 = GetTickCount();
    dlcforge::Options o;
    o.fit = fitPath.empty() ? nullptr : &fit;
    o.game = game;
    o.slot = slot;
    o.out = out;
    o.stamp = static_cast<uint32_t>(stamp);
    o.mods = mods.empty() ? nullptr : &mods;
    o.pythonIds = pythonIds;
    const dlcforge::Result r = dlcforge::Build(recipe, o);
    for (const std::string& line : r.report) std::printf("%s\n", line.c_str());
    if (!r.written) {
        std::printf("not written: %s\n", r.error.c_str());
        return 1;
    }
    std::printf("wrote %ls: %llu bytes, %zu copies, %zu looks, %zu of %zu mod skins; %lu ms\n", out.c_str(), static_cast<unsigned long long>(r.bytes),
                r.built, r.looks.size(), r.mods.size(), mods.size(), GetTickCount() - t0);
    if (!listPath.empty()) {  // make_skins_forge.py's --skins-list
        FILE* f = _wfopen(listPath.c_str(), L"wb");
        if (!f) {
            std::fwprintf(stderr, L"%ls could not be written\n", listPath.c_str());
            return 1;
        }
        std::fprintf(f, "; The skins in Hero Switch's skin forge: <look file id> <name>, one per line.\r\n");
        size_t keeps = 0;
        for (const dlcforge::ModSkinOut& m : r.mods) {
            std::fprintf(f, "%llX %s\r\n", static_cast<unsigned long long>(m.look), m.name.c_str());
            keeps += m.keeps.size();
        }
        if (keeps) std::fprintf(f, "; A skin's own shader: keep <file id> <class> for <look file id> <label> (loaded with it, never let go).\r\n");
        for (const dlcforge::ModSkinOut& m : r.mods)
            for (const modforge::Keep& k : m.keeps)
                std::fprintf(f, "keep %llX %08X for %llX %s\r\n", static_cast<unsigned long long>(k.id), k.cls, static_cast<unsigned long long>(m.look),
                             k.label.c_str());
        std::fclose(f);
    }
    return r.modsLeftOut.empty() ? 0 : 1;
}
