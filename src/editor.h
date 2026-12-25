#pragma once
// The character editor (0.5.0): the Mod Menu's Look page changes the face, hair, skin and body of the skin the hero in
// play wears, live, and each skin remembers its changes.
//
// How (live tag tests, 2026-12-20). A skin's look is built from tags (a head shape, a hair style,
// colours...) kept in its tag lists (BuildTable records, *_BuildTags_Body). While a list is loaded, its record object
// +0x10 points to a block whose +0x48 points to the list's tag set: references of 16 bytes side by side, each
// {pointer to the tag's entry in the game's tag dictionary, u64 tag}. The dictionary's entries are 0x18 bytes {name,
// u64 tag, index} side by side in tables (character tags in one, shader constants in another). An option is put on
// by pointing the references of its group (every head-shape reference for a head...) at the chosen tag's entry, both
// halves, then rebuilding the player (the hero switch's own rebuild): the look changes at once. The game follows the
// link, so the tag half alone does nothing. Only what the set already has can change (a set with no beard has no beard
// to change), and the shared tables every character uses are never touched (that would change everyone).
//
// plugins\CharacterEditor\Look.txt (tools\make_look_data.py) lists the groups, their options (tag, name, shown name; heads
// and hair styles for women's or men's bodies) and each skin look's tag lists. The Look page's lists are written into
// CharacterEditor.ini for the skin worn ([LookHead]...: "Skin's default" first, then the options that fit its body), the
// page's values into [Look], and each skin's choices into [Look: <skin name>] as tag names (kept when lists change).
#include <string>

namespace editor {

// Reads Look.txt and every skin's remembered choices from the ini. False = off (logged): no Look page choices work.
bool Install(const std::wstring& dataPath, const std::wstring& iniPath);
// The Mod Menu changed the ini (render thread): the Look page's values become the shown skin's choices. Returns a
// message for the player ("" = none): an option the skin has nothing to change for, the own look...
std::string FromMenu();
// A loaded save's choices were written into the ini (persave): every skin's choices are read again; the next frames
// put them on (and take off the ones the save doesn't have).
void FromSave();
// Every frame on the render thread (after skins::Frame). Follows the skin the hero in play wears (its Look page),
// puts its choices into its loaded tag sets and, when something changed and the skin is on, rebuilds the player
// (`allowed`: as for skins; never while another rebuild is under way). Sets `rebuilt` when it asked for one.
std::string Frame(bool allowed, bool& rebuilt);
// Right before Character Editor puts a look on and rebuilds the player: that look's choices go into its sets (no rebuild
// of our own: the skin's rebuild shows them).
void Prepare(unsigned long long look);
// What the editor holds, to the log.
void LogState(const char* why);
// Asks the Mod Menu to read Character Editor's page again (a list changed). Also for clothes.cpp's version lists.
void RefreshMenu();
// Puts a tag list's own tags back where the page wrote them (custom.cpp: no custom hero uses that template now).
void PutBack(unsigned long long list);

}  // namespace editor
