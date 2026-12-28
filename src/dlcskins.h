#pragma once
// The DLC skins at start-up (2026-12-19): Character Editor makes its DLC skins forge on the player's PC, from the player's
// own Fate of Atlantis files and the recipe plugins\CharacterEditor\DlcSkins.txt (ids and file names only), before the game
// opens its files: the ASI loader calls InitializeASI as soon as the plugin is loaded, before the game's own start.
//
// The forge is DataPC_patch_NN.forge, the first free number of the game's patch chain (01, 02... without a gap), or
// the number it already has. Character Editor knows its own forge by what it holds (only its own ids), never by its name,
// and never touches another file. It is made again only when something it is made from changed: the recipe, or any
// forge of the game folder or its dlc_NN folders (a game update, a DLC, a mod); plugins\CharacterEditor\DlcSkins.ini notes
// what it was made from, and plugins\CharacterEditor\DlcSkins.log says what happened the last time it was made.
//
// The game starts twice (a short launcher copy first): the launcher copy makes it, the game then finds it made.
//
// The mod skins (2026-12-28): the same forge also holds the skins made from the skin mods the player put into
// plugins\CharacterEditor\Mod skins (a .forge = one skin named after the file; a folder = one skin named after the folder,
// from all its .forge files), under ids of Character Editor's own (modforge.h), so the game's own looks stay as they
// are. The hero look in a mod's files says whose list the skin joins (both heroes': a skin for each).
// plugins\CharacterEditor\ModSkins.txt lists the skins made (skins.cpp reads it after Skins.txt); the folder's files,
// sizes and times are part of what the forge is made from. A mod that could not be made is left out: DlcSkins.log
// says why, and the player is told once.
#include <string>

namespace dlcskins {

// Checks the forge and makes it again if needed; once per process (a second caller waits for the first to finish).
// Blocks: call it before the game opens its files (InitializeASI) or as early as possible. `who` = the caller, for the
// log. Never throws.
void Prepare(const char* version, const char* who);
// The same for another game folder and plugins folder (ending in a backslash): DlcForgeTool's --prepare (tests).
void PrepareIn(const std::wstring& game, const std::wstring& plugins, const char* version);
// Whether a skin's look can be worn: not one of the DLC copies, or one Character Editor's forge holds. After Prepare.
bool Shown(unsigned long long look);
// The gear version of a skins-list look for a hero (1 = Alexios, 2 = Kassandra): the hero's look with the character's
// body, head and hair, wearing the equipped gear (made with the DLC skins, from the recipe's "gear" lines); 0 = none
// (not made on this PC, or the look has none). After Prepare.
unsigned long long GearOf(int hero, unsigned long long look);
// A message for the player about the last time the forge was made ("" = none); each message is given once (it is
// kept in DlcSkins.ini until then, as the launcher copy cannot show it).
std::string TakeMessage();

}  // namespace dlcskins
