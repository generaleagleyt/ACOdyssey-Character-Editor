#pragma once
// Mod skins from a folder (2026-12-28): a skin (replacer) mod for Kassandra or Alexios put into
// plugins\CharacterEditor\Mod skins\ instead of the game folder. At the game's start Character Editor copies it into its
// own forge (the one of the DLC skins, dlcforge.h) under ids of its own, so the hero's own look, the game's records the
// mod reuses and the "wears your gear" skins all stay as the game has them; the skin is listed under "Mod skins" for
// the hero whose look it replaces, and loaded only while worn.
//
// What is a skin: a .forge file right in the folder (named after the file: "Bronze Huntress.forge" -> "Bronze Huntress"), or a
// sub-folder (named after the folder; its .forge files, any names, also in folders under it). The hero look record in
// it says whose skin it is: Kassandra's (0x103E739C903) or Alexios's (0x7C19C4ECE2); a file with both gives both.
//
// The conversion is the port of make_skins_forge.py --skin NAME=MODFORGE --on-demand (the developer's tool, game-tested
// in Hero Switch 0.3.0 tests 14-16), and gives the same bytes for the same inputs (DlcForgeTool --mod-skin ...
// --python-ids): the look, every record of the mod's files it reaches and every object in them get fresh ids (a
// look-only mod: only its copies of game objects, and the objects an earlier skin has too); a skin's own shader
// pieces (a material template, a compiled shader) become files of their own, kept loaded once worn (the game froze when
// a skin carrying its own shader was unloaded, tests 14-15); each file's load entry lists the skin's records and the
// game files it links. Files only: no game code is called.
#include <cstdint>
#include <map>
#include <string>
#include <unordered_set>
#include <vector>

