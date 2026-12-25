// DlcForgeTool.exe: the in-game DLC skins builder (dlcforge.cpp) run outside the game, for the developer: its file
// must be byte for byte the one tools\build_dlc_forge.py writes for the same recipe, slot and stamp. Not shipped.
//
// Usage: DlcForgeTool <DlcSkins.txt> --out <new .forge> --as DataPC_patch_NN.forge --stamp N [--game DIR] [--fit ArmourFit.txt]
//        DlcForgeTool --prepare <game folder> <plugins folder>   (Character Editor's start-up step on a test folder; it writes
//                                                                  there: never give it the real game folder)
#include <windows.h>

#include <cstdio>
#include <cwchar>
#include <string>

#include "dlcforge.h"
#include "dlcskins.h"
#include "log.h"

namespace {
constexpr wchar_t kDefaultGame[] = L"F:\\SteamLibrary\\steamapps\\common\\Assassins Creed Odyssey";

int Usage() {
    std::fwprintf(stderr, L"usage: DlcForgeTool <DlcSkins.txt> --out <new .forge> --as DataPC_patch_NN.forge --stamp N [--game DIR] [--fit ArmourFit.txt]\n");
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
    std::printf("skins shown: %zu of %zu\nmessage: %s\n", shown, recipe.skins.size(), dlcskins::TakeMessage().c_str());
    std::printf("again: %s\n", dlcskins::TakeMessage().empty() ? "no message (given once)" : "THE MESSAGE CAME TWICE");
    return 0;
}

int wmain(int argc, wchar_t** argv) {
    if (argc == 4 && std::wstring(argv[1]) == L"--prepare") return Prepare(argv[2], argv[3]);
    std::wstring recipePath, out, slotName, fitPath, game = kDefaultGame;
    long long stamp = -1;
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        const bool more = i + 1 < argc;
        if (a == L"--out" && more) out = argv[++i];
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
    if (GetFileAttributesW(out.c_str()) != INVALID_FILE_ATTRIBUTES) {
        std::fwprintf(stderr, L"%ls exists; give a new path\n", out.c_str());
        return 2;
    }
    dlcforge::Recipe recipe;
    std::string error;
    if (!dlcforge::ReadRecipe(recipePath, recipe, error)) {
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
    const dlcforge::Result r = dlcforge::Build(recipe, o);
    for (const std::string& line : r.report) std::printf("%s\n", line.c_str());
    if (!r.written) {
        std::printf("not written: %s\n", r.error.c_str());
        return 1;
    }
    std::printf("wrote %ls: %llu bytes, %zu copies, %zu looks; %lu ms\n", out.c_str(), static_cast<unsigned long long>(r.bytes), r.built,
                r.looks.size(), GetTickCount() - t0);
    return 0;
}
