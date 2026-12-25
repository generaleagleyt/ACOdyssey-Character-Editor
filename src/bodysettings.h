#pragma once
// The body settings in CharacterEditor.ini: each hero's shape sliders ([Shapes], [AlexiosShapes]), bounce ([Bounce],
// [AlexiosBounce]) and body presets ([Body], [BodyPresets], [AlexiosBodyPresets], [BodyPreset: <name>]...). Their
// defaults are the text kDefaultIni in bodysettings.cpp: the one place they are written down (the reader and the ACO
// Mod Menu both take them from it).
#include <string>
#include <vector>

#include "ModMenuAPI.h"
#include "bounce.h"
#include "shapes.h"

// One hero's shape and bounce: Kassandra's [Shapes] + [Bounce], Alexios's [AlexiosShapes] + [AlexiosBounce] (the same
// keys; his "Breasts" are his chest).
struct HeroShape {
    bool shapesOn = true;                  // the sliders on or off
    float shapes[shapes::kSliders] = {};   // shapes::Slider order, 1 = as the game made the body
    float breastRound = 0;                 // BreastShape: 0 = pointy, 1 = round (shapes::Set)
    bounce::Tuning bounce;                 // its `size` is filled from the sliders (1 with the sliders off)
};

struct BodySettings {
    HeroShape hero[3];        // index 1 = Alexios, 2 = Kassandra
    bool everyWoman = false;  // [Shapes] EveryWoman: every woman gets Kassandra's shape
    float skirtsFollow = 1;   // [Shapes] SkirtsFollow: how much skirts' cloth bones grow with the body (shapes.h)
};

namespace bodysettings {

// Adds the body settings the file lacks (a whole section with its comments, else a key; never changes the player's
// values), then reads them. The file must exist (settings::Load writes it first).
BodySettings Load(const std::wstring& path);
// For the ACO Mod Menu: every body setting with its type, range and default.
const std::vector<ModMenuSetting>& Describe();

// Body presets, per hero (1 = Alexios, 2 = Kassandra), for the Mod Menu's buttons: [BodyPresets] /
// [AlexiosBodyPresets] list them (file order; [Body] Preset / AlexiosPreset = the chosen one's place), each one's values
// are in [BodyPreset: <name>] / [AlexiosBodyPreset: <name>] (the shape sliders, the bounce settings). Each returns true
// if it worked and puts a short answer for the menu in `message`. Same thread as Load.
bool LoadPreset(const std::wstring& path, int hero, std::string& message);              // the chosen preset -> the settings
bool SavePreset(const std::wstring& path, int hero, bool asNew, std::string& message);  // as a new one ([Body]
                                                                                        // (Alexios)NewPresetName), or
                                                                                        // over the chosen one
bool DeletePreset(const std::wstring& path, int hero, std::string& message);            // the chosen one

// Preset files, for sharing: one preset a file in plugins\CharacterEditor\BodyPresets\ ([Preset] Hero=Kassandra or
// Alexios, Name=, then the preset's own keys). Export writes the hero's chosen preset there ("<hero> - <preset>.ini").
bool ExportPreset(const std::wstring& path, int hero, std::string& message);
// At start: adds every preset file there that is new or changed since it was read to its hero's list (a taken name
// gets " (2)"; a changed file replaces its own preset). [ImportedBodyPresets] remembers each file, so a preset the
// player deletes stays deleted. Returns how many it added or updated.
int ImportPresets(const std::wstring& path);

}  // namespace bodysettings
