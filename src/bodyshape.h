#pragma once
// Body shape sliders and bounce (shapes.h, bounce.h) in Character Editor: their settings (bodysettings.h), the Mod
// Menu's body preset buttons, and the work each frame.
#include <string>

namespace bodyshape {

// At start, before the hooks: adds the body settings CharacterEditor.ini lacks, adds the preset files in
// plugins\CharacterEditor\BodyPresets\, reads and applies the settings.
void Init(const std::wstring& ini);
// Inside the start's hook setup lock: hooks the game's skinning routine. False = the sliders and bounce are off (logged).
bool Install();
// The settings changed (the Mod Menu, a loaded save): read and apply them again.
void Reload();
// Every frame (render thread). inWorld: the player is in the world (no title screen or loading screen).
void Frame(bool inWorld);
// A Mod Menu button of the "Body presets" page ([Button: BodyPresets/...] Kassandra's, AlexiosBodyPresets/... his).
// False = not one of ours. Else `message` is the menu's answer and `ok` whether it worked (then the settings changed:
// call Reload).
bool Button(const char* section, const char* key, std::string& message, bool& ok);

}  // namespace bodyshape
