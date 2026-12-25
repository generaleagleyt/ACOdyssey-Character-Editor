#pragma once
// The hero (Alexios / Kassandra): which one the player is, and switching to the other with the game's own routine,
// keeping the player's progress.
//
// How (Steam 1.5.6). The game's player data (PlayerProgressionManager, behind the pointer at exe+0x5B01C48) holds:
//   +0xB0   the hero in use, +0xB8 Alexios, +0xC0 Kassandra (handles: [h] = object, dword h+8 bit 31 = loaded)
//   +0x44C  a list of per-hero progress objects (pointer, unaligned; dword +0x454 >> 17 = count; 8-byte slots), one
//           per hero: level and XP, the bag, abilities, resources, mount, ship... Each names its hero at +0x18.
//   +0x1A50 a handle to the player's character in the world
// The game's switch routine (exe+0x2F1C500) puts the chosen hero into +0xB0 and asks for a player reset: the
// character is rebuilt on the spot as the other hero (model, voice; no loading screen) and from then on uses that
// hero's own progress object. To keep the progress, the two progress objects first trade heroes (their +0x18
// handles swap places, so no reference count changes): the progress the player had now belongs to the hero they
// become. Saving and loading keeps it; the sibling (the cultist Deimos) follows by itself.
#include <cstdint>

namespace heroes {

enum class Hero { None, Alexios, Kassandra };

enum class Outcome {
    Switched,         // the game rebuilt the player as the other hero, progress kept
    Off,              // the game's routine was not found (another game version)
    NoData,           // no player data or character (title screen, loading)
    UnknownHero,      // the hero in use is neither Alexios nor Kassandra
    NotLoaded,        // the other hero is not loaded right now
    ProgressUnclear,  // the progress list is not one object per hero: nothing done
    Failed,           // an exception in the game's routine, or the progress did not move: quit without saving
    NotApplied,       // the routine ran but the game did not rebuild the player
};

struct Result {
    Outcome outcome = Outcome::Off;
    Hero to = Hero::None;  // the hero switched (or to be switched) to
};

// Finds the game's switch routine by its bytes (the stand-in game's when it runs in TestHost). False = off (logged).
bool Install();
bool Available();
// The hero in use now (None = not known: title screen, loading, or not found).
Hero InUse();
// The other hero, the one a switch goes to (None = not known).
Hero Other();
// The player's character in the world (0 = none right now).
uintptr_t Character();
// Switches to the other hero, keeping the progress. Call on the render thread, never during loading.
Result Switch();
// Asks the game to rebuild the hero in use (the switch routine for the same hero: a player reset, as a gear change
// does), so a changed look shows. False = not called (no hero) or an exception inside it. Render thread, never
// during loading.
bool Rebuild();
// The class of a game object (CRC32 of its class name, from its vtable's type function, followed through the jump
// many classes have in front of it); 0 = not readable.
uint32_t ClassOf(uintptr_t obj);
// The stand-in game (TestHost): its objects have no classes.
bool IsTest();
// The heroes and the progress list, to the log.
void LogState(const char* why);
const char* Name(Hero h);

}  // namespace heroes
