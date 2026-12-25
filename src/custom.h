#pragma once
// Custom heroes (0.5.0): Kassandra or Alexios as a character the player builds on the Look page (face, hair, eyes,
// skin, body, height), still wearing their gear, dresses and weapons.
//
// How (live test 2026-12-23). The hero's own look
// (_VisualMaster) links their body, outfit, head and the armour selector (links.h: the list of links). Two links are
// pointed elsewhere while the game runs, as the Kassandra Customizer's "template body" does in the game's files:
// the body link at the game's template body (ACD_CH?_SHR_PLACEHOLDER_VisualLoader, built from a tag list) and the
// head link at the heroes' hair table (ACD_CHS_PLA_HairTypes, hair under helmets). The template body's own outfit
// link is pointed away too (its women's or men's tables would add clothes of their own beside the hero's: 2026-12-24).
// The Look page then edits the template's tag list (editor.cpp: the custom hero's page). Nothing in the game's files
// is changed; the links are put back when the setting is off or the hero wears a skin.
#include <string>

#include "heroes.h"

namespace custom {

// The settings ([Skins] KassandraCustom, AlexiosCustom): whether each hero's own look is the custom one.
void Set(bool alexios, bool kassandra);
// The hero is to look custom: the setting is on and the hero wears their own look (no skin chosen).
bool Wanted(heroes::Hero h);
// The hero's links point at the template now.
bool Applied(heroes::Hero h);
// The template tag list the hero's custom look is built from (the Look page's list), and the page's name for it.
unsigned long long Tags(heroes::Hero h);
std::string Name(heroes::Hero h);
// Every frame on the render thread. When `allowed`, points the links of each hero who is to look custom (and puts
// back the others'); the hero in use is rebuilt to show a change. Returns a message ("" = none).
std::string Frame(bool allowed, bool& rebuilt);
// After each loading screen: a hero whose links couldn't be found is tried again.
void AfterLoadingScreen();
void LogState(const char* why);

}  // namespace custom
