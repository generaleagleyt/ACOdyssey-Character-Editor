#pragma once
// The heroes' gear colours (0.5.0, the Clothes page): the shirt's colours (no torso armour), and the leather colour,
// metal and wear of the common armours (Athenian, Spartan... at every rarity) of every gear slot.
//
// How (game-tested 2026-12-20): colours are tags the game picks with rule
// tables, as the dress: ACD_CHS_PLA_AlexiosKassandra_ColorSets (the shirt: Cloth_ColorSets_Customs) and
// ACD_CHS_MER_ArmorItems_Slot<slot>_Rarity (per rarity one MetalLeather_Slot<slot>_LeatherColorSets_<colour>,
// _MetalTypeSets_<metal>, _Damage_<level> and _MetalLeatherQuality_<level>). Character Editor writes the chosen tag over
// every tag of that kind in those tables' blocks in memory and rebuilds the hero. The game's files are never changed:
// the game's own colours come back on "Default" and at the next start. The options come from colour_tags.h
// (tools\make_colour_tags.py), the one place they are defined: the page's lists are written from it.
// The shirt's own parts (colours outside the game's sets): the rows of the heroes' colour set (..._ColorSets_Customs_
// Variations) give each fabric part a number of the character shader's 128-colour palette and a brightness; the chosen
// ones are written over them. A ready-made set takes the heroes' own set's place, so
// one list holds both and only one of them counts. An own leather colour points the armours at a leather set's row
// nothing else wears, and changes that row the same way.
#include <string>

namespace colours {

// Which colours the Clothes page offers. The cloth's colour and brightness (ShirtColour, ShirtBrightness) worked on the
// dress in the game tests and stay. Leather, metal, wear and the further cloth parts are off in 0.5.0: the game test of
// 2026-12-22 found that many armours keep their colours, own leather colours reached only the boots, the leather colour
// numbers aren't the palette's, and the shirt has no parts 2 and 3. Off, their settings and
// lists are neither written nor used; the code stays for a later try.
constexpr bool kClothOffered = true;
constexpr bool kGearOffered = false;

// 0 = Default (the game's); n = the n-th option of its list. The shirt's list holds the game's ready-made sets and,
// after them, the palette's colours; the further cloth parts' lists only the palette.
struct Choice {
    int shirt = 0, metal = 0, wear = 0;
    int part[3] = {}, bright[3] = {};  // the cloth's parts: a palette colour and a brightness each; part[0] is the
                                       // shirt's when its list's choice is past the ready-made sets (Set works it out)
    int leather = 0, leatherBright = 0;  // its list as the shirt's: ready-made sets, then the palette
    int leatherOwn = 0;                  // ... the palette colour (Set works it out)
    bool operator==(const Choice&) const = default;
    // The heroes' own colour set is changed (a ready-made set takes its place, so then its parts don't count).
    bool OwnParts() const { return !shirt && (part[0] || part[1] || part[2] || bright[0] || bright[1] || bright[2]); }
    bool Cloth() const { return shirt || OwnParts(); }
};
// The page's lists ([ColourShirt], [ColourLeather], [ColourMetal], [ColourWear], [ColourPart], [ColourBright] in CharacterEditor.ini: "Default" first;
// a palette colour's line ends in its RRGGBB, which the Mod Menu shows as a square).
void WriteLists(const std::wstring& ini);
// The highest choice of each setting (for the settings' ranges).
int Count(const char* which);
void Set(const Choice& c);
// Every frame on the render thread, as clothes::Frame: puts the choices on the tables (again, if the game loaded a
// table anew or wrote over it) and rebuilds the hero in use to show them. Returns a message for the player ("" = none).
std::string Frame(bool allowed, bool& rebuilt);
// After each loading screen: a table that held none of its tags is looked at again.
void AfterLoadingScreen();
// The armours' dresses' colourable versions put back now (clothes.cpp, before it changes the dress table: both write
// versions there); they go on again at the next check if the dresses are the game's.
void ReleaseDresses();

}  // namespace colours
