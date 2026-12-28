# Character Editor

Introducing a Character Editor for Odyssey. Swap between Alexios and Kassandra while playing. Wear NPC skins and modify them. Enable "Custom Alexios" and "Custom Kassandra" to create your own main characters instead. Change their hair style, hair color, eyes, height and build.

Use body sliders to create your own body presets with working physics. Configure the physics to your liking. Save your favorite presets and export them if you want to share them.

Customize your default dress or remove it completely. Change its model and colors. 

**For players: released on Nexus: [Character Editor](https://www.nexusmods.com/assassinscreedodyssey/mods/538)**

## Features

Change Kassandra's and Alexios's appearance in **Assassin's Creed Odyssey (Steam, version 1.5.6)** while the game is
running, using the **Mod Menu**. You can:

- Use another character's appearance as a skin, including a version that displays the currently equipped armour.
- Edit the face, hair, eyes, skin, and body on the Look page, with a close-up camera for detailed adjustments.
- Build a custom Kassandra or Alexios using the game's character options.
- Choose the dress and jewellery displayed with each armour set.
- Reshape the body with sliders, with support for bounce, armour that follows the body's shape, and body presets.
- Switch between Alexios and Kassandra on the same save while keeping your progress.
- Wear custom skin mods as separate skin entries: put them into `plugins\CharacterEditor\Mod skins\` instead of the game folder.

The plugin does not modify the game's original files. Appearance changes are applied in memory. Fate of Atlantis skins,
gear-compatible skins, mod skins, and fitted armour are assembled into a data file belonging to this mod on the player's PC.
Each save can retain its own appearance settings.

Character Editor is an `.asi` plugin for **Ultimate ASI Loader**. Its settings are stored in
`plugins\CharacterEditor.ini` and can be changed while the game is running through the Mod Menu, if installed.
Players should download the release archive from Nexus Mods; this GitHub repository contains the source code.

## Switching between heroes

The game's player data (`PlayerProgressionManager`, behind the pointer at exe+0x5B01C48 on 1.5.6) holds the hero in
use (+0xB0), Alexios (+0xB8) and Kassandra (+0xC0) as handles, and a list of per-hero progress objects
(`ProgressionPlayerData`, +0x44C, count in the dword at +0x454 >> 17), one per hero, each naming its hero at +0x18.
The game's own routine that the character choice uses (exe+0x2F1C500, found by its bytes) puts a hero into +0xB0 and
asks for a player reset: the character is rebuilt as the other hero at once (model, voice), using that hero's own
progress object.

To preserve progress, the plugin first swaps the heroes assigned to the two progress objects. It exchanges their
`+0x18` handles atomically, leaving reference counts unchanged, and then calls the game's routine. The player's
existing progress is therefore associated with the hero they switch to. Saving and loading preserves that
association, and the other hero's progress remains with its corresponding character.

The plugin refuses a switch and displays a message unless the player is in control. Switching is blocked in the
following situations:

- During a loading screen, or within 15 seconds after one starts. The delay is reduced to 5 seconds after control returns.
- While a game menu is open. The plugin tracks `OnEnterMenuEvent` and `OnExitMenuEvent`, including the Esc page.
- During a conversation, according to the game's own dialogue-state check exposed by the kit's `gamestates` module.
- Within 5 seconds of the previous switch.

Before switching, the plugin also validates the player-data class, confirms that both heroes are loaded, and checks
that exactly one progress object exists for each hero. When the Mod Menu is open during gameplay, its switch button
acts immediately. If a game menu is open, the request waits until the player returns to gameplay.

## Character skins

Each hero is built from an EntityBuilder record (Alexios 0x7C19C4ECA7, Kassandra 0x103E739C7D0). Its +0x64 points
to a one-item list holding the handle of the look it is built with (a BuildTable: the meshes, materials and outfit).
To dress a hero in a skin, the plugin writes the skin's look handle into that item (taking one handle reference) and,
for the hero in play, calls the switch routine with the same hero: the game rebuilds the player with the new look,
the same player reset a gear change asks for. The hero not in play wears it from their next switch. "Own look" puts
the hero's own look record back.

The skins are listed in `plugins\CharacterEditor\Skins.txt`, one `<look file id in hex> <name>` per line, under
`[Kassandra]`, `[Alexios]` or `[Both]` (lines before any section are for both): each hero's list holds that hero's
skins in file order, and a name is made unique within each hero's list (`Name (2)`). A `# <text>` line is a heading
of its section's heroes' lists (Mod Menu 1.1.0 draws it as a divider; it takes no number, and a heading with none
of a hero's skins under it is left out of that hero's list); a skin's name may not start with `#`. `tools\make_game_skins.py` writes
the list: the game's own characters (women for Kassandra, men for Alexios; named characters first, then the others,
each sorted by name) from the game's file index, then each DLC's characters in a part of their own ("Legacy of the
First Blade": the looks only `DataPC_3_dlc` holds; "Fate of Atlantis": the DLC skins recipe's characters (below), and
Persephone and Hades), named ones first again. A DLC part goes by the character, not the forge: the `DataPC_<n>_dlc`
forges are content packages of the base game too.
It leaves out other looks whose record is only in another world's own forges (`DataPC_ACD_<world>`, not Greece): the
game opens those only in that world, and in Greece a request for them is never answered. With `--pieces`
(`tools\look_pieces.tsv`) a look whose load chain is longer in its own world gets `keep` lines for the files that
only another world's PrefetchingFileInfos list to load with it, and a look needing such a file that no forge open in
Greece holds is left out.

