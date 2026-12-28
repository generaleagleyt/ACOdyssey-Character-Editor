#pragma once
// CharacterEditor.ini. The default file is the text kDefaultIni in settings.cpp: the one place defaults are written down
// (the reader and the ACO Mod Menu both take them from it).
#include <string>
#include <vector>

#include "ModMenuAPI.h"
#include "clothes.h"
#include "colours.h"

struct Settings {
    int switchKey = 0;  // virtual-key code; 0 = none (the Mod Menu's button still works)
    bool showMessages = true;
    float messageSeconds = 3.0f;
    int skin[3] = {};   // per hero (index = heroes::Hero): 0 = own look, n = the n-th installed skin
    bool gear[3] = {};  // per hero: the skin wears the equipped gear (where it can)
    bool custom[3] = {};  // per hero: the own look is the custom one (custom.h), edited on the Look page
    clothes::Choice kassandraDress, alexiosDress;  // [Clothes] KassandraDress(+Version), ...Jewellery, AlexiosDress... (0.5.0): as clothes::Choice
    bool showNsfwDresses = false;  // [Clothes] ShowNsfwDresses (1.1.0): the NSFW dresses and "none" choices in the lists
    bool savesKeepChoices = true;  // [General] SavesKeepChoices (0.5.0): each save keeps its own skins, looks and dress
    bool lookCloseUp = true;  // [Extras] LookCloseUp (0.5.0): the camera comes close while the Look page is shown
    bool eagleLands = true;   // [Extras] EagleLands (0.5.0): the eagle lands on the hand of a hero standing still
    colours::Choice colours;  // [Clothes] ShirtColour, LeatherColour, MetalColour, Wear (0.5.0): 0 = the game's
};

namespace settings {

// Writes the default file if there is none, adds settings an older file lacks (never changes the player's values),
// then reads everything.
Settings Load(const std::wstring& path);
// For the ACO Mod Menu: every setting with its type, range and default.
const std::vector<ModMenuSetting>& Describe();
std::string KeyName(int vk);
// The installed skins' names per hero (index = heroes::Hero), with the lists' headings ("# <text>" entries, numbered
// by nothing): rewrites [AlexiosSkins] and [KassandraSkins] ("Own look" first, then each line: the Mod Menu's drop-down
// lists these; 0.2.0's shared [SkinList] is removed) and settles each hero's choice (n = the n-th name). nameWins (at start): the remembered name ([Skins] AlexiosName...) decides, so a choice stays when
// skins are added or taken away; else (the Mod Menu changed it) the number decides and the name is written from it.
// A name may end with kNoGearMark (a skin that can't wear gear, in the Mod Menu's list): the remembered name never has it,
// so a choice stays when the mark comes or goes.
void SyncSkins(const std::wstring& path, const std::vector<std::string> (&names)[3], bool nameWins, Settings& c);
constexpr char kNoGearMark[] = " *";  // after the name of a skin that can't wear gear (the Help text explains it)
// Writes a hero's skin choice (1 = Alexios, 2 = Kassandra; 0 = own look) and its name to [Skins].
void SetSkin(const std::wstring& path, int hero, int choice, const std::string& name);

}  // namespace settings