namespace modforge {

// The mod skins' ids: a block per skin (its records and objects from the start, its shader files from kShaderAt), in
// a range no other tool of ours uses (0xACE00/01: the developer's own skin file, 02: hand-made copies, 04/05: the DLC
// and gear copies, 06: gear tests, 07: Body Switch). A choice is kept by name, so a skin's ids may change between
// builds.
constexpr uint64_t kFirst = 0xACE0800000ull;
constexpr uint64_t kEnd = 0xACE1000000ull;
constexpr uint64_t kBlock = 0x10000ull;
constexpr uint64_t kShaderAt = 0x8000ull;
constexpr size_t kMaxSkins = static_cast<size_t>((kEnd - kFirst) / kBlock);
inline bool OurId(uint64_t id) { return id >= kFirst && id < kEnd; }

constexpr uint64_t kAlexiosLook = 0x7C19C4ECE2ull;     // ACD_CHM_PLA_Alexios_VisualMaster: what an Alexios replacer replaces
constexpr uint64_t kKassandraLook = 0x103E739C903ull;  // ACD_CHF_PLA_Kassandra_VisualMaster
constexpr size_t kMaxNameChars = 60;                   // a skin's name is cut here (as the skins list does)

// ---- The folder ----
struct SourceForge {
    std::wstring path;
    std::string rel;  // relative to the Mod skins folder (UTF-8), for the log
    uint64_t size = 0, time = 0;
};
struct Source {
    std::wstring name;  // the file's name without ".forge", or the folder's name
    bool folder = false;
    std::string why;    // not a skin at all (an archive, a folder without a .forge file): why ("" = may be one)
    bool ignore = false;  // not a skin and nothing to tell the player (another kind of file: a readme): the log only
    std::vector<SourceForge> forges;  // sorted by relative path
};
// The skins in the folder (sorted by name, case ignored). No folder = none.
std::vector<Source> Scan(const std::wstring& folder);
// One skin from a .forge file or a folder, as Scan reads it (DlcForgeTool). False = not there.
bool SourceAt(const std::wstring& path, Source& out);

// A name the skins list, the ini and the Mod Menu can hold (UTF-8): "=" -> "-", ";" -> ",", "[" -> "(", "]" -> ")",
// no control characters, no "#" in front (that is a heading), no "*" at the end (the Mod Menu marks a skin that can't
// wear gear so), spaces trimmed, cut at kMaxNameChars characters.
// `signs` = it had "=", ";", "[" or "]".
std::string CleanName(const std::wstring& name, bool& signs);
std::string Utf8(const std::wstring& w);
std::wstring Wide(const std::string& s);
// Two names the same, case ignored (any language).
bool SameName(const std::string& a, const std::string& b);

// The hero looks a skin's files hold. False = a file is not readable as a forge (why says which).
bool HeroLooks(const Source& s, std::vector<uint64_t>& looks, std::string& why);

// ---- The conversion ----
// Every file id of the game's forges (and every other forge of the game folder), for fresh ids and links.
class GameIds {
public:
    void Add(uint64_t id) { ids_.push_back(id); }
    void Seal();  // after the last Add
    bool Has(uint64_t id) const;
    size_t Size() const { return ids_.size(); }

private:
    std::vector<uint64_t> ids_;   // sorted, unique
    std::vector<uint64_t> bits_;  // a quick filter
};

struct Context {
    std::wstring game;          // the game folder (its Oodle)
    GameIds gameIds;
    std::vector<uint8_t> lookName;      // a look-only skin's name entry: the game's ACD_CHK_SHR_PLACEHOLDER_VisualLoader's
    std::vector<uint8_t> shaderName[2]; // a shader file's: a material template's (ACD_Tex1), a compiled shader's (ACD_CHS_Fabric)
    std::string namesWhy;               // why one of those is missing ("" = all there)
    bool ownKeys = true;        // each file's name entry gets a key of its own (as the DLC copies)
    // make_skins_forge.py's ids (DlcForgeTool's byte check): fresh ids from 0xACE0000000 and shader ids from
    // 0xACE0100000, one counter for all skins; else each skin from its own block.
    bool pythonIds = false;
    uint64_t next = 0, shaderNext = 0;
    std::unordered_set<uint64_t> taken;  // ids given out, and the mods' own object ids
    std::unordered_set<uint64_t> seen;   // the objects of the look-only skins so far
};
// The name entries above, from the game's DataPC_SharedGroup_00.forge and DataPC_ACD_Greece_DX11.forge ("" = not there).
void ReadNames(Context& ctx, const std::wstring& sharedGroup, const std::wstring& greece);
// Call once before the first Convert (pythonIds: the counters' start).
void Begin(Context& ctx);

struct OutFile {
    uint64_t id = 0;
    std::vector<uint8_t> data, name;  // the stored file, its name entry
};
struct Keep {
    uint64_t id = 0;
    uint32_t cls = 0;
    std::string label;
};
struct Converted {
    uint64_t look = 0;
    std::vector<OutFile> files;                      // in the forge's order
    std::map<uint64_t, std::vector<uint64_t>> loads; // load table entries: file id -> what the game loads with it
    std::vector<Keep> keeps;                          // the skin's shader files: loaded with it, never let go
    std::vector<std::string> report;                  // what was done, a line each
};
// One skin: the hero look `heroLook` of source `s`, as skin number `index` (its id block), named `name` (UTF-8; its
// ASCII letters go into the files' names: CharacterEditor_ModNN_<name>_VisualLoader, or make_skins_forge.py's
// HeroSwitch_<name>_... with pythonIds). Also checked: every file as make_skins_forge.py reads its own back (chunk
// checksums, its id first, no hero look named, no game object's id), and each look's links (01 01 <file id> in its
// look object) are to the game's files or the skin's own. False = left out (why says why, in words for the log);
// nothing in ctx changes then but the ids used.
bool Convert(const Source& s, uint64_t heroLook, size_t index, const std::string& name, Context& ctx, Converted& out,
             std::string& why);

}  // namespace modforge