The rebuild note (`plugins\CharacterEditor\Rebuilding.txt`, `<hero> <look> <name>`): written right before each skin
rebuild and removed when the game reports it finished. A note found at start means the game closed in between: when
that hero's choice is still that skin, the choice goes back to the own look (in `CharacterEditor.ini`) and a message says
why once the player has control, so a skin that crashes the game is not put on again at every start.

The crash note (`src/crashnote.cpp`): a first-in-line vectored exception handler, idle except for 5 seconds from each
skin rebuild or switch until the game reports the rebuild done, and from the start (or a return to the title screen,
or a loading screen) until 10 seconds after the player has control. While armed it writes the first exceptions in the game
(access violations and the like; another module's own exceptions get one short line, up to 4) to the log in full,
then 32 more one line each (the last line before the game closes is the crash): module + offset, the address
touched, the registers, the call chain
unwound from the modules' unwind data and the game addresses on the stack, then what each register and the stack's
first 32 words point at (a game handle shows as its object, its references and its file id). Its reads are checked
first (VirtualQuery), so writing the note never faults. It always lets the exception go on. The handles
come from the game's record lookup (find-or-create by file id; found by its bytes, with the record manager it is
called with), and a skin is used only while its record is loaded, of class BuildTable, with the expected file id.
Every 0.5 seconds while the player is in control, the plugin checks both heroes' list items and puts the chosen look back
when the game has reset one. The choice is kept by name in `CharacterEditor.ini` (`[Skins]` `AlexiosName`,
`KassandraName`); the numbers next to them are the Mod Menu's drop-downs, filled from `[KassandraSkins]` and
`[AlexiosSkins]`, which the plugin writes at each start (number n = the n-th skin of that hero's list).

A skin can only be equipped while its record is loaded, so the plugin loads the selected skin on demand. The plugin asks the game's
own loader for it: the load request the game uses when it streams records in (found by its bytes; it takes a priority,
the file id, an owner handle and a callback, and loads the record on a worker thread). Before asking, the plugin adds
a keep-loaded reference to the skin's handle (the game's keep-loaded lookup, the twin of the record lookup): the count
that keeps a record in memory, so the skin stays loaded after the request is done. Once the handle shows it loaded,
the skin goes on as above. The plugin acts on a new selection only after it has remained unchanged for 0.4 seconds. The Mod Menu's held-arrow
repeat interval is about 0.33 seconds, so this prevents the plugin from loading every skin passed while the player
holds an arrow, and a new look is not put on while the
game has not yet reported the last rebuild finished. A skin that no hero wants and no hero's list holds is let go once the game has reported
the rebuild that took it off as finished (`PlayerVisualSwapCompleteEvent`), plus 3 seconds, and never while a load
request for it is still out (it is let go once loaded, or 20 seconds after asking) (with no report in 15 seconds the
rebuild is taken as finished): the plugin drops its keep-loaded reference with the game's own release, and the game
may unload it. A skin's own shader pieces (a `MaterialTemplate` and its `CompiledMaterialTemplateContainer`, which
the game keeps loaded at all times for its own shaders) are files of their own, listed in the skins list as
`keep <file id> <class> for <look file id> <label>`: they are asked for with the skin, before it, and never let go
(letting the game unload a look that carried its own shader froze the game). The same lines name pieces of a game look
that its own world's files list to load with it (see `--pieces` above). A skin is put on only once all of its `keep`
pieces are loaded too. A request not done in 20 seconds is given
up (with a message) until the skin is chosen again or a loading screen has passed. Without the loader (not found:
another game version), only skins the game has loaded anyway can be worn.

