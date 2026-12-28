#pragma once
// Skins: another look for Alexios or Kassandra, chosen per hero in the ACO Mod Menu, worn at once and kept.
//
// How (Steam 1.5.6). A hero's character record (an EntityBuilder, file id below) points at +0x64 to a list whose
// item 0 is the handle of the look the hero is built with (a BuildTable: body, head, outfit). Writing another loaded
// look's handle there and asking the game to rebuild the player shows that look on the spot; gear changes and hero
// switches keep it. A look shows only while the game has it loaded, so a chosen skin is loaded on demand (0.3.0):
// Character Editor asks the game's own loader for it (the request the game uses when it streams records in), holds a
// keep-loaded reference on it (the count that keeps a record in memory), and puts it on once it is loaded; a skin
// nobody wears any more is let go (its keep-loaded reference dropped with the game's own release), so the game may
// unload it. The skins are records of Character Editor's own skin forge (or the game's own looks), listed in
// plugins\CharacterEditor\Skins.txt as "<look file id> <name>", under [Kassandra], [Alexios] or [Both] (lines before any
// section: both): each hero's Mod Menu list holds that hero's skins. A "# <text>" line is a heading of the lists of
// its section's heroes (the Mod Menu 1.1.0 shows it as a divider; it takes no number). A skin's shader (a material template and its compiled
// shader, made by the skin's author) is in files of its own, listed as "keep <file id> <class> for <look file id>
// <label>": loaded with the skin and never let go, as the game keeps all of its own shaders (letting go of a look that
// carried its own shader froze the game in tests 14 and 15). The game's lookup GetHandle(record manager, file id, 0,
// class) gives a record's handle (with a handle reference). Without the loader (not found), only skins the game has
// loaded anyway can be worn (as in 0.2.0).
#include <cstdint>
#include <string>
#include <vector>

#include "heroes.h"

namespace skins {

struct Skin {
    unsigned long long look = 0;  // the look record's file id
    std::string name;
    unsigned heroes = 6;          // whose list it is in: bit 1 = Alexios, bit 2 = Kassandra (bit index = heroes::Hero)
};
// A heading of the heroes' lists: comes before List()[before] (before == List().size(): after the last skin).
struct Heading {
    size_t before = 0;
    unsigned heroes = 6;          // as Skin::heroes
    std::string text;
};

// Reads the skins list and finds the game's record lookup, loader request and keep-loaded release by their bytes
// (the stand-in game's in TestHost). False = off (logged); a missing list is not an error (no skins installed).
// modListPath: the mod skins Character Editor made at start (dlcskins.h; the same form), read after it ("" = none).
bool Install(const std::wstring& listPath, const std::wstring& modListPath);
bool Available();
// The installed skins, in the list's order: choice 1 is the first (0 = the hero's own look).
const std::vector<Skin>& List();
// The lists' headings, in the order they come.
const std::vector<Heading>& Headings();
// The skin a hero is to wear: 0 = own look, n = the n-th skin of that hero's list (the skins of List() for the hero, in
// order). Values out of range mean the own look. announce = the player changed it: a message says what happened. A new
// choice takes effect once it has stayed the same a moment (the player may be stepping through the list).
void Choose(heroes::Hero h, int choice, bool announce);
// Whether a hero's skins wear the equipped gear (0.4.0): a chosen skin with a gear version (made with the DLC skins:
// the hero's own look with the character's body, head and hair) is worn as that version. Takes effect at the next
// Choose(). Skins without one cover the gear as before.
void SetGear(heroes::Hero h, bool on);
// Whether List()[i] has a gear version for the hero.
bool HasGear(size_t i, heroes::Hero h);
// Every frame on the render thread. When `allowed` (a hero in the world, no loading screen, game menu or
// conversation, and not right after a switch), loads each hero's chosen skin if needed and puts it into place; the
// hero in use is rebuilt to show it. Returns a message for the player ("" = none) and sets `rebuilt` when it asked
// for a rebuild.
std::string Frame(bool allowed, bool& rebuilt);
// A rebuild of the player was asked for (a switch, or a skin change): no skin is let go until the game reports it
// finished (SwapFinished).
void Rebuilt();
// The game reported that it finished rebuilding the player (PlayerVisualSwapCompleteEvent).
void SwapFinished();
// After each loading screen (once skins are allowed again): a skin that did not load before is asked for again.
void AfterLoadingScreen();
// The skin rebuild the game did not live through last time, read (and cleared) by Install: a note is written next to
// the skins list right before each skin rebuild and removed once the game reports it finished, so a note left behind
// means the game closed in between (game test of 2026-12-18: the crash of "Isu noble" came back at every start, as
// the choice stayed). hero 0 = none.
struct LastCrash {
    int hero = 0;
    unsigned long long look = 0;
    std::string name;
};
const LastCrash& CrashedLastTime();
// The look a hero's n-th skin is worn as (its gear version's when the hero wears gear; 0 = the own look, or out of range).
unsigned long long LookOf(heroes::Hero h, int heroChoice);
// The skin a hero is to wear (chosen, maybe still loading): its name (without " (with gear)") and the look it is worn
// as (its gear version's when the hero wears gear). False = the own look.
bool Wearing(heroes::Hero h, std::string& name, unsigned long long& look);
// The file id of the skin look a hero wears now (0 = the own look, or not known).
unsigned long long WornLook(heroes::Hero h);
// A rebuild asked for has not been reported finished yet.
bool RebuildPending();
// A record's object while it is loaded (0 = not loaded, or no such record); its handle is looked up once and kept.
uintptr_t LoadedObject(unsigned long long id, uint32_t classId);
// That record's handle while it is loaded (0 = not loaded, or no such record).
uintptr_t LoadedHandle(unsigned long long id, uint32_t classId);
// Points a record's link (a place holding a handle, e.g. an outfit's link to a master table) at another loaded record's
// handle, with a handle reference for the link's hold on it (as a skin's look place). Unpoint puts the game's handle
// back where ours still is and drops our reference. False = not done.
bool PointAt(uintptr_t place, uintptr_t handle);
bool Unpoint(uintptr_t place, uintptr_t gameHandle, uintptr_t ourHandle);
// LoadedObject's handle in words, for the log ("no handle" when the lookup gave none).
std::string RecordState(unsigned long long id);
// The hero's own look record id (their _VisualMaster look).
unsigned long long OwnLook(heroes::Hero hero);
// Called right before each skin rebuild with the look put on (the editor's Prepare).
void SetBeforeRebuild(void (*fn)(unsigned long long look));
// What each hero wears, to the log.
void LogState(const char* why);

}  // namespace skins
