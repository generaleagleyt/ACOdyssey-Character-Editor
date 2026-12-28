#pragma once
// Character Editor's DLC skins forge: copies of the game's Fate of Atlantis records, made on the player's PC from the
// player's own DLC files, under ids of Character Editor's own (2026-12-19). The game opens a DLC world's own forges
// (DataPC_ACD_Atlantis, _Elysium, _Underworld...) only in that world; a forge of the DataPC patch chain is open
// everywhere, so copies there can be worn in Greece. The recipe (plugins\CharacterEditor\DlcSkins.txt, made by
// tools\make_dlc_recipe.py) holds only ids and file names: no game data is shipped.
//
// Build() is the port of tools\build_dlc_forge.py (the reference) and must give the same bytes for the same inputs
// and stamp (checked with DlcForgeTool.exe against the real game folder):
//  1. the recipe: skins, copies (new id, game id, class, forge, the game ids of the copies it links), load lines;
//  2. per copy, where the game serves the record now: the last DataPC patch forge before ours holding it, else the
//     last DataPC_SharedGroup_00 patch, else the recipe's forge (a mod's version wins, as in the game);
//  3. every game id of a copy inside it rewritten to the copy's id (an "own" copy: only its own links, the gear skins;
//     chunks that change are stored uncompressed); a
//     copy fails if its forge or record is missing, it lacks its own id or one it must hold, or it does not decode;
//  4. a copy linking a failed copy fails too; a skin whose look failed is left out;
//  5. the forge: DataPC_patch_01's header and GlobalMetaFile, the load table (PrefetchingFileInfos) of the chain
//     forge before ours plus the copies' load lines, then the copies in the recipe's order; read back and checked.
//  6. the mod skins (modforge.h), if any: each converted on its own (one that fails is left out, with why), after the
//     copies and the fitted meshes in the forge, their load entries in the load table.
// Files only: no game code is called. Any thread.
#include <cstdint>
#include <string>
#include <vector>

#include "modforge.h"

namespace dlcforge {

constexpr uint64_t kIdFirst = 0xACE0400000ull;  // the copies' ids (make_dlc_recipe.py DLC_BASE; the gear copies of
constexpr uint64_t kIdEnd = 0xACE0600000ull;    // make_gear_recipe.py from 0xACE0500000): a range of their own
inline bool OurId(uint64_t id) { return id >= kIdFirst && id < kIdEnd; }

struct RecipeSkin {
    std::string hero;     // Alexios / Kassandra
    std::string heading;  // named / others
    uint64_t look = 0;    // the copy of its look
    std::string name;
};
struct RecipeCopy {
    uint64_t id = 0, game = 0;
    uint32_t cls = 0;
    std::string forge;            // where the recipe found it (relative to the game folder)
    std::vector<uint64_t> links;  // the game ids of the copies it links (each must be in it)
    // An "own" line's copy (the gear skins): rewritten only by its own links, links[k] -> to[k] (0 = link off), never
    // by the other copies' ids. A "copy" line's (the DLC copies): by every copy line's id.
    bool own = false;
    std::vector<uint64_t> to;
};
// "gear <hero> <skin look> <gear look> <name>": the version of a skins-list look that wears the equipped gear.
struct RecipeGear {
    std::string hero;
    uint64_t look = 0, gear = 0;
};
struct Recipe {
    std::vector<RecipeSkin> skins;
    std::vector<RecipeGear> gears;
    std::vector<RecipeCopy> copies;                  // in the file's order (the forge's order)
    std::vector<std::vector<uint64_t>> loads;        // per copy (same index): what the game loads with it
};
// False = not a recipe (error says the line).
bool ReadRecipe(const std::wstring& path, Recipe& out, std::string& error);

// The armour fit list (plugins\CharacterEditor\ArmourFit.txt, made by tools\retie\make_fit_recipe.py; ids and file names
// only): the body gear is fitted to, and the gear meshes to fit (armourfit.h). Each fitted mesh goes in the forge under
// the game's own id, standing in for the copy the game serves now (the game's, or a mod's).
struct FitLine {
    uint64_t id = 0;
    std::string forge;  // where the game's own copy is (relative to the game folder)
    std::string name;
};
struct FitList {
    FitLine body;
    std::vector<FitLine> meshes;
};
// False = not a fit list (error says the line).
bool ReadFitList(const std::wstring& path, FitList& out, std::string& error);

// A small record of Character Editor's own in every forge it makes, so the forge is known as its own by its ids even
// when it holds no DLC copy (only fitted meshes, which keep the game's ids). Never loaded by the game.
constexpr uint64_t kMarkerId = 0xACE05FFFF0ull;

// A forge of the game folder or its dlc_NN folders.
struct GameForge {
    std::wstring path;
    std::string key;  // lower-case file name (as the Python tools key them)
    std::string rel;  // relative to the game folder, as written ("dlc_33\DataPC_ACD_Underworld.forge")
    uint64_t size = 0, time = 0;  // file size and last write time (FILETIME)
};
// The game folder's forges, then each dlc_NN folder's (sorted by name); a name seen before is left out.
std::vector<GameForge> GameForges(const std::wstring& game);

// The file ids a forge holds (its index), in order. False = not readable as a forge.
bool ForgeIds(const std::wstring& path, std::vector<uint64_t>& ids);

// A mod skin to make (modforge.h): the files it is made from, the hero look it replaces, its name.
struct ModSkinIn {
    const modforge::Source* source = nullptr;
    uint64_t heroLook = 0;
    std::string hero, name;  // Alexios / Kassandra; UTF-8
};
struct ModSkinOut {
    std::string hero, name;
    uint64_t look = 0;                   // its look in the forge
    std::vector<modforge::Keep> keeps;   // its shader files (loaded with it, never let go)
};
struct ModSkinLeftOut {
    std::string hero, name, why;
};

struct Options {
    std::wstring game;    // the game folder
    int slot = 0;         // the chain number the forge is for (DataPC_patch_NN.forge, NN >= 2)
    std::wstring out;     // a new file (never overwritten)
    uint32_t stamp = 0;   // the name entries' time
    const FitList* fit = nullptr;  // the armour fit (null = none)
    const std::vector<ModSkinIn>* mods = nullptr;  // the mod skins (null = none); skin i gets id block i
    bool pythonIds = false;  // the mod skins' ids and names as make_skins_forge.py gives them (DlcForgeTool's byte check)
};
struct Result {
    bool written = false;          // the forge was written and read back as it should be
    std::string error;             // why nothing was written (or the read-back failed)
    size_t copies = 0, built = 0;  // copies in the recipe / in the forge
    std::vector<uint64_t> looks;   // the skins' looks that were built
    std::vector<RecipeGear> gears; // the gear skins that were built
    std::vector<std::string> report;  // what happened, a line each (failures, left-out skins, where copies came from)
    uint64_t bytes = 0;
    size_t fits = 0, fitsOf = 0;   // gear meshes fitted / in the fit list
    size_t fittedCopies = 0;       // DLC copies of fit-list meshes, fitted too
    std::vector<ModSkinOut> mods;           // the mod skins made
    std::vector<ModSkinLeftOut> modsLeftOut;  // and those left out
};
Result Build(const Recipe& recipe, const Options& options);

}  // namespace dlcforge