## Fate of Atlantis skins

The game loads with a record the files that the serving forge's `PrefetchingFileInfos` table (file 0x91) lists for
it, not the files the record links to. The Fate of Atlantis characters' looks and many of their pieces are only in the
DLC worlds' own forges (`DataPC_ACD_Elysium`, `_Underworld`, `_Atlantis` in `dlc_32`..`dlc_34`), which the game opens
only in that world. So Character Editor copies them, on the player's PC, into a forge of the patch chain
(`DataPC_patch_NN.forge`), which the game has open everywhere:

- The recipe, `plugins\CharacterEditor\DlcSkins.txt` (written by `tools\make_dlc_recipe.py`), holds ids and file names
  only: per skin its hero, part and look; per copy its new id, the game's id, class and forge and the game ids of the
  copies it links; per copy its load line (its PrefetchingFileInfos entry); and the gear skins (below). The new ids are Character Editor's own
  (0xACE0400000 up; `tools\dlc_ids.tsv` keeps them stable), not the game's: Greece's shared character tables already
  list DLC options by id, so copies under the game's ids would become options for Greek characters.
- The maker (`src\dlcforge.cpp`): per copy, the record as stored in the forge that serves it now (the last patch forge
  before Character Editor's that holds it, else the last `DataPC_SharedGroup_00` patch, else the recipe's forge), with every
  8-byte occurrence of a copied game id replaced by the copy's id. Chunks that change are stored uncompressed, the
  others copied as stored; Oodle chunks are decoded with the game's own `oo2core_4_win64.dll`, LZ4 and LZO1X in code.
  Each copy gets a name key of its own (the name entry's +4..+0B, unique to every file of the game: FNV-1a 64 of a
  fixed salt, `kKeySalt`, + the copy's id), as no two of the game's files share one.
  A copy fails if its forge or record is missing (no DLC) or it lacks its own id or a link it must hold; a copy that
  links a failed one fails too, and a skin whose look failed is left out of the lists. The forge: `DataPC_patch_01`'s
  header and GlobalMetaFile, the previous chain forge's load table plus the copies' load lines, then the copies. It is
  read back before it replaces the old one. `tools\build_dlc_forge.py` is the reference: `DlcForgeTool.exe` (built
  with the plugin, not shipped) runs the maker outside the game and gives the same bytes.
- When (`src\dlcskins.cpp`): the exported `InitializeASI`, which Ultimate ASI Loader calls right after loading the
  plugin on the game's main thread, before the game opens its forges, and the plugin's start-up thread both call one
  `std::call_once`: whichever comes first makes the forge and the other waits for it. The game starts twice (a short
  launcher copy first), so the launcher copy makes it and the game finds it made. It is made again only when its
  fingerprint changes (the maker's version, the recipe, and every forge of the game folder and its `dlc_NN` folders:
  name, size, time; kept in `plugins\CharacterEditor\DlcSkins.ini`, with a report in `DlcSkins.log`), and not while the
  game has its forges open. Character Editor's forge is the patch forge that holds ids of its range (every one it
  makes has a small marker record, `CharacterEditor_Forge`, 0xACE05FFFF0, never loaded), wherever it is: it keeps its number while every number before it is there, else it moves to the first free one.
  No other file is ever written.

