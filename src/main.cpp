// Character Editor for Assassin's Creed Odyssey (Steam 1.5.6) - ASI plugin entry point.
// Switches between Alexios and Kassandra in the game, on the spot, keeping the player's progress: a hotkey or the
// ACO Mod Menu's "Switch hero now" button. Each hero can wear a skin (another look), chosen in the ACO Mod Menu.
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "imgui.h"

#include "gameevents.h"
#include "gamestates.h"
#include "heroes.h"
#include "log.h"
#include "overlay.h"
#include "settings.h"
#include "skins.h"
#include "crashnote.h"
#include "dlcskins.h"
#include "editor.h"
#include "clothes.h"
#include "custom.h"
#include "colours.h"
#include "persave.h"
#include "eagle.h"
#include "lookcam.h"
#include "bodysettings.h"
#include "bodyshape.h"
#include "startup.h"

#define CHARACTEREDITOR_VERSION "1.1.0"

namespace {

// ---- Tuning: when a switch may happen ----
constexpr ULONGLONG kQuietAfterLoadingMs = 15000;  // no switch until this long after a loading screen started...
constexpr ULONGLONG kQuietAfterControlMs = 5000;   // ...nor this long after the player got control back...
constexpr ULONGLONG kQuietAfterGapMs = 5000;       // ...nor this long after the game last stopped drawing
// Skins, custom heroes and the Look and Clothes pages after a loading screen wait less than a switch (the 5 s above were
// a switch's precaution, never needed by a look): the saved look showed ~5 s after control came back (user, 2026-12-23).
constexpr ULONGLONG kLooksAfterControlMs = 1000;   // looks: this long after the player got control back...
constexpr ULONGLONG kLooksAfterGapMs = 1000;       // ...and after the game last stopped drawing (the 15 s after a loading
                                                   // screen started only when its "control back" wasn't seen)
constexpr ULONGLONG kFrameGapMs = 1000;            // a frame this late = the game had stopped drawing (loading)
constexpr ULONGLONG kCooldownMs = 5000;            // between two switches (a skin change counts as one)
constexpr ULONGLONG kSkinSettleMs = 3000;          // nothing is put on sooner than this after a hero switch
constexpr ULONGLONG kSkinAfterRebuildMs = 1000;    // ...a skin no sooner than this after our last rebuild (the game reports one
constexpr ULONGLONG kQuickAfterRebuildMs = 300;    // done after ~0.03 s, and none starts before that); the Look and Clothes pages
constexpr ULONGLONG kQueuedSettleMs = 1000;        // a switch asked for over a game menu waits this long once back in the game
constexpr int kMaxMenusOpen = 8;                   // game menus counted at most (a missed close can't pile up)

// ---- Tuning: the message on screen ----
constexpr float kMessageTop = 0.10f;   // from the top, as a fraction of the screen height
constexpr float kMessageSize = 24.0f;  // text size, pixels at 1080 lines (scaled with the screen)
constexpr float kPadX = 18.0f, kPadY = 9.0f;
constexpr float kRounding = 6.0f;
constexpr ImU32 kBack = IM_COL32(0, 0, 0, 150);
constexpr ImU32 kText = IM_COL32(235, 225, 200, 255);
constexpr float kFadeSeconds = 0.4f;   // fading out at the end

// ---- Messages (on screen, and beside the Mod Menu's button) ----
constexpr char kMsgNowPlaying[] = "Now playing as %s";
// A skin whose rebuild the game did not live through last time is taken off at start (skins::CrashedLastTime()).
constexpr char kMsgSkinCrashed[] = "The game closed while %s was putting on the skin \"%s\" last time: %s wears %s own look again.";
constexpr const char* kHeroPronoun[3] = {"their", "his", "her"};
constexpr char kMsgQueued[] = "You will switch to %s when you are back in the game.";
constexpr char kMsgAlreadyQueued[] = "Already asked: you will switch to %s when you are back in the game.";
constexpr char kMsgLoading[] = "Not right after a loading screen: try again in %d s.";
constexpr char kMsgCooldown[] = "Wait a moment between switches.";
constexpr char kMsgConversation[] = "Not during a conversation.";
constexpr char kMsgGameMenu[] = "Close the game's menu first.";
constexpr char kMsgNoHero[] = "Load a save first.";
constexpr char kMsgOff[] = "Character Editor is off: this version of the game is not supported (see plugins\\CharacterEditor.log).";
constexpr char kMsgUnknown[] = "Can't switch here: the hero data is not as expected (see plugins\\CharacterEditor.log).";
constexpr char kMsgNotLoaded[] = "%s is not ready yet: try again in a moment.";
constexpr char kMsgFailed[] = "The switch failed (see plugins\\CharacterEditor.log). Quit without saving.";
constexpr char kMsgNotApplied[] = "The game did not change the hero (see plugins\\CharacterEditor.log).";

// ---- The Mod Menu's button (data\ModMenu\Character Editor.ini) ----
constexpr char kButtonSection[] = "General";
constexpr char kSwitchButton[] = "SwitchNow";

// The game events the mod listens to (index = kind).
enum Kind : int {
    LoadingStarted,
    ControlBack,
    MenuEnter,
    MenuExit,
    MainMenuEntered,
    MainMenuExited,
    ReturnToTitle,
    EscPageOpened,
    EscPageClosed,
    SwapComplete,
    kKindCount
};
const gameevents::Watch kEvents[kKindCount] = {
    {"StartLoadingEvent", "SurvivalTest_LoadStartCtor"},
    {"WorldTransitionEndEvent", "SurvivalTest_WorldTransitionEndCtor"},  // the player has control after a loading screen
    {"OnEnterMenuEvent", "SurvivalTest_MenuEnterCtor"},
    {"OnExitMenuEvent", "SurvivalTest_MenuExitCtor"},
    {"OnEnteredMainMenuEvent", "SurvivalTest_MainMenuEnteredCtor"},
    {"OnExitedMainMenuEvent", "SurvivalTest_MainMenuExitedCtor"},
    {"ReturnToTitleScreenEvent", "SurvivalTest_ReturnToTitleCtor"},
    {"BladePage", "SurvivalTest_EscPageCtor", false, "Esc menu opened"},
    {"BladePage", "SurvivalTest_EscPageDtor", true, "Esc menu closed"},
    {"PlayerVisualSwapCompleteEvent", "SurvivalTest_SwapCompleteCtor", false, "the game finished rebuilding the player"},
};
bool g_watched[kKindCount] = {};  // which events are watched (the loading screen's end decides g_loading)

std::wstring g_ini;
std::wstring g_skinsList;  // plugins\CharacterEditor\Skins.txt: the skins Character Editor's skin forge holds
Settings g_cfg;
std::atomic<bool> g_reload{false};  // the Mod Menu changed something
using TestKeyFn = int (*)(int);
TestKeyFn g_testKey = nullptr;  // the stand-in game's keyboard

// The game's situation (render thread).
int g_menusOpen = 0, g_escPages = 0;
bool g_loading = false;
bool g_inWorld = false;  // a loading screen handed control to the player (not the title screen)
ULONGLONG g_loadingSince = 0, g_controlBackAt = 0;
ULONGLONG g_lastFrame = 0, g_drawingSince = 0;
ULONGLONG g_lastSwitch = 0;   // the last hero switch or rebuild of ours
ULONGLONG g_lastRebuild = 0;  // the last rebuild of ours (a skin, the Look and Clothes pages): the waits after one are shorter
bool g_queued = false;  // "Switch hero now" over a game menu: switch once back in the game
ULONGLONG g_queueClearSince = 0;
heroes::Hero g_seenHero = heroes::Hero::None;
ULONGLONG g_skinsLoggedFor = ~0ull;  // the loading screen after which the skins' state was logged

std::string g_message;  // on screen
std::string g_startMessage;  // shown once the player has control (kMsgSkinCrashed)
float g_messageLeft = 0;

std::string Format(const char* fmt, const char* arg) {
    char buf[256];
    std::snprintf(buf, sizeof buf, fmt, arg);
    return buf;
}

std::string Format(const char* fmt, int arg) {
    char buf[256];
    std::snprintf(buf, sizeof buf, fmt, arg);
    return buf;
}

void Show(const std::string& msg) {
    if (!g_cfg.showMessages || msg.empty()) return;
    g_message = msg;
    g_messageLeft = g_cfg.messageSeconds;
}

bool GameMenuOpen() { return g_menusOpen > 0 || g_escPages > 0; }

void TrackGame() {
    for (const gameevents::Event& e : gameevents::Poll()) {
        switch (e.kind) {
            case MainMenuEntered:
            case MenuEnter: g_menusOpen = std::min(g_menusOpen + 1, kMaxMenusOpen); break;
            case MainMenuExited:
            case MenuExit: g_menusOpen = std::max(g_menusOpen - 1, 0); break;
            case EscPageOpened: g_escPages = std::min(g_escPages + 1, kMaxMenusOpen); break;
            case EscPageClosed: g_escPages = std::max(g_escPages - 1, 0); break;
            case LoadingStarted:  // no menu survives a loading screen
                g_menusOpen = g_escPages = 0;
                g_loading = g_watched[ControlBack];
                if (g_watched[ControlBack]) crashnote::WatchLoading("a loading screen");
                g_loadingSince = e.tick;
                if (g_queued) LOG("switch: the switch asked for in a menu is dropped (a loading screen started)");
                g_queued = false;
                break;
            case ControlBack:
                g_loading = false;
                g_inWorld = true;
                g_controlBackAt = e.tick;
                crashnote::LoadingDone();
                break;
            case SwapComplete: skins::SwapFinished(); break;
            case ReturnToTitle:
                g_menusOpen = g_escPages = 0;
                g_loading = false;
                g_inWorld = false;
                g_queued = false;
                if (g_watched[ControlBack]) crashnote::WatchLoading("the title screen and the next loading screen");
                break;
            default: break;
        }
        LOG("game: %s (by exe+0x%llX): %d menu(s), %d Esc page(s) open", gameevents::Name(e.kind),
            static_cast<unsigned long long>(e.caller), g_menusOpen, g_escPages);
    }
}

// Why a switch can't happen now ("" = it can). Each refusal is logged.
std::string NotNow() {
    if (!heroes::Available()) return kMsgOff;
    const ULONGLONG now = GetTickCount64();
    const uintptr_t ch = heroes::Character();
    if (!ch || heroes::InUse() == heroes::Hero::None) {
        LOG("switch: refused: no hero right now (character %p)", reinterpret_cast<void*>(ch));
        return kMsgNoHero;
    }
    ULONGLONG wait = 0;  // ms until loading no longer stops it
    if (g_loadingSince && now - g_loadingSince < kQuietAfterLoadingMs) wait = std::max(wait, kQuietAfterLoadingMs - (now - g_loadingSince));
    if (g_controlBackAt && now - g_controlBackAt < kQuietAfterControlMs) wait = std::max(wait, kQuietAfterControlMs - (now - g_controlBackAt));
    if (now - g_drawingSince < kQuietAfterGapMs) wait = std::max(wait, kQuietAfterGapMs - (now - g_drawingSince));
    if (g_loading || wait) {
        char since[160] = "";  // what the log says about the last loading screen
        if (g_loadingSince) std::snprintf(since, sizeof since, "; a loading screen started %.1f s ago", (now - g_loadingSince) / 1000.0);
        if (g_controlBackAt)
            std::snprintf(since + strlen(since), sizeof since - strlen(since), ", control came back %.1f s ago", (now - g_controlBackAt) / 1000.0);
        LOG("switch: refused: %s (the game has been drawing for %.1f s%s)", g_loading ? "a loading screen is on" : "too soon after loading",
            (now - g_drawingSince) / 1000.0, since);
        return Format(kMsgLoading, static_cast<int>((std::max(wait, kQuietAfterControlMs) + 999) / 1000));
    }
    if (GameMenuOpen()) {
        LOG("switch: refused: a game menu is open (%d menu(s), %d Esc page(s))", g_menusOpen, g_escPages);
        return kMsgGameMenu;
    }
    if (g_lastSwitch && now - g_lastSwitch < kCooldownMs) {
        LOG("switch: refused: the last switch was %.1f s ago", (now - g_lastSwitch) / 1000.0);
        return kMsgCooldown;
    }
    if (gamestates::InDialogue(ch) == 1) {
        LOG("switch: refused: the player is in a conversation");
        return kMsgConversation;
    }
    return "";
}

// Switches now if nothing stops it. Returns the message for the player; ok = switched.
std::string TrySwitch(const char* why, bool& ok) {
    ok = false;
    LOG("switch: asked for (%s)", why);
    if (std::string no = NotNow(); !no.empty()) return no;
    crashnote::Arm("a hero switch");
    if (const heroes::Hero from = heroes::InUse(); from != heroes::Hero::None)  // the other hero's clothes, shown by the switch's rebuild
        clothes::BeforeSwitch(from == heroes::Hero::Alexios ? heroes::Hero::Kassandra : heroes::Hero::Alexios);
    const heroes::Result r = heroes::Switch();
    switch (r.outcome) {
        case heroes::Outcome::Switched:
            ok = true;
            g_lastSwitch = GetTickCount64();
            skins::Rebuilt();
            g_seenHero = r.to;
            return Format(kMsgNowPlaying, heroes::Name(r.to));
        case heroes::Outcome::Off: return kMsgOff;
        case heroes::Outcome::NoData: return kMsgNoHero;
        case heroes::Outcome::NotLoaded: return Format(kMsgNotLoaded, heroes::Name(r.to));
        case heroes::Outcome::NotApplied:
            g_lastSwitch = GetTickCount64();
            return kMsgNotApplied;
        case heroes::Outcome::Failed:
            g_lastSwitch = GetTickCount64();
            return kMsgFailed;
        default: return kMsgUnknown;
    }
}

// A rebuild of ours: a hero switch waits as after another switch, our next rebuild less.
void RebuiltNow() { g_lastSwitch = g_lastRebuild = GetTickCount64(); }

// May the hero be changed now, `afterRebuildMs` after our last rebuild? The same situations as a switch (shorter waits after
// a loading screen: kLooksAfter...), without the
// messages and the log lines.
bool ChangesAllowed(ULONGLONG afterRebuildMs) {
    const ULONGLONG now = GetTickCount64();
    const uintptr_t ch = heroes::Character();
    if (!g_inWorld || !ch || heroes::InUse() == heroes::Hero::None || g_loading || GameMenuOpen() || g_queued) return false;
    const bool controlSeen = g_controlBackAt && g_controlBackAt >= g_loadingSince;  // this loading screen's end
    if (g_loadingSince && !controlSeen && now - g_loadingSince < kQuietAfterLoadingMs) return false;
    if (g_controlBackAt && now - g_controlBackAt < kLooksAfterControlMs) return false;
    if (now - g_drawingSince < kLooksAfterGapMs) return false;
    if (g_lastSwitch && now - g_lastSwitch < (g_lastSwitch == g_lastRebuild ? afterRebuildMs : kSkinSettleMs)) return false;
    return gamestates::InDialogue(ch) != 1;
}

// Each hero's list (index = heroes::Hero), in list order: the skins' names and the headings ("# <text>") before them; a
// heading with none of the hero's skins under it is left out, and so is one that only repeats the hero's last heading
// (the [Both] section's "Mod skins" after a hero's own).
struct HeroSkinNames {
    std::vector<std::string> names[3];
};
HeroSkinNames SkinNames() {
    HeroSkinNames out;
    const std::vector<skins::Skin>& list = skins::List();
    const std::vector<skins::Heading>& heads = skins::Headings();
    std::string pending[3];  // a heading waiting for the hero's next skin
    std::string shown[3];    // the hero's last heading in the list
    size_t k = 0;
    for (size_t i = 0; i < list.size(); ++i) {
        for (; k < heads.size() && heads[k].before == i; ++k)
            for (int h = 1; h <= 2; ++h)
                if (heads[k].heroes >> h & 1) pending[h] = "# " + heads[k].text;
        for (int h = 1; h <= 2; ++h) {
            if (!(list[i].heroes >> h & 1)) continue;
            if (!pending[h].empty() && pending[h] != shown[h]) {
                out.names[h].push_back(pending[h]);
                shown[h] = pending[h];
            }
            pending[h].clear();
            out.names[h].push_back(skins::HasGear(i, static_cast<heroes::Hero>(h)) ? list[i].name : list[i].name + settings::kNoGearMark);
        }
    }
    return out;
}

// The settings, read again: the Mod Menu changed one (the numbers decide), or a loaded save's choices were put back
// (fromSave: the skins' names decide, as at a start: the lists may have changed since that save).
void Reload(bool fromSave = false) {
    g_cfg = settings::Load(g_ini);
    settings::SyncSkins(g_ini, SkinNames().names, fromSave, g_cfg);
    persave::SetOn(g_cfg.savesKeepChoices);
    LOG("settings: %s: switch key %s, messages %s, skins: Alexios %d%s, Kassandra %d%s", fromSave ? "from the loaded save" : "changed in the Mod Menu",
        settings::KeyName(g_cfg.switchKey).c_str(), g_cfg.showMessages ? "on" : "off", g_cfg.skin[1], g_cfg.gear[1] ? " (with gear)" : "", g_cfg.skin[2], g_cfg.gear[2] ? " (with gear)" : "");
    skins::SetGear(heroes::Hero::Alexios, g_cfg.gear[1]);
    skins::SetGear(heroes::Hero::Kassandra, g_cfg.gear[2]);
    skins::Choose(heroes::Hero::Alexios, g_cfg.skin[1], true);
    skins::Choose(heroes::Hero::Kassandra, g_cfg.skin[2], true);
    custom::Set(g_cfg.custom[1], g_cfg.custom[2]);
    clothes::Sync(g_ini, g_cfg.showNsfwDresses, fromSave, g_cfg.alexiosDress, g_cfg.kassandraDress);
    clothes::Set(g_cfg.alexiosDress, g_cfg.kassandraDress);
    colours::Set(g_cfg.colours);
    eagle::Set(g_cfg.eagleLands);
    lookcam::Set(g_cfg.lookCloseUp);
    bodyshape::Reload();
    if (fromSave) editor::FromSave();
    else if (const std::string msg = editor::FromMenu(); !msg.empty()) Show(msg);  // the Look page
}

bool Pressed(int vk, bool focused) {
    static bool was[256] = {};
    if (vk <= 0 || vk > 255) return false;
    const bool down = g_testKey ? g_testKey(vk) != 0 : focused && (GetAsyncKeyState(vk) & 0x8000) != 0;
    const bool edge = down && !was[vk];
    was[vk] = down;
    return edge;
}

void DrawMessage(float dt, HWND hwnd) {
    if (g_messageLeft <= 0) return;
    g_messageLeft -= dt;
    RECT rc{};
    GetClientRect(hwnd, &rc);
    const float W = static_cast<float>(rc.right), H = static_cast<float>(rc.bottom);
    const float scale = H / 1080.0f;
    const float alpha = g_messageLeft < kFadeSeconds ? std::max(g_messageLeft, 0.0f) / kFadeSeconds : 1.0f;
    ImFont* font = ImGui::GetFont();
    const float size = kMessageSize * scale;
    const ImVec2 a = font->CalcTextSizeA(size, FLT_MAX, 0.0f, g_message.c_str());
    const float w = a.x + 2 * kPadX * scale, h = a.y + 2 * kPadY * scale;
    const float x = (W - w) / 2, y = H * kMessageTop;
    auto fade = [&](ImU32 c) { return (c & 0x00FFFFFF) | (static_cast<ImU32>(((c >> 24) & 0xFF) * alpha) << 24); };
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), fade(kBack), kRounding * scale);
    dl->AddText(font, size, ImVec2((W - a.x) / 2, y + kPadY * scale), fade(kText), g_message.c_str());
}

