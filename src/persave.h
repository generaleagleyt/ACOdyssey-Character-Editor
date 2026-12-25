#pragma once
// Choices per save (0.5.0): each save keeps its own skins, looks and dress. CharacterEditor.ini stays the place the Mod
// Menu reads and writes; when the game writes a save, the save's part of it is copied into
// plugins\CharacterEditor\Saves\<slot>.ini, and when the game loads a save, that file's values go back into
// CharacterEditor.ini. A save with no file yet (made before, or without Character Editor) keeps the choices in use, and gets
// them at its next save. Which save was loaded or written: the kit's `saves` module (as Survival's meters).
// What follows the save: each hero's skin (number and name: the name decides, as at a start) and gear switch, the
// Dress, and every skin's Look page choices ([Look: <skin>]). The key, messages and Extras stay shared.
#include <string>

namespace persave {

// Starts watching the game's saves. folder: where the per-save files go (made when the first is written).
// on: [General] SavesKeepChoices. False = the saves can't be watched (logged): the choices stay shared.
bool Install(const std::wstring& iniPath, const std::wstring& folder, bool on);
// The setting changed (the Mod Menu).
void SetOn(bool on);
// Every frame on the render thread. True = a loaded save's choices were written into CharacterEditor.ini: read the settings
// again, names deciding.
bool Frame();

}  // namespace persave