## Mod skins

A skin mod is made for the game folder: its forge replaces a hero's own look, so the hero always wears it. Put into
`plugins\CharacterEditor\Mod skins\` instead, it becomes a skin of its own, chosen in the lists and loaded on demand
like the others, and the hero's own look stays the game's:

- What a skin is: a `.forge` directly in the folder is one skin named after the file (`Bronze Huntress.forge`: "Bronze Huntress");
  a folder is one skin named after the folder, made from every `.forge` in it and its sub-folders, whatever their names
  (at most 64). The hero look its files hold (Kassandra `0x103E739C903`, Alexios `0x7C19C4ECE2`) says whose list it
  joins; files holding both give a skin for each. An archive (`.zip`, `.7z`, `.rar`) is left out (to be unpacked
  first); other files are ignored.
- Names: up to 60 letters, in any language. The skins lists are UTF-8 and `CharacterEditor.ini` is UTF-16 (an ini
  saved in another form is turned into UTF-16 at start, every line kept, the old file kept as
  `CharacterEditor.ini.before-utf16`). The messages draw letters their font lacks from Segoe UI (the kit's overlay).
  `=` `;` `[` `]` cannot be in a Mod Menu name: they become `-` `,` `(` `)`; a leading `#` and spaces and a trailing
  `*` go. A name another skin of that hero already has (in `Skins.txt`, "Own look" or an earlier mod skin, case
  ignored) is left out.
