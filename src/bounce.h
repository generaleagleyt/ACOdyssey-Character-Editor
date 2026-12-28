#pragma once
#include <cstdint>

// Breast, butt and tummy bounce: a small damped spring per bone that lags behind the body as
// the hero moves in the world, and springs back. Kassandra and Alexios each have their own settings and tuning (his
// chest and butt are firmer).
//
// Why our own. The heroes' bodies have no secondary motion at all (recorded live: her breast bones move only with
// the animation). The skin mods that bounce do it with an add-on skeleton: one bone 12 cm in front of the
// chest on two ball joints (D835BD55), which the heroes' meshes have no weights for.
//
// How. Once a frame (render thread) the spring follows an anchor: the helper bone's posed place (the pose array,
// model space) carried into the world by the character's world matrix, so running, jumping, landing and turning all
// move it. The spring's lag (metres, the world turned back into model axes) is scaled and soft-limited per direction
// (up, down, sideways, away from the body, into it: the breasts move mostly up and down, as in Skyrim's CBPC and
// Shape Physics) and handed to the skinning hook (shapes.cpp), which adds it to that bone's skinning matrix after the
// game made it: the vertices the bone carries move with it, on the body and on everything worn. A bone can move some
// of its vertices more than others (a falloff over the rest pose: the hip helpers carry the butt AND the front of the
// thigh, so only the back moves; a breast's tip moves more than its base). Nothing in the game's files changes.
namespace bounce {

enum Group { Breasts, Butt, Tummy, kGroups };  // Breasts = Alexios's chest
constexpr int kMaxBones = 10;
constexpr int kHeroes = 3;  // heroes::Hero: 0 none, 1 Alexios, 2 Kassandra

// What the skinning hook adds: per bone, a move d in model space (metres; the hook turns it into the skinning
// matrices' space), times each vertex's share of it: c + n.p (p = the vertex in the rest pose; c = 1, n = 0: all).
struct Offsets {
    int n = 0;
    uint32_t bone[kMaxBones] = {};
    float d[kMaxBones][3] = {};
    float c[kMaxBones] = {};
    float nrm[kMaxBones][3] = {};
};

// One hero's settings ([Bounce] for Kassandra, [AlexiosBounce] for Alexios), per group: the strength (0 = off, 1 =
// normal), how firm (1 = normal, higher = quicker, smaller bounces) and how quickly a bounce settles (the damping
// ratio: 0.05 keeps wobbling, 1 = no wobble); whether the butt bounce moves the cheeks only (the falloff) or the hip
// helpers whole (the tops of the thighs too), and with cheeks only, the thighs' share (0.15 = 15% of the cheeks); the
// breasts' up-and-down and sideways bounce (1 = as tuned); and how much bigger means heavier (0 = not at all, 1 =
// a bigger part, by its shape slider in `size`, swings slower and further); and how much of the breasts' bounce is left
// in a chest armour (eased in and out over kArmourEaseSeconds when one is put on or taken off).
struct Tuning {
    float strength[kGroups] = {};
    float firmness[kGroups] = {1.0f, 1.0f, 1.0f};
    float settling[kGroups] = {0.3f, 0.3f, 0.3f};
    bool buttCheeksOnly = true;
    float buttThighs = 0;
    float upDown = 1.0f, sideways = 1.0f;
    float sizeWeight = 1.0f;
    float inArmour = 1.0f;  // the breasts' bounce while a chest armour covers them (shapes::InChestArmour), 1 = as without
    float size[kGroups] = {1.0f, 1.0f, 1.0f};
    bool on = true;  // false: no bounce at all, the values above kept (the body page's "Physics on")
};
// Any thread.
void Set(int hero, const Tuning& t);
// Once a frame, render thread: the hero's character entity and which hero it is (0 = none: the springs rest).
void Frame(uintptr_t character, int hero);
// The skinning hook (any thread): the latest moves, or nullptr (nothing to add).
const Offsets* Current();
// Which of the four bones the skinning hook measures its space with `bone` is, or -1 (the belly's spring isn't one).
enum Role { RightBreast, LeftBreast, RightHip, LeftHip, kRoles };
int SpringRole(uint32_t bone);

// For the log: since the last call.
struct Stats {
    unsigned frames = 0, repeats = 0, resets = 0;
    float maxLag[kGroups] = {}, maxMove[kGroups] = {};  // metres
    float breastRms[3] = {};                            // the breasts' lag, root mean square: up/down, sideways, out/in
    bool world = false;                                 // the character's world matrix was used
    float headingDeg = 0;                               // the hero's heading in the world now (the world matrix's x axis)
    int hero = 0;
};
Stats TakeStats();

}  // namespace bounce
