#include "bodyshape.h"

#include <windows.h>

#include "bodysettings.h"
#include "bounce.h"
#include "heroes.h"
#include "log.h"
#include "shapes.h"

namespace {

constexpr ULONGLONG kShapeLogMs = 10000;  // how often the sliders' and the bounce's work is logged

constexpr char kButtonsKassandra[] = "BodyPresets";       // [Button: BodyPresets/<key>] in the menu file
constexpr char kButtonsAlexios[] = "AlexiosBodyPresets";  // [Button: AlexiosBodyPresets/<key>]
constexpr char kMsgNotReady[] = "Character Editor isn't ready yet";
constexpr char kMsgNoButton[] = "Character Editor has no such button";

std::wstring g_ini;
bool g_hooked = false;
ULONGLONG g_logAt = 0;

void Apply(const BodySettings& s) {
    shapes::SetSkirtsFollow(s.skirtsFollow);
    for (int h = 1; h <= 2; ++h) {  // each hero's shape and bounce (every woman takes Kassandra's)
        shapes::Set(h, s.hero[h].shapesOn, s.hero[h].shapes, s.hero[h].breastRound, s.everyWoman);
        bounce::Set(h, s.hero[h].bounce);
    }
}

void LogWork(ULONGLONG now) {
    unsigned hero = 0, women = 0;
    int womenNow = 0;
    shapes::TakeCounts(hero, women, womenNow);
    const bounce::Stats b = bounce::TakeStats();
    const unsigned long long secs = (now - g_logAt) / 1000;
    if (hero || women)
        LOG("shapes: in the last %llu s, %u of the hero's skinning calls changed and %u of other women's (%d women now)", secs, hero, women, womenNow);
    unsigned fits = 0, misses = 0;
    float yaw = 0;
    const bool turned = shapes::TakeTurn(fits, misses, yaw);
    if (b.frames)
        LOG("bounce (%s): in the last %llu s, %u frames (%u repeated poses skipped, %u restarts, %s): largest lag breasts %.1f cm, butt "
            "%.1f cm, tummy %.1f cm; largest move breasts %.1f cm, butt %.1f cm, tummy %.1f cm; breasts' lag on average (rms) up/down "
            "%.2f cm, sideways %.2f cm, out/in %.2f cm; skinning space measured %u times (%u not fitting), turned %.1f deg, heading %.1f deg",
            b.hero == 2 ? "Kassandra" : b.hero == 1 ? "Alexios" : "no hero", secs, b.frames, b.repeats, b.resets,
            b.world ? "world motion" : "the animation only", b.maxLag[bounce::Breasts] * 100.0f, b.maxLag[bounce::Butt] * 100.0f,
            b.maxLag[bounce::Tummy] * 100.0f, b.maxMove[bounce::Breasts] * 100.0f, b.maxMove[bounce::Butt] * 100.0f,
            b.maxMove[bounce::Tummy] * 100.0f, b.breastRms[0] * 100.0f, b.breastRms[1] * 100.0f, b.breastRms[2] * 100.0f, fits, misses,
            turned ? yaw : 0.0f, b.headingDeg);
}

}  // namespace

namespace bodyshape {

void Init(const std::wstring& ini) {
    g_ini = ini;
    const BodySettings s = bodysettings::Load(g_ini);
    if (const int n = bodysettings::ImportPresets(g_ini)) LOG("settings: %d body preset file(s) added to the preset lists", n);
    Apply(s);
}

bool Install() {
    g_hooked = shapes::Install();
    return g_hooked;
}

void Reload() {
    if (!g_ini.empty()) Apply(bodysettings::Load(g_ini));
}

void Frame(bool inWorld) {
    if (!g_hooked) return;
    const ULONGLONG now = GetTickCount64();
    const uintptr_t ch = inWorld ? heroes::Character() : 0;
    const int inUse = static_cast<int>(heroes::InUse());  // 1 Alexios, 2 Kassandra, 0 none
    shapes::Frame(ch, inUse);
    bounce::Frame(ch, inUse);
    if (now - g_logAt >= kShapeLogMs) {
        LogWork(now);
        g_logAt = now;
    }
}

bool Button(const char* section, const char* key, std::string& message, bool& ok) {
    ok = false;
    if (!section || !key) return false;
    const int hero = !_stricmp(section, kButtonsKassandra) ? 2 : !_stricmp(section, kButtonsAlexios) ? 1 : 0;
    if (!hero) return false;
    if (g_ini.empty()) message = kMsgNotReady;
    else if (!_stricmp(key, "Load")) ok = bodysettings::LoadPreset(g_ini, hero, message);
    else if (!_stricmp(key, "SaveNew")) ok = bodysettings::SavePreset(g_ini, hero, true, message);
    else if (!_stricmp(key, "Save")) ok = bodysettings::SavePreset(g_ini, hero, false, message);
    else if (!_stricmp(key, "Delete")) ok = bodysettings::DeletePreset(g_ini, hero, message);
    else if (!_stricmp(key, "Export")) ok = bodysettings::ExportPreset(g_ini, hero, message);
    else message = kMsgNoButton;
    return true;
}

}  // namespace bodyshape