- The conversion (`src\modforge.cpp`): the hero look and every record of the mod it links, breadth first (a record is
  linked when its 8-byte id is in the other's decoded data), each under a new id of Character Editor's (0xACE0800000
  up, 0x10000 per skin, its shader files from +0x8000), with the object ids inside them and its own name key. Object ids
  that are the game's or an earlier skin's get new ones too. A file holding shader objects (`MaterialTemplate`
  0xBCFB3C7A, `CompiledMaterialTemplateContainer` 0x7AF98A66) has them split into files of their own, listed as `keep`
  lines (see "Character skins": the game must never unload them). Each new file gets its load line (the records of the
  skin it links, then the game's).
- Checks before it goes in: the stored chunks' checksums, the look naming itself, no id of a hero look left in any
  file, every file's first object its own, and every link of the look's BuildTable a game file or one of the skin's
  own (a mod made for another mod's files would show the character with pieces missing). A mod failing one is left
  out.
- When: with the DLC skins (above), into the same forge. The folder's entries, their files' names, sizes and times and
  `Skins.txt` (for the names) are part of the fingerprint, so adding, removing or changing a mod makes the forge again
  at the next start. `plugins\CharacterEditor\ModSkins.txt` lists the skins made, in the skins list's form
  (`[Alexios]` / `[Kassandra]`, a "Mod skins" heading, `keep` lines), and the skins list is read with it after
  `Skins.txt`. What was left out is in `DlcSkins.log` with why, and the player gets one message naming the skins made,
  those left out and those renamed. Mod skins have no gear version (marked * in the lists).
- The mod's files are only read, never changed or moved.
- `DlcForgeTool.exe - --mod-skin NAME=<.forge or folder> --python-ids` writes the same files, byte for byte, as the skins
  forge script `make_skins_forge.py --on-demand --skin NAME=...` for the same mods (checked with four skin mods,
  alone and together).

## Character skins that wear the gear

A hero's own look (Kassandra `0x103E739C903`, Alexios `0x7C19C4ECE2`) is one row of links: `<hero>_Body` (the body
mesh plus the holster, quiver, weapon addon, arrow holder and camera target), `ACD_CHM_MER_ArmorItems_Selector` and
`<hero>_Outfit` (these two show the equipped gear), and `<hero>_Head` (head and hair). A game character's look links
its body template, its `*_Outfit` and one tag list (`*_BuildTags*`): sub-lists of tags that pick its body, face, hair
and clothes from the game's shared tables. A skin's gear version is made from links only, no bytes are written:

- a copy of the hero's look with `<hero>_Body` pointed at the character's look without its outfit, and `<hero>_Head`
  at a copy of `<hero>_Body` without its body mesh (one per hero: it keeps the holster and the rest);
- the character's look without its outfit: a copy with its `*_Outfit` link off and its tag list pointed at a copy
  without the sub-lists that hold only clothing tags (clothing slots, fabric, metal and leather, patterns: kept, they
  pick pieces from the same tables the gear uses, so a helmet became the character's circlet); a kept sub-list that
  links meshes named as clothing or jewellery (Aspasia's necklace, rings, bracelets, vambraces) is a copy with those
  links off; hair, head and body meshes stay.
- Sub-lists are judged by their tags and the tags of every tag list they link, however deep (the mercenaries'
  `Outfit_Rank` and `ColorVisualSet` lists hold only links). Clothing names are matched ignoring case (`HeadWear_`).
  A sub-list that holds clothing tags and also the character's own (hair, face, body, skin dirt) is copied with each
  clothing tag field (type `8E6932B3` + tag, 8 bytes) replaced by `HeroSwitch_NoTag` (CRC32 of the name, from the mod's development name: no table
  lists it), and its linked lists treated the same; the makers replace these 8-byte values as they replace ids.
- No gear version: looks on the big body (`ACD_CHB_TPL_TEMPLATE_Body`: the heroes' gear is not made for it), looks
  without one `*_Outfit` link and one tag list, and the Sailor (a random crew at each build). In the Mod Menu's lists
  such a skin's name ends with ` *` (`settings::kNoGearMark`); the remembered name never has it.
- A gear skin keeps its own hair under helmets and hoods: the helmet's hair state (`PLA_Hair_Set_*`, from
  `ACD_CHM_MER_ArmorItems_SlotHead`) is read only by the heroes' own hair. Gear copies are named `HS_` + the game's
  name.
- No gear version for a look on the hero's own body (`<hero>*_Body`: Deimos, the lab experiments): with gear it is the
  hero.
- Fate of Atlantis skins: the gear version is made from the game records their DLC copy is made from, and each copy
  also links what that DLC copy links, so it reaches only records open in Greece.

`tools\make_gear_recipe.py` writes these as `own` lines of the DLC skins recipe (a copy changed only by its own
`<old>=<new>` links, `0` = off, never by the DLC copies' ids; ids from 0xACE0500000, kept stable in
`tools\gear_ids.tsv`) plus `gear <hero> <skin look> <gear look>` lines, for each of the game's characters in the
skins list that has one `*_Outfit` link and one tag list. The maker builds them into the same forge as the Fate of
Atlantis skins. In the plugin each made gear version is an entry of the skins list in no hero's list, worn in place
of its skin while the hero's `[Skins] AlexiosGear` / `KassandraGear` is 1, loaded and let go like any skin.

## Look page

A skin's look is built from tags (a head shape, a hair style, colours...) kept in its tag lists (BuildTable records,
`*_BuildTags_Body`). While a list is loaded, its record object +0x10 points to a block whose +0x48 points to the
list's tag set: 16-byte references side by side, each {pointer to the tag's entry in the game's tag dictionary, u64
tag}. An option is put on by pointing every reference of its group (every head-shape reference for a head...) at the
chosen tag's entry, both halves, then rebuilding the player with the switch's own rebuild. The game follows the
pointer, so the tag half alone does nothing. Only what the set already has can change, and the shared tables every
character uses are never touched.

`plugins\CharacterEditor\Look.txt` (`tools\make_look_data.py`: tag names and ids only) lists the groups, their
options (heads and hair styles for women's or men's bodies) and each skin look's tag lists. The page's lists are
written into `CharacterEditor.ini` for the skin worn (`[LookHead]`...: "Skin's default" first), its values into
`[Look]`, and each skin's choices into `[Look: <skin name>]` as tag names, so they survive list changes.

Skin marks are the game's skin presets, the `SkinProperties_<nn>` tags of `ACD_CHS_SHR_SkinProperties` (the Isu skin, Tartarus ash and plague, a corpse's skin, wounds, scars and tattoos), set like any other tag. Some are offered for one body only: the scars and arm tattoos are men's meshes, and each body has its own Isu skin. A face whose look ignores skin colour (Kassandra's, Juno's, Layla's) keeps its own colour under them.

