#pragma once
#include <cstdint>
#include <vector>

// Body shape sliders: bigger or smaller breasts, butt, arms, thighs, calves, forearms,
// shoulders, stomach, waist and hips, live, on every mesh a
// character wears (body, gear, every level of detail): on the hero (Kassandra and Alexios, each with their own
// values), and optionally on every woman (Kassandra's values).
//
// How. Each frame the game turns every bone's pose into the matrix the graphics card skins a mesh with: one routine
// (exe+0xC0637E0, Steam 1.5.6) gets the mesh's bone list (each bone's inverse bind matrix + its id), the character's
// pose object and the buffer to fill (one float3x4 per bone). This mod lets the game fill it, then, if the pose
// object is one to shape, changes the matrices of a few helper ("muscle") bones: each vertex those bones carry is
// first moved in the body's rest pose (stretched away from a centre point or line) and then posed as usual. For the hero
// it also adds the bounce's moves (bounce.h) to its spring bones. A bone that is not the skeleton's (a skirt's cloth
// bone) is changed the way her skin under it is (cloth_grid.h, SetSkirtsFollow). Nothing in the game's files or shared data changes.
//
// Whose. The hero: her pose objects (character +0x158 -> +0x158; the game takes turns with two). Every woman: men and
// women share one skeleton (the same 106 bones, the same rest places), so the bones can't tell; but a women's body
// mesh can: a pose object the game skins one of those meshes with is a woman's, and so is everything she wears
// (remembered a moment, kFemaleForgetMs).
namespace shapes {

enum Slider { Breasts, Butt, Arms, Thighs, Calves, Forearms, Shoulders, Stomach, Waist, Hips, kSliders };
// Each slider's name, for the log (Slider order).
const char* SliderName(int slider);

// Finds and hooks the game's routine. False = off (logged).
bool Install();
// One hero's sliders (hero: 1 Alexios, 2 Kassandra; 1 = as the game made the body), breast shape (0 = pointy: stretched
// from the chest wall, 1 = round: pushed forward and spread) and switch; with Kassandra's, whether every woman is shaped
// too (with hers). Any thread.
void Set(int hero, bool on, const float (&values)[kSliders], float breastRound, bool everyWoman);
// Skirts and dresses: how much their cloth bones (a mesh's bones that are not the skeleton's) grow with the butt, hips
// and thighs under them, and bounce with them (0 = not at all, 1 = as much as her skin there). Any thread.
void SetSkirtsFollow(float amount);
// Whether a chest armour (armour_meshes.h: a torso piece that covers the breasts) was skinned on the hero a moment
// ago (kArmourForgetMs). Any thread.
bool InChestArmour();
// Every frame on the render thread: the hero's pose objects (`character` = the player's character entity, 0 =
// none), and once a second the women's body meshes the game has loaded.
void Frame(uintptr_t character, int hero);
// For the log: skinning calls changed since the last call (the hero's, other women's) and the women remembered now.
void TakeCounts(unsigned& hero, unsigned& women, int& womenNow);
// For the log: the skinning space's turn measures since the last call (fitting, not fitting) and the latest one's turn
// about the vertical (degrees; false = none yet).
bool TakeTurn(unsigned& fits, unsigned& misses, float& yawDeg);

}  // namespace shapes