void Frame(float dt, HWND hwnd) {
    const ULONGLONG now = GetTickCount64();
    if (!g_lastFrame || now - g_lastFrame > kFrameGapMs) g_drawingSince = now;
    g_lastFrame = now;
    TrackGame();
    if (persave::Frame()) Reload(true);
    if (g_reload.exchange(false)) Reload();
    eagle::Frame();
    // The hero in use, to the log when it changes (a save loaded as the other hero...).
    if (const heroes::Hero h = heroes::InUse(); h != g_seenHero) {
        if (h != heroes::Hero::None) LOG("heroes: hero in use: %s", heroes::Name(h));
        g_seenHero = h;
    }
    const bool menuOpen = ModMenu_IsOpenNow() != 0;
    const bool focused = GetForegroundWindow() == hwnd;
    if (Pressed(g_cfg.switchKey, focused) && !menuOpen) {
        bool ok = false;
        Show(TrySwitch("the switch key", ok));
    }
    // A switch asked for over a game menu: once the menus are closed (and a moment after).
    if (g_queued) {
        if (menuOpen || GameMenuOpen()) g_queueClearSince = 0;
        else if (!g_queueClearSince) g_queueClearSince = now;
        else if (now - g_queueClearSince >= kQueuedSettleMs) {
            g_queued = false;
            bool ok = false;
            Show(TrySwitch("the Mod Menu's button, back in the game", ok));
        }
    }
    // Each hero's chosen skin, put on when nothing stops it (also again after a loading screen if the game reset it).
    const bool pagesNow = ChangesAllowed(kQuickAfterRebuildMs);
    const bool skinsNow = pagesNow && ChangesAllowed(kSkinAfterRebuildMs);
    if (pagesNow && g_skinsLoggedFor != g_loadingSince) {
        g_skinsLoggedFor = g_loadingSince;
        skins::LogState("after the loading screen");
        editor::LogState("after the loading screen");
        custom::LogState("after the loading screen");
        skins::AfterLoadingScreen();
        custom::AfterLoadingScreen();
        clothes::AfterLoadingScreen();
        colours::AfterLoadingScreen();
    }
    bool rebuilt = false;
    // The custom heroes' links first (custom.h): a skin taken off then shows the custom look in the same rebuild.
    const std::string customMsg = custom::Frame(skinsNow, rebuilt);
    if (rebuilt) RebuiltNow();
    if (!customMsg.empty()) Show(customMsg);
    bool skinRebuilt = false;
    const std::string skinMsg = skins::Frame(skinsNow && !rebuilt, skinRebuilt);
    if (skinRebuilt) RebuiltNow();
    rebuilt = rebuilt || skinRebuilt;
    if (!skinMsg.empty()) Show(skinMsg);
    bool lookRebuilt = false;  // the Look page's changes, on the skin worn
    const std::string lookMsg = editor::Frame(pagesNow && !rebuilt, lookRebuilt);
    if (lookRebuilt) RebuiltNow();
    if (!lookMsg.empty()) Show(lookMsg);
    bool dressRebuilt = false;  // the dress settings ([Clothes] KassandraDress, AlexiosDress), on the hero in use
    const std::string dressMsg = clothes::Frame(pagesNow && !rebuilt && !lookRebuilt, dressRebuilt);
    if (dressRebuilt) RebuiltNow();
    if (!dressMsg.empty()) Show(dressMsg);
    bool coloursRebuilt = false;  // the gear colours ([Clothes] ShirtColour...), on the hero in use
    const std::string coloursMsg = colours::Frame(pagesNow && !rebuilt && !lookRebuilt && !dressRebuilt, coloursRebuilt);
    if (coloursRebuilt) RebuiltNow();
    if (!coloursMsg.empty()) Show(coloursMsg);
    if (g_inWorld && !g_loading && !g_startMessage.empty()) {  // once the player has control
        LOG("message: %s", g_startMessage.c_str());
        Show(g_startMessage);
        g_startMessage.clear();
    }
    // The Look page's close-up camera (lookcam.h).
    lookcam::Frame(g_inWorld && !g_loading && heroes::InUse() != heroes::Hero::None, g_loadingSince);
    // The body shape sliders and bounce (bodyshape.h).
    bodyshape::Frame(g_inWorld && !g_loading);
    DrawMessage(dt, hwnd);
}