**Close-up camera** (`src/lookcam.cpp`): the Mod Menu's `ModMenu_ShownPage` (API version 2) says when the Look page
is shown during play. The camera's place is data, one `IdealOffsetData` object per camera situation (kit `camdata`),
12 points each, the game's curve by the camera's tilt. The close-up writes one place, (0, -0.98, 0.05), into all 12
points of every object (so tilting can't bring the camera into the hero) and puts back exactly the numbers it found
afterwards. It takes the kit's camera hold first (`camhold`), so the Third Person Camera Editor (0.2.0+) leaves the
camera alone meanwhile; with an older Camera Editor there is no close-up.

## Custom heroes

The hero's own look (`_VisualMaster`) links their body, outfit, head and the armour selector. While the game runs,
two links are pointed elsewhere: the body link at the game's template body
(`ACD_CH?_SHR_PLACEHOLDER_VisualLoader`, built from a tag list) and the head link at the heroes' hair table
(`ACD_CHS_PLA_HairTypes`: hair under helmets). The Look page then edits the template's tag list, height included
(the template's `BodySize` tags). The links are put back when the setting (`[Skins] KassandraCustom`,
`AlexiosCustom`) is off or the hero wears a skin. Only the heroes' own look lists hold the template.

## Clothes page

The game picks the dress with a rule table, `ACD_CHM_MER_ArmorItems_SlotTorso_DressTags` (per torso item a
`Dress_<n>` and a version), and the jewellery with `ACD_CHM_MER_ArmorItems_SlotHead` (per head item a `Vanity_<n>`).
The tables stay loaded and hold their tags as references, like the Look page's; the plugin rewrites them in memory
and rebuilds the hero. Both heroes build their pieces from the men's tables; for a women's dress or piece of
jewellery, Kassandra's outfit's link is pointed at the women's master (`ACD_CHF_Dress_MASTER`,
`ACD_CHF_Vanity_MASTER`). Only the hero in play's choices are in memory; a switch puts the other's on before the
game rebuilds the hero. The tables are shared with the mercenaries, so one built while a choice is on wears it too.
The dress lists are `src\dress_list.h` (`tools\make_dress_list.py`). `[Clothes] ShowNsfwDresses` decides which choices the lists show: off, both heroes' two "None" choices and Kassandra's revealing or clipping dresses are left out. A dress is kept by its name (`[Clothes] KassandraDressName`, `AlexiosDressName`) as well as its place, so a choice survives the list changing.

The dress colour: ready-made sets replace the heroes' own set in `ACD_CHS_PLA_AlexiosKassandra_ColorSets`; a single
colour writes a number of the character shader's 128-colour palette, and a brightness, into the rows of the heroes'
colour set (`..._ColorSets_Customs_Variations`). The options come from `src\colour_tags.h`
(`tools\make_colour_tags.py`).

## Per-save appearance settings

`CharacterEditor.ini` stays the file the Mod Menu reads and writes. When the game writes a save, the save's part of
it (each hero's skin and gear switch, custom switch, dress and jewellery, and every skin's Look choices) is copied
into `plugins\CharacterEditor\Saves\<slot>.ini`; when the game loads a save, that file's values go back into
`CharacterEditor.ini`. Which save was loaded or written comes from the kit's `saves` module (Ubisoft Connect's save
calls, observed and passed through). A save with no file keeps the choices in use. `[General] SavesKeepChoices=0`
shares one set between all saves.

