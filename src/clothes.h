#pragma once
// The heroes' dress and jewellery (0.5.0, the Clothes page): per hero, what they wear on the torso's lower part (the
// game's shirt-skirt, none, none and no armour skirts, or another dress of the game's in a version of the player's
// choice, worn with every torso armour) and a piece of jewellery (worn under any helmet).
//
// How (game-tested with live memory reads and the 0.5.0 test builds): the game
// picks the dress with a rule table, ACD_CHM_MER_ArmorItems_SlotTorso_DressTags (per torso item a Dress_<n> and a
// version, or a small table of each hero's version, ACD_CHM_PLA_D<n>_AlexiosKassandra_DressTags), and the jewellery
// with ACD_CHM_MER_ArmorItems_SlotHead (per head item a Vanity_<n>, nearly always Vanity_None). The tables stay loaded
// and hold their tags as references {pointer to the tag's dictionary entry, u64 tag}. Character Editor rewrites references
// in memory and rebuilds the hero, as the Look page does. Both heroes build their pieces from the MEN's tables (their
// outfit records link ACD_CHM_Dress_MASTER, ACD_CHM_Vanity_MASTER...; Kassandra's women's pieces are filed there); for a
// women's dress or piece of jewellery Kassandra's outfit's link is pointed at the women's master instead
// (ACD_CHF_Dress_MASTER, ACD_CHF_Vanity_MASTER: live test 2026-12-23). Only the hero in play's choices are in memory
// (only one hero is in the world): a switch puts the other's on before the game rebuilds the hero. The tables are
// shared with the mercenaries: one the game builds while a choice is on wears it too. The lists are src\dress_list.h
// (made from the game's own tables by tools\make_dress_list.py). The game's files are never changed.
#include <cstdint>
#include <string>
#include <vector>

#include "heroes.h"
#include "tagtables.h"

namespace clothes {

// The torso armours' dress table (also for colours.cpp, which picks the colourable version of some dresses in it).
constexpr unsigned long long kDressTable = 0x17BE32BEDEBull;  // ACD_CHM_MER_ArmorItems_SlotTorso_DressTags
std::vector<tagtables::Run> DressRuns(uintptr_t obj, const char* who);  // its own runs
bool IsVariation(uint32_t tag);                                         // Dress_Variation_A..H
// What memory holds now: 0 = the game's dresses, 1 = none without torso armour, 2 = none and no armour skirts,
// 3 = another dress.
int Applied();

// A hero's choice. dress: 0 = Default (the game's), 1 = none without torso armour, 2 = none, and no skirt with any
// torso armour, kFirstDress + n = the n-th dress of the hero's list; version: 0 = the dress's own for that hero,
// n = the n-th version the dress has (its letters, dresslist::Dress::versions: the hero's Version list shows only
// those; one the dress lacks: its own); jewel: 0 = none (the game's), n = the n-th piece of the hero's list.
struct Choice {
    int dress = 0, version = 0, jewel = 0;
    bool operator==(const Choice&) const = default;
};
constexpr int kFirstDress = 3;  // the first list number that is a dress
void Set(const Choice& alexios, const Choice& kassandra);
// The page's lists, written into CharacterEditor.ini at each start: [KassandraDressList], [AlexiosDressList] (Default, the
// two "none" with showNsfw, then the dresses under headings, women's first; Kassandra's NSFW ones only with showNsfw, marked), [KassandraDressVersions], [AlexiosDressVersions] (Default, then the
// chosen dress's letters: written again when the dress changes), [KassandraJewelleryList], [AlexiosJewelleryList] (None,
// then the pieces). Kassandra's lists also hold the women's pieces.
void WriteLists(const std::wstring& ini, bool showNsfw);
// The menu's dress numbers are places in those lists ([Clothes] KassandraDress / AlexiosDress: the Mod Menu numbers a list's
// names by their place); this turns them into the choices Set takes (Choice::dress: Default, the two "none", then the
// dresses in dress_list.h's order, as 1.0.0 numbered them) and keeps each one's name in [Clothes] KassandraDressName /
// AlexiosDressName. The name decides when nameWins (a start, a loaded save) and when showNsfw changed (the lists are made
// again); a file without a name is from 1.0.0 and its number is the choice itself. An NSFW choice while showNsfw is off
// becomes Default. Writes the place and name back when they changed (and refreshes the menu).
void Sync(const std::wstring& ini, bool showNsfw, bool nameWins, Choice& alexios, Choice& kassandra);
// The highest choice of each list (for the settings' ranges).
int DressCount(heroes::Hero h);
int VersionCount();
int JewelCount(heroes::Hero h);
// Every frame on the render thread. When `allowed` (as for the skins: a hero in the world, no loading screen or game
// menu), puts the hero in play's choices on the tables (again, if the game rebuilt a table or wrote over it) and
// rebuilds the hero to show them. Sets `rebuilt` when it asked for a rebuild. Returns a message for the player ("" =
// none).
std::string Frame(bool allowed, bool& rebuilt);
// Right before a hero switch: hero `to`'s choices on the tables now, so the switch's own rebuild shows them (the
// once-a-second check after it showed the other hero's dress for about 2 s: game test 2026-12-23).
void BeforeSwitch(heroes::Hero to);
// After each loading screen: the tables are looked for again (they may have been loaded anew).
void AfterLoadingScreen();

}  // namespace clothes