DWORD WINAPI InitThread(LPVOID) {
    const std::wstring dir = startup::PluginDir();
    LOG("Character Editor " CHARACTEREDITOR_VERSION " starting");
    // The DLC skins forge is made before the game opens its files. The ASI loader calls InitializeASI right after
    // loading the plugin, on the game's main thread before the game's own start; this thread starts at the same moment.
    // Whichever comes first makes it and the other waits for it, so the game's main thread is held until it is ready
    // (and with a loader that never calls InitializeASI, it is made here, as early as can be).
    dlcskins::Prepare(CHARACTEREDITOR_VERSION, "the start-up thread");
    const HWND gameWindow = startup::WaitForGameWindow();
    if (!gameWindow) return 0;  // launcher copy: exits without ever writing the log
    logx::Commit(dir + L"CharacterEditor.log");
    LOG("game window found (%p)", gameWindow);
    g_ini = dir + L"CharacterEditor.ini";
    g_skinsList = dir + L"CharacterEditor\\Skins.txt";
    g_cfg = settings::Load(g_ini);
    colours::WriteLists(g_ini);
    clothes::WriteLists(g_ini, g_cfg.showNsfwDresses);
    clothes::Sync(g_ini, g_cfg.showNsfwDresses, true, g_cfg.alexiosDress, g_cfg.kassandraDress);
    clothes::Set(g_cfg.alexiosDress, g_cfg.kassandraDress);
    colours::Set(g_cfg.colours);
    eagle::Set(g_cfg.eagleLands);
    lookcam::Set(g_cfg.lookCloseUp);
    bodyshape::Init(g_ini);
    LOG("settings: switch key %s, messages %s (%.1f s)", settings::KeyName(g_cfg.switchKey).c_str(), g_cfg.showMessages ? "on" : "off",
        g_cfg.messageSeconds);
    g_testKey = reinterpret_cast<TestKeyFn>(GetProcAddress(GetModuleHandleW(nullptr), "SurvivalTest_KeyDown"));
    Sleep(2000);  // let the game finish creating its renderer

    startup::HookSetupLock hookLock;
    if (!heroes::Install()) LOG("Character Editor is off; the key and the Mod Menu's button only say so");
    if (!skins::Install(g_skinsList, dir + L"CharacterEditor\\ModSkins.txt")) LOG("skins are off: every hero keeps their own look");
    editor::Install(dir + L"CharacterEditor\\Look.txt", g_ini);
    if (!bodyshape::Install()) LOG("the body shape sliders and bounce are off");
    eagle::Install();
    persave::Install(g_ini, dir + L"CharacterEditor\\Saves\\", g_cfg.savesKeepChoices);
    settings::SyncSkins(g_ini, SkinNames().names, true, g_cfg);
    skins::SetGear(heroes::Hero::Alexios, g_cfg.gear[1]);  // before LookOf: the crash note names the look worn
    skins::SetGear(heroes::Hero::Kassandra, g_cfg.gear[2]);
    if (const skins::LastCrash& crash = skins::CrashedLastTime(); crash.hero) {  // never the same crash at every start
        const heroes::Hero who = static_cast<heroes::Hero>(crash.hero);
        if (g_cfg.skin[crash.hero] && skins::LookOf(who, g_cfg.skin[crash.hero]) == crash.look) {
            g_cfg.skin[crash.hero] = 0;
            settings::SetSkin(g_ini, crash.hero, 0, "");
            LOG("settings: %s wears %s own look again (the game closed while putting on %s last time)", heroes::Name(who),
                kHeroPronoun[crash.hero], crash.name.c_str());
            char buf[256];
            std::snprintf(buf, sizeof buf, kMsgSkinCrashed, heroes::Name(who), crash.name.c_str(), heroes::Name(who), kHeroPronoun[crash.hero]);
            g_startMessage = buf;
        } else {
            LOG("settings: %s's skin is not %s any more: nothing changed", heroes::Name(who), crash.name.c_str());
        }
    }
    if (const std::string made = dlcskins::TakeMessage(); !made.empty())  // the DLC skins were made (here or by the launcher copy)
        g_startMessage = g_startMessage.empty() ? made : g_startMessage + " " + made;
    LOG("settings: skins: Alexios %d%s, Kassandra %d%s (of %zu installed)", g_cfg.skin[1], g_cfg.gear[1] ? " (with gear)" : "", g_cfg.skin[2],
        g_cfg.gear[2] ? " (with gear)" : "", skins::List().size());
    skins::Choose(heroes::Hero::Alexios, g_cfg.skin[1], false);
    skins::Choose(heroes::Hero::Kassandra, g_cfg.skin[2], false);
    custom::Set(g_cfg.custom[1], g_cfg.custom[2]);
    crashnote::Install();
    gamestates::Init();  // "is the player in a conversation?"
    std::fill(std::begin(g_watched), std::end(g_watched), true);  // in: all wanted; out: which are watched
    gameevents::Install(kEvents, kKindCount, g_watched);
    if (!g_watched[ControlBack]) crashnote::LoadingDone();  // no word of a loading screen's end: the start's watch ends soon
    const bool overlayOk = overlay::Install(nullptr, Frame, L"");
    hookLock.Release();
    if (!overlayOk) LOG("overlay could not be installed: the switch key and the Mod Menu's button do nothing");
    LOG("startup complete");
    return 0;
}

}  // namespace