## Body shaping, bounce, and fitted armour

- Shapes (`src\shapes.cpp`): each frame the game turns every bone's pose into the matrices a mesh is skinned with, in
  one routine (found by a byte pattern). Character Editor lets it fill them, then, for a pose object it shapes, changes
  the matrices of a few helper ("muscle") bones: the vertices they carry are first stretched in the body's rest pose
  (away from a centre point or line, per slider), then posed as usual. So the body and everything worn change alike,
  at every level of detail. "Breast shape" moves part of the breasts' forward stretch into a push of the whole breast,
  with more spread up, down and outward. The hero's pose objects are found from the character; "Every woman" shapes
  every pose object the game skins a women's body mesh with (and what she wears). Skirts' cloth bones (not the
  skeleton's) are changed the way the skin under them is (`src\cloth_grid.h`: per 5 cm cell, the skin's share on each
  hip, thigh, knee, shin and belly bone).
- Bounce (`src\bounce.cpp`): a damped spring per helper bone follows the bone's posed place carried into the world, so
  running, jumping and turning move it; its lag, soft-limited per direction, is added to that bone's skinning matrix. `[Bounce] On` and `[AlexiosBounce] On` ("Physics on") stop it per hero, keeping the bounce settings.
- Armour that follows (`src\armourfit.cpp`): gear is tied to the skeleton's main bones, not the helper bones the sliders
  move, so it would not grow. When the forge is made (above), each mesh of `plugins\CharacterEditor\ArmourFit.txt`
  (ids and file names only, written by `tools\retie\make_fit_recipe.py`) is read as the game serves it now and re-tied
  to Kassandra's body: each gear point near the body takes the body's bone ties there (blended from the 4 nearest body
  points, fading back to its own ties from 4 to 7 cm away; points half or more on cloth bones, or where the body uses bones the gear lacks, keep theirs), and a breast cup
  takes at least the strongest breast tie of the skin above it, so it holds the breast as a whole. Only the skin
  stream's bytes change; the record keeps the game's id, so it stands in for the game's (or a mod's) copy while the
  forge is there. The idea is Dynamic Clipping Fix's bone weight matching (our own code). `ArmourFitTool.exe` (built
  with the plugin, not shipped) compares the fit with the Python reference, `tools\retie\retie.py`.
- Body presets (`src\bodysettings.cpp`): sections of `CharacterEditor.ini`; Export writes one as a file of its own in
  `plugins\CharacterEditor\BodyPresets\`, and files there are added at the next start (each read once, by its time).

## Eagle behaviour

When the hero stops, the eagle waits a random time between two numbers of the game's `FalconrySettings` (+0x110 =
10 seconds, +0x114 = 20 seconds), then lands on the hero's hand. `[Extras] EagleLands=0` writes a very long wait to both, in
memory only; on writes the game's numbers back.

## Building from source

Visual Studio 2022 (C++20) and CMake. The shared code is the ACO Mod Kit, in `kit\`.

```powershell
scripts\fetch-deps.ps1
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

`scripts\install.ps1` copies the plugin, its Mod Menu page, the DLC skins recipe, the Look page's data and the armour
fit list into the game, and the body presets unless files of the same name are already there;
`scripts\make-release.ps1` builds the release zip (with `data\CharacterEditor\Skins.txt`, `DlcSkins.txt`, `Look.txt`,
`ArmourFit.txt` and the body presets in `data\CharacterEditor\BodyPresets\`). `build\Release\DlcForgeTool.exe` is for
development: it builds the forge outside the game (`--fit ArmourFit.txt` for the armour fit); `ArmourFitTool.exe`
checks the armour fit.

The scripts that made the data files (the `tools\` files named above) are not part of this repository; the files they
made are, in `data\`.

## Licence

MIT (`LICENSE`). Built with Dear ImGui (MIT) and MinHook (BSD 2-clause).
