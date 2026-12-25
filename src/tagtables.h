#pragma once
// Rule tables in memory (0.5.0: the Clothes page's dress and gear colours). A loaded rule table (a BuildTable, e.g.
// ACD_CHM_MER_ArmorItems_SlotTorso_DressTags) keeps its tags as references {pointer to the tag's dictionary entry,
// u64 tag} in runs (blocks) that a pointer walk from its object reaches; a run may have gaps of a few slots. Changing
// what the game picks = writing other references (both halves) there, then rebuilding the hero.
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace tagtables {

constexpr uint32_t kBuildTableClass = 0x22ECBE63;  // CRC32("BuildTable")
constexpr size_t kRefBytes = 0x10;                 // a reference: {dictionary entry pointer, u64 tag}

// A reference: {entry pointer, u64 tag} whose entry holds that tag at +8.
bool IsReference(uintptr_t r, uint64_t* link = nullptr, uint32_t* tag = nullptr);
// The dictionary entry of `tag`, looked for on both sides of a known entry (the dictionary is one table). 0 = none.
uintptr_t FindEntry(uintptr_t known, uint32_t tag);

struct Run {
    uintptr_t lo = 0, hi = 0;  // [lo, hi): from its first to its last reference (gap slots inside)
};
// What a run holds, for the table's judge: its tags in order. The judge returns whether the run is the table's own,
// and a few words on what it counted, for the log.
using Judge = std::function<bool(const std::vector<uint32_t>& tags, std::string& counted)>;
// The table's runs: the places a pointer walk from `obj` reaches; a reference whose tag `seed` takes is followed to
// the whole run it sits in, which counts when `judge` says so. Every run found is logged ("<who>:   ..."), with how it
// was reached. ownOnly: only the way through the object's own tag set (its first pointer, +0x10): a table whose rows
// look like its neighbours' must not take theirs.
std::vector<Run> Runs(uintptr_t obj, const char* who, const std::function<bool(uint32_t)>& seed, const Judge& judge,
                      bool ownOnly = false);

// One reference written over: the game's values and ours.
struct Write {
    uintptr_t at = 0;
    uint64_t gameLink = 0, ourLink = 0;
    uint32_t gameTag = 0, ourTag = 0;
};
// Writes ours over a reference; false = it could not be written.
bool Put(Write& w);
// Puts the game's values back where ours still are; returns how many; logs "<who>: put back ...".
int PutBack(std::vector<Write>& writes, const char* who, const char* what);
// Whether every place still holds ours (false: the game loaded the table anew or wrote over it).
bool StillOurs(const std::vector<Write>& writes);

}  // namespace tagtables