// The ASI loader (Ultimate ASI Loader) calls this right after loading the plugin, outside the loader lock, on the game's
// main thread before the game's own start: the DLC skins forge is made here, before the game opens its files.
extern "C" __declspec(dllexport) void InitializeASI() { dlcskins::Prepare(CHARACTEREDITOR_VERSION, "InitializeASI (the ASI loader)"); }

// ---- ACO Mod Menu (optional; see ModMenuAPI.h). The texts are in plugins\ModMenu\Character Editor.ini. ----
extern "C" __declspec(dllexport) const char* ModMenu_ModVersion() { return CHARACTEREDITOR_VERSION; }
extern "C" __declspec(dllexport) int ModMenu_GetSettings(const ModMenuSetting** out) {
    static const std::vector<ModMenuSetting> list = [] {  // Character Editor's settings, then the body's
        std::vector<ModMenuSetting> all = settings::Describe();
        const std::vector<ModMenuSetting>& body = bodysettings::Describe();
        all.insert(all.end(), body.begin(), body.end());
        return all;
    }();
    *out = list.data();
    return static_cast<int>(list.size());
}
extern "C" __declspec(dllexport) void ModMenu_SettingChanged(const char*, const char*) { g_reload = true; }
// "Switch hero now" (render thread, the same one that runs Frame). Open during play: switches at once, behind the
// menu. Open over a game menu (the game is paused): switches once the player is back in the game.
extern "C" __declspec(dllexport) int ModMenu_ButtonPressed(const char* section, const char* key, char* message, int messageSize) {
    std::string msg;
    int ok = 0;
    bool bodyOk = false;
    if (bodyshape::Button(section, key, msg, bodyOk)) {  // the "Body presets" page
        if (bodyOk) bodyshape::Reload();
        ok = bodyOk ? 1 : 0;
    } else if (section && key && !_stricmp(section, kButtonSection) && !_stricmp(key, kSwitchButton)) {
        const heroes::Hero to = heroes::Other();
        if (!heroes::Available()) msg = kMsgOff;
        else if (to == heroes::Hero::None || !heroes::Character()) msg = kMsgNoHero;
        else if (GameMenuOpen()) {
            msg = Format(g_queued ? kMsgAlreadyQueued : kMsgQueued, heroes::Name(to));
            if (!g_queued) LOG("switch: asked for over a game menu: switching to %s once back in the game", heroes::Name(to));
            g_queued = true;
            g_queueClearSince = 0;
            ok = 1;
        } else {
            bool switched = false;
            msg = TrySwitch("the Mod Menu's button", switched);
            ok = switched ? 1 : 0;
        }
    } else {
        LOG("Mod Menu: unknown button %s/%s", section ? section : "?", key ? key : "?");
    }
    LOG("Mod Menu button %s/%s: %s", section ? section : "?", key ? key : "?", msg.c_str());
    if (message && messageSize > 0) std::snprintf(message, static_cast<size_t>(messageSize), "%s", msg.c_str());
    return ok;
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(module);
        if (HANDLE t = CreateThread(nullptr, 0, InitThread, nullptr, 0, nullptr)) CloseHandle(t);
    }
    return TRUE;
}
