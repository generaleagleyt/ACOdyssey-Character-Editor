#include <windows.h>

#include <cstdint>
#include "shapes.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "MinHook.h"
#include "bounce.h"
#include "camdata.h"
#include "armour_meshes.h"
#include "cloth_grid.h"
#include "skins.h"
#include "log.h"
#include "sigscan.h"

namespace shapes {
namespace {

// ---- Knobs: the game's data (Steam 1.5.6; live 2026-12-24) ----------------------------------------------------------
// The routine that fills a mesh's skinning matrices: (unused, &{bone list, count << 17}, bone map (u16), pose object
// (+0x158 = the pose array), uniform scale (float), out: one float3x4 per bone). It picks one of four workers by the
// scale and the pose object's +0x10 offset (nothing else calls them). Checked against the game's exe: one match.
constexpr const char* kSigSkinning =
    "55 48 8D 6C 24 B9 48 81 EC 90 00 00 00 48 8B 05 ?? ?? ?? ?? 48 31 E0 48 89 45 37 8B 42 08 41 BA 00 01 00 00 48 8B 12 "
    "C1 E8 11 44 39 D0 44 0F 46 D0 4D 85 C9";
constexpr int kMaxBones = 0x100;        // the routine fills at most this many
constexpr int kCountShift = 17;         // the bone list's count word >> 17 = its count
constexpr size_t kBoneEntry = 0x50;     // a bone list entry: inverse bind matrix (0x40 bytes), then...
constexpr size_t kBoneId = 0x40;        // ...the bone's id (u32)
constexpr size_t kOutEntry = 0x30;      // out: one float3x4 (3 columns of 4 floats) per bone
constexpr uintptr_t kCharacterPose = 0x158;  // character +0x158 -> holder +0x158 -> the pose object now
constexpr uintptr_t kHolderPose = 0x158;
constexpr uintptr_t kPoseArray = 0x158;      // a pose object +0x158: the pose array (position x y z w, then quaternion)
constexpr size_t kPoseEntry = 0x20;
constexpr uintptr_t kMeshBoneList = 0x84;    // a Mesh object: +0x84 (unaligned) = its bone list
constexpr uint32_t kMeshClass = 0x415D9568;  // CRC32("Mesh")

// The game's women's body meshes (record ids): the NPC body (every woman NPC, and the template body Character Editor's
// custom heroes wear; body replacer mods replace it under these ids) and Kassandra's own. Others (unique characters,
// skins with a body of their own) are not shaped by "every woman" unless listed here.
constexpr unsigned long long kWomenBodies[] = {
    0x78D8852C4Aull, 0x141F5D46C2Full, 0x141F5D46C36ull, 0x141F5D46C3Eull, 0x141F5D46C46ull,  // ACD_CHF_SHR_A01_Body_LOD0-4
    0x104280E4653ull, 0x18482B71630ull,                                                          // Kassandra's LOD0, LOD1
};
constexpr int kMaxArmourLists = static_cast<int>(sizeof armourmeshes::kIds / sizeof armourmeshes::kIds[0]);  // all of them
constexpr ULONGLONG kArmourRefreshMs = 1000;  // how often the loaded ones' bone lists are looked up again
constexpr uint32_t kArmourForgetMs = 500;     // a chest armour not skinned on the hero this long is off
constexpr int kMaxWomenMeshes = 48;          // women's body meshes followed at most
constexpr ULONGLONG kWomenRefreshMs = 1000;  // how often their bone lists are looked up again
constexpr int kFemaleSlots = 128;            // women's pose objects remembered at once
constexpr uint32_t kFemaleForgetMs = 2000;   // a pose object not seen with a women's body this long is forgotten

// ---- Tuning: which bones each slider moves, and how (the body's rest pose, metres: +x her left, -y forward, z up) ----
// The bones are the body's helper bones (every body and its gear use the same ones, women's and men's). A slider at
// value v moves the vertices a bone carries in the rest pose, before the game poses them, in one of two ways:
// - `axis` all 0: stretched away from `centre`, per model axis by 1 + (v - 1) * k * strength (k = 0: that axis stays);
// - `axis` given: widened away from the line through `centre` along `axis` by 1 + (v - 1) * strength (along the line
//   nothing changes).
// A bone two sliders move gets both changes, in this list's order. Measured on Kassandra's vanilla LOD0 (Knowledge
// Library, "Body shapes"): each bone's place, the vertices it carries, their centre and long axis.
struct BoneShape {
    uint32_t bone;
    float centre[3];
    float k[3];
    float axis[3];
    float strength;
    Slider slider;
};
constexpr BoneShape kBones[] = {
    // Breasts: their helpers carry at most ~36% of a breast vertex (the spine carries the rest): forward fully,
    // half as much wider and taller. Centre: the chest wall behind each breast. Game test: works well up to 3.
    {0xD25153F7u, {-0.10f, -0.02f, 1.41f}, {0.5f, 1.0f, 0.5f}, {}, 1.0f, Breasts},  // right breast
    {0x16FF9F56u, {0.10f, -0.02f, 1.41f}, {0.5f, 1.0f, 0.5f}, {}, 1.0f, Breasts},   // left breast
    // Butt: no bone of its own: ~55% of it rides on the hip helpers at the leg roots, ~19% on the hips, ~14% on the
    // thigh bones. Pushing only the helpers back sheared it (game test: odd from ~1.6), so the hips and thigh bones
    // follow more weakly; backwards, a little wider and a little lower. Centres in front of the body, so the belly
    // and the front of the thighs barely move.
    {0xD6C5A49Du, {-0.10f, -0.06f, 0.98f}, {0.35f, 1.0f, 0.15f}, {}, 1.0f, Butt},  // right hip helper
    {0x9608010Fu, {0.10f, -0.06f, 0.98f}, {0.35f, 1.0f, 0.15f}, {}, 1.0f, Butt},   // left hip helper
    {0xDED10611u, {0.0f, -0.14f, 0.95f}, {0.1f, 1.0f, 0.0f}, {}, 0.35f, Butt},     // hips
    {0x757F1291u, {-0.09f, -0.06f, 0.95f}, {0.15f, 1.0f, 0.0f}, {}, 0.3f, Butt},   // right thigh bone
    {0x176183F0u, {0.09f, -0.06f, 0.95f}, {0.15f, 1.0f, 0.0f}, {}, 0.3f, Butt},    // left thigh bone
    // Arms: the biceps helpers (two per arm, both at the shoulder; they carry the top of the upper arm, up to ~34%),
    // widened around the arm's line (the rest pose holds the arms out and down). Game test: works well.
    {0x2CD4956Bu, {-0.273f, 0.021f, 1.341f}, {}, {-0.63f, 0.04f, -0.77f}, 1.0f, Arms},  // right biceps
    {0x9CB84634u, {-0.273f, 0.021f, 1.341f}, {}, {-0.63f, 0.04f, -0.77f}, 1.0f, Arms},
    {0x1058F55Du, {0.272f, 0.021f, 1.340f}, {}, {0.63f, 0.04f, -0.77f}, 1.0f, Arms},  // left biceps
    {0x3DAD7B86u, {0.272f, 0.021f, 1.340f}, {}, {0.63f, 0.04f, -0.77f}, 1.0f, Arms},
    // Thighs: widened around each thigh's line (the centres of its flesh at 0.79 and 0.63 m): the thigh bone (~52%
    // of the middle of the thigh), the hip helper (~55% of its top), the helper at its back, the knee helper (~20% of
    // its lower part) half as much, so the knee changes less. Live preview 2026-12-24 at 1.5.
    {0x757F1291u, {-0.081f, 0.024f, 0.708f}, {}, {0.038f, 0.06f, 0.998f}, 1.0f, Thighs},  // right thigh bone
    {0xD6C5A49Du, {-0.081f, 0.024f, 0.708f}, {}, {0.038f, 0.06f, 0.998f}, 1.0f, Thighs},  // right hip helper
    {0xD8E7EC42u, {-0.081f, 0.024f, 0.708f}, {}, {0.038f, 0.06f, 0.998f}, 1.0f, Thighs},  // right back of thigh
    {0xC2CF6C69u, {-0.081f, 0.024f, 0.708f}, {}, {0.038f, 0.06f, 0.998f}, 0.5f, Thighs},  // right knee helper
    {0x176183F0u, {0.081f, 0.024f, 0.708f}, {}, {-0.038f, 0.06f, 0.997f}, 1.0f, Thighs},  // left thigh bone
    {0x9608010Fu, {0.081f, 0.024f, 0.708f}, {}, {-0.038f, 0.06f, 0.997f}, 1.0f, Thighs},  // left hip helper
    {0xA96BC4D4u, {0.081f, 0.024f, 0.708f}, {}, {-0.038f, 0.06f, 0.997f}, 1.0f, Thighs},  // left back of thigh
    {0xF045126Du, {0.081f, 0.024f, 0.708f}, {}, {-0.038f, 0.06f, 0.997f}, 0.5f, Thighs},  // left knee helper
    // Calves: the shin bones carry the whole lower leg (84-94%; no calf helper), so the lower leg is widened around a
    // line along the FRONT of the shin (measured: the front is at y -0.013 / 0.001 / 0.009 at 0.45 / 0.35 / 0.29 m, the
    // back of the calf at 0.11-0.14): the shin stays, the calf grows backward and sideways. The ankles thicken a little
    // too (84% the same bone). Axis = knee (0.528 m) to ankle (0.095 m).
    {0x863D09FCu, {-0.083f, 0.01f, 0.29f}, {}, {0.016f, 0.133f, -0.991f}, 1.0f, Calves},  // right shin bone
    {0x060DF401u, {0.083f, 0.01f, 0.29f}, {}, {-0.016f, 0.133f, -0.991f}, 1.0f, Calves},  // left shin bone
    // Forearms: a helper in the middle of each forearm carries 64% of it (up to 90% of a vertex), widened around
    // the elbow-to-wrist line through the forearm's centre; 1.4 times as strong to make up for its share (offline
    // test: 1.1 cm at 1.5 with 1.0).
    {0x83A23440u, {-0.431f, -0.005f, 1.148f}, {}, {-0.554f, -0.440f, -0.707f}, 1.4f, Forearms},  // right forearm helper
    {0x42945E9Du, {0.431f, -0.005f, 1.148f}, {}, {0.554f, -0.440f, -0.707f}, 1.4f, Forearms},    // left forearm helper
    // Shoulders: the shoulder cap rides on a helper above the joint (35%, up to 53%) and the arm's roll bone at the
    // joint (19%); stretched away from the joint, most sideways.
    {0x327C45DDu, {-0.179f, 0.072f, 1.485f}, {1.0f, 0.8f, 0.6f}, {}, 1.0f, Shoulders},  // right shoulder helper
    {0xD030AF72u, {-0.179f, 0.072f, 1.485f}, {1.0f, 0.8f, 0.6f}, {}, 1.0f, Shoulders},  // right arm roll bone
    {0x360EE051u, {0.179f, 0.072f, 1.485f}, {1.0f, 0.8f, 0.6f}, {}, 1.0f, Shoulders},   // left shoulder helper
    {0xC29E5B98u, {0.179f, 0.072f, 1.485f}, {1.0f, 0.8f, 0.6f}, {}, 1.0f, Shoulders},   // left arm roll bone
    // Stomach: the belly helper (24-26% of the front of the stomach; the Hips bone carries 42% but the butt too)
    // pushed forward from the body's middle plane (y 0: the waist's sides stay), a little wider; twice as strong to
    // make up for its share.
    {0x4E932416u, {0.0f, 0.0f, 1.13f}, {0.2f, 1.0f, 0.0f}, {}, 2.0f, Stomach},  // belly helper
    // Waist: the Spine bone (29% of the waist's sides; also the lower back) and the belly helper (24%), narrowed or
    // widened sideways around the body's middle (Spine1 is left alone: it carries 29% of the breasts).
    {0x530EC1CBu, {0.0f, 0.03f, 1.10f}, {1.0f, 0.15f, 0.0f}, {}, 1.0f, Waist},   // Spine
    {0x4E932416u, {0.0f, 0.0f, 1.10f}, {1.0f, 0.15f, 0.0f}, {}, 1.0f, Waist},    // belly helper
    // Hips: the side of the hip is the hip helper (48%), a front hip helper (29%) and Hips (17%): pushed sideways
    // from the body's middle (the inner thighs barely move, the outer hips most). Half strength: at full strength 1.5
    // moved the sides of the hips out 7.5 cm (offline, shapetest.py); now ~3.8 cm.
    {0xD6C5A49Du, {0.0f, 0.0f, 0.95f}, {1.0f, 0.15f, 0.0f}, {}, 0.5f, Hips},   // right hip helper
    {0x9608010Fu, {0.0f, 0.0f, 0.95f}, {1.0f, 0.15f, 0.0f}, {}, 0.5f, Hips},   // left hip helper
    {0x1F80E7CCu, {0.0f, 0.0f, 0.95f}, {1.0f, 0.15f, 0.0f}, {}, 0.5f, Hips},   // right front hip helper
    {0x1BF24240u, {0.0f, 0.0f, 0.95f}, {1.0f, 0.15f, 0.0f}, {}, 0.5f, Hips},   // left front hip helper
    {0xDED10611u, {0.0f, 0.0f, 0.95f}, {1.0f, 0.1f, 0.0f}, {}, 0.25f, Hips},   // Hips
};
constexpr const char* kSliderNames[kSliders] = {"breasts", "butt", "arms", "thighs", "calves", "forearms", "shoulders", "stomach", "waist", "hips"};
constexpr int kShapeCount = static_cast<int>(sizeof kBones / sizeof kBones[0]);
constexpr float kNoChange = 0.001f;  // a slider this close to 1 changes nothing
// Breast shape (Set's `breastRound`, 0 = pointy, 1 = round). A stretch from the chest wall magnifies the breast's own
// shape (the vanilla breast is a little conical, so a big one came out a sharp cone). Round moves the forward growth
// from the stretch into a push: the whole breast forward by what the stretch moved the nipple, so the upper and lower
// slopes keep up with it; and it spreads the breast more up, down and outward. Offline on the women's vanilla body
// (tested offline, 2026-12-24): 0.75-1 gives a dome like the rounder replacer bodies.
constexpr float kRoundPush = 0.094f;    // metres: the nipple in front of the stretch's centre (women's vanilla body)
constexpr float kRoundSpread = 0.3f;    // added to the up/down and outward stretch at round 1 (they are 0.5 at 0)

// ---- Tuning: skirts and dresses (their cloth bones) grow with the body under them ----------------------------------
// A bone that is not the skeleton's (a skirt's or dress's cloth bone, a strap's) takes, for each bone the sliders grow
// below the chest, that bone's change (and its bounce) at the share her skin has on it where the cloth bone's cloth hangs: cloth_grid.h
// (from her vanilla body, tools\retie\clothgrid.py), read kClothDrop below the bone (a skirt's bones sit at the top of
// the cloth they carry). Offline (tools\retie\clothcheck.py, the user's sliders): skirt cloth over the butt moved
// 0.25-0.48 of the skin under it; with this 0.98-1.37 (median).
// How much (1 = as much as her skin there; 0 = off) is the player's setting, SetSkirtsFollow.
constexpr float kClothDrop = 0.12f;   // metres below the cloth bone where the table is read
constexpr float kClothMinShare = 0.005f;  // shares below this are left out

// One bone's change of a rest-pose vertex p (a row): p -> p * a + t.
struct Change {
    uint32_t bone;
    float a[3][3], t[3];
};
struct Table {
    int n = 0;
    Change c[kShapeCount];
};
constexpr int kTables = 8;  // the detour may still read an older table while a new one is written: a ring of them
constexpr int kHeroes = 3;  // heroes::Hero: 0 none, 1 Alexios, 2 Kassandra (every woman takes Kassandra's)
constexpr int kWomenTable = 2;
Table g_tables[kHeroes][kTables];
std::atomic<float> g_skirtsFollow{1.0f};
std::atomic<int> g_current[kHeroes] = {-1, -1, -1};  // -1 = nothing to change
int g_next[kHeroes] = {};
std::atomic<int> g_hero{0};  // the hero in use (whose table the hero's pose objects take)
std::atomic<bool> g_everyWoman{false};
std::atomic<uintptr_t> g_heroPose[2] = {};                  // the hero's two pose objects (0 = none)
std::atomic<uintptr_t> g_womenLists[kMaxWomenMeshes] = {};  // bone lists of the women's body meshes loaded now
struct Female {
    std::atomic<uintptr_t> pose{0};
    std::atomic<uint32_t> seen{0};  // GetTickCount64's low 32 bits
};
Female g_female[kFemaleSlots];
std::atomic<unsigned> g_heroChanged{0}, g_womenChanged{0};
std::atomic<uintptr_t> g_armourLists[kMaxArmourLists] = {};  // bone lists of the chest armour meshes loaded now
std::atomic<uint32_t> g_armourSeen{0};                          // when one was last skinned on the hero (tick, 0 = never)

using SkinningFn = void (*)(void* unused, const void* boneList, const uint16_t* map, uintptr_t pose, float scale, float* out);
SkinningFn g_orig = nullptr;

// The skinning space's turn from model space (measured below, MeasureTurn).
struct Turn {
    float m[3][3];  // model-space vector (row) x m = the same vector in the skinning space
    float residual;  // metres: how far the worst spring bone is from the turn and shift fitted
};

// A bone's rest place p (p x inverse bind = 0): p = -t x L^-1 (L = the inverse bind's 3x3, t = its row 3), by the
// adjugate. False = no inverse.
bool RestPlace(const float* ib, float (&p)[3]) {
    const float a = ib[0], b = ib[1], c = ib[2], d = ib[4], e = ib[5], f = ib[6], g = ib[8], h = ib[9], k = ib[10];
    const float det = a * (e * k - f * h) - b * (d * k - f * g) + c * (d * h - e * g);
    if (std::fabs(det) < 1e-6f) return false;
    const float inv[3][3] = {{(e * k - f * h) / det, (c * h - b * k) / det, (b * f - c * e) / det},
                             {(f * g - d * k) / det, (a * k - c * g) / det, (c * d - a * f) / det},
                             {(d * h - e * g) / det, (b * g - a * h) / det, (a * e - b * d) / det}};
    for (int j = 0; j < 3; ++j) p[j] = -(ib[12] * inv[0][j] + ib[13] * inv[1][j] + ib[14] * inv[2][j]);
    return true;
}

// The skeleton's bones, sorted (InitCloth).
uint32_t g_skeleton[sizeof clothgrid::kSkeleton / sizeof clothgrid::kSkeleton[0]];
void InitCloth() {
    std::copy(std::begin(clothgrid::kSkeleton), std::end(clothgrid::kSkeleton), std::begin(g_skeleton));
    std::sort(std::begin(g_skeleton), std::end(g_skeleton));
}
bool IsSkeleton(uint32_t id) { return std::binary_search(std::begin(g_skeleton), std::end(g_skeleton), id); }

// Her skin's share on each of clothgrid::kBones at rest place q (trilinear between the cells; outside the table 0).
void ClothShares(const float (&q)[3], float (&s)[clothgrid::kBoneCount]) {
    using namespace clothgrid;
    const float fx = (q[0] - kX0) / kStep, fy = (q[1] - kY0) / kStep, fz = (q[2] - kZ0) / kStep;
    for (float& v : s) v = 0;
    if (fx < 0 || fy < 0 || fz < 0 || fx > kNX - 1 || fy > kNY - 1 || fz > kNZ - 1) return;
    const int x0 = std::min(static_cast<int>(fx), kNX - 2), y0 = std::min(static_cast<int>(fy), kNY - 2), z0 = std::min(static_cast<int>(fz), kNZ - 2);
    const float ux = fx - x0, uy = fy - y0, uz = fz - z0;
    for (int b = 0; b < kBoneCount; ++b) {
        float v = 0;
        for (int c = 0; c < 8; ++c) {
            const int dx = c & 1, dy = (c >> 1) & 1, dz = (c >> 2) & 1;
            v += kShare[b][z0 + dz][y0 + dy][x0 + dx] * (dx ? ux : 1 - ux) * (dy ? uy : 1 - uy) * (dz ? uz : 1 - uz);
        }
        s[b] = v / 255.0f;
    }
}

// Her skin's shares on clothgrid::kBones where a cloth bone's cloth hangs (kClothDrop below the bone). False = no
// rest place.
bool ClothSharesAt(const float* ib, float (&s)[clothgrid::kBoneCount]) {
    float p[3];
    if (!RestPlace(ib, p)) return false;
    const float q[3] = {p[0], p[1], p[2] - kClothDrop};
    ClothShares(q, s);
    return true;
}

// A cloth bone's change: each grown bone's change at her skin's share there (times `follow`), summed
// (p -> p + sum s (p a + t - p)). False = nothing to change.
bool ClothChange(const Table* t, const float (&s)[clothgrid::kBoneCount], float follow, Change& out) {
    float a[3][3] = {}, tr[3] = {};
    bool any = false;
    for (int b = 0; b < clothgrid::kBoneCount; ++b) {
        if (s[b] < kClothMinShare) continue;
        for (int k = 0; k < t->n; ++k) {
            if (t->c[k].bone != clothgrid::kBones[b]) continue;
            const float w = s[b] * follow;
            for (int i = 0; i < 3; ++i) {
                for (int j = 0; j < 3; ++j) a[i][j] += w * (t->c[k].a[i][j] - (i == j ? 1.0f : 0.0f));
                tr[i] += w * t->c[k].t[i];
            }
            any = true;
            break;
        }
    }
    if (!any) return false;
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) out.a[i][j] = a[i][j] + (i == j ? 1.0f : 0.0f);
        out.t[i] = tr[i];
    }
    return true;
}

// Adds one bounce move (bone k of b) to a bone's matrix m, times `share`: p M' = p M + share (c + n.p) d.
void AddBounce(const bounce::Offsets* b, int k, const Turn* turn, float share, float* m) {
    for (int r = 0; r < 3; ++r) {
        const float dr = (b->d[k][0] * turn->m[0][r] + b->d[k][1] * turn->m[1][r] + b->d[k][2] * turn->m[2][r]) * share;  // in the skinning space
        float* col = m + r * 4;
        for (int j = 0; j < 3; ++j) col[j] += b->nrm[k][j] * dr;
        col[3] += b->c[k] * dr;
    }
}

// The game's matrix for a bone is M = (inverse bind) x (the character's scale) x pose, rows = points (translation in
// row 3); it stores M's first three columns, each with its 4 entries. Changing the rest pose first is F x M, F = the
// change (a, t): column r of F x M has entries sum_j a[k][j] * col[j] (k < 3) and col[3] + sum_j t[j] * col[j].
// A move d after the pose (bounce; model space, turned into the skinning space first), each rest vertex p taking the
// share c + n.p of it, adds n[j] d[r] to column r's entry j (j < 3) and c d[r] to its last: p M' = p M + (c + n.p) d.
bool Apply(const Table* t, const bounce::Offsets* b, const Turn* turn, const void* boneList, float* out) {
    bool any = false;
    const float follow = g_skirtsFollow.load(std::memory_order_relaxed);
    __try {
        const uintptr_t list = *reinterpret_cast<const uintptr_t*>(boneList);
        int count = static_cast<int>(*reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(boneList) + 8) >> kCountShift);
        if (count > kMaxBones) count = kMaxBones;
        for (int i = 0; i < count; ++i) {
            const uint32_t id = *reinterpret_cast<const uint32_t*>(list + i * kBoneEntry + kBoneId);
            float* m = out + i * (kOutEntry / sizeof(float));
            const Change* found = nullptr;
            for (int k = 0; t && k < t->n; ++k)
                if (t->c[k].bone == id) {
                    found = &t->c[k];
                    break;
                }
            // A cloth bone (not the skeleton's): her skin's shares where its cloth hangs, for the shape and the bounce.
            float shares[clothgrid::kBoneCount];
            const bool cloth = !found && follow > 0 && (t || (b && turn)) && !IsSkeleton(id) &&
                               ClothSharesAt(reinterpret_cast<const float*>(list + i * kBoneEntry), shares);
            Change clothChange;
            if (cloth && t && ClothChange(t, shares, follow, clothChange)) found = &clothChange;
            if (found) {
                const Change& c = *found;
                for (int r = 0; r < 3; ++r) {
                    float* col = m + r * 4;
                    const float x = col[0], y = col[1], z = col[2];
                    col[3] += x * c.t[0] + y * c.t[1] + z * c.t[2];
                    for (int j = 0; j < 3; ++j) col[j] = c.a[j][0] * x + c.a[j][1] * y + c.a[j][2] * z;
                }
                any = true;
            }
            if (!b || !turn) continue;
            if (cloth) {  // the bounce of the bones her skin there rides on, at their shares
                for (int k = 0; k < b->n; ++k)
                    for (int g = 0; g < clothgrid::kBoneCount; ++g)
                        if (clothgrid::kBones[g] == b->bone[k] && shares[g] >= kClothMinShare) {
                            AddBounce(b, k, turn, shares[g] * follow, m);
                            any = true;
                        }
                continue;
            }
            for (int k = 0; k < b->n; ++k) {
                if (b->bone[k] != id) continue;
                AddBounce(b, k, turn, 1.0f, m);
                any = true;
                break;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return any;
}

// The skinning matrices' space is not the pose array's (model space): it is TURNED about the vertical, by an angle that
// differs from load to load, and shifted (game tests 2026-12-24: one spring bone's rest place came out 1.2 cm, then
// 7.8 cm from its posed place, the four spring bones' offsets 30 cm apart; heights always equal). So the bounce's
// moves (model space) are turned the same way: the turn is measured on the hero's meshes that have the spring bones
// (her body), from where the game puts them (a bone's own rest place p, p x inverse bind = 0, comes out of its matrix
// at its place in that space) against their posed places, by the two-vector method (sideways: hip to hip; up: hips to
// breasts). If the four don't fit one turn and shift, the measure is not used (logged).
constexpr int kTurns = 16;              // a ring: other threads may still read an older one
constexpr float kTurnFit = 0.01f;       // metres: a measure fits if every spring bone is this close (a mirror: 1.1 cm)
constexpr int kTurnMissesLogged = 5;
Turn g_turn[kTurns];
std::atomic<unsigned> g_turnNext{0};
std::atomic<int> g_turnCur{-1};
std::atomic<int> g_turnMisses{0};  // all time (only the first few are logged)
std::atomic<unsigned> g_turnFits{0}, g_turnMissCount{0};  // since the log last took them
std::atomic<bool> g_turnSaid{false};

void Cross(const float* a, const float* b, float* out) {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}
bool Normalise(float* v) {
    const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (l < 1e-4f) return false;
    for (int j = 0; j < 3; ++j) v[j] /= l;
    return true;
}
// An orthonormal frame (rows) from a first direction a and a second b (made square to a).
bool Frame3(const float* a, const float* b, float (&f)[3][3]) {
    for (int j = 0; j < 3; ++j) f[0][j] = a[j];
    if (!Normalise(f[0])) return false;
    Cross(f[0], b, f[2]);
    if (!Normalise(f[2])) return false;
    Cross(f[2], f[0], f[1]);
    return true;
}

// 1 = measured and it fits (t filled), 0 = this mesh lacks the spring bones, -1 = measured but they don't fit.
int MeasureTurn(const void* boneList, const uint16_t* map, uintptr_t pose, const float* out, Turn& t) {
    float model[bounce::kRoles][3], skin[bounce::kRoles][3];
    bool have[bounce::kRoles] = {};
    __try {
        const uintptr_t list = *reinterpret_cast<const uintptr_t*>(boneList);
        int count = static_cast<int>(*reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(boneList) + 8) >> kCountShift);
        if (count > kMaxBones) count = kMaxBones;
        const uintptr_t arr = *reinterpret_cast<const uintptr_t*>(pose + kPoseArray);
        for (int i = 0; i < count; ++i) {
            const int role = bounce::SpringRole(*reinterpret_cast<const uint32_t*>(list + i * kBoneEntry + kBoneId));
            if (role < 0) continue;
            float p[3];
            if (!RestPlace(reinterpret_cast<const float*>(list + i * kBoneEntry), p)) continue;  // 4 rows of 4
            const float* m = out + i * (kOutEntry / sizeof(float));
            const float* posed = reinterpret_cast<const float*>(arr + static_cast<uintptr_t>(map[i]) * kPoseEntry);
            for (int r = 0; r < 3; ++r) {
                skin[role][r] = p[0] * m[r * 4] + p[1] * m[r * 4 + 1] + p[2] * m[r * 4 + 2] + m[r * 4 + 3];
                model[role][r] = posed[r];
            }
            have[role] = true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    using bounce::LeftBreast, bounce::LeftHip, bounce::RightBreast, bounce::RightHip;
    if (!have[RightHip] || !have[LeftHip] || (!have[RightBreast] && !have[LeftBreast])) return 0;
    // Sideways = right hip to left hip; up = the hips' middle to the breasts' middle (or the one breast there is).
    float am[3], as[3], bm[3], bs[3];
    for (int j = 0; j < 3; ++j) {
        am[j] = model[LeftHip][j] - model[RightHip][j];
        as[j] = skin[LeftHip][j] - skin[RightHip][j];
        const int nb = (have[RightBreast] ? 1 : 0) + (have[LeftBreast] ? 1 : 0);
        const float chestM = ((have[RightBreast] ? model[RightBreast][j] : 0) + (have[LeftBreast] ? model[LeftBreast][j] : 0)) / nb;
        const float chestS = ((have[RightBreast] ? skin[RightBreast][j] : 0) + (have[LeftBreast] ? skin[LeftBreast][j] : 0)) / nb;
        bm[j] = chestM - (model[LeftHip][j] + model[RightHip][j]) * 0.5f;
        bs[j] = chestS - (skin[LeftHip][j] + skin[RightHip][j]) * 0.5f;
    }
    float fm[3][3], fs[3][3];
    if (!Frame3(am, bm, fm) || !Frame3(as, bs, fs)) return -1;
    for (int i = 0; i < 3; ++i)  // m = fm^T fs: a model vector's parts along fm's rows, put on fs's rows
        for (int j = 0; j < 3; ++j) t.m[i][j] = fm[0][i] * fs[0][j] + fm[1][i] * fs[1][j] + fm[2][i] * fs[2][j];
    // The shift (the mean), then how far each spring bone is from turn + shift.
    float shift[3] = {}, n = 0;
    for (int k = 0; k < bounce::kRoles; ++k) {
        if (!have[k]) continue;
        for (int r = 0; r < 3; ++r) shift[r] += skin[k][r] - (model[k][0] * t.m[0][r] + model[k][1] * t.m[1][r] + model[k][2] * t.m[2][r]);
        ++n;
    }
    for (float& v : shift) v /= n;
    t.residual = 0;
    for (int k = 0; k < bounce::kRoles; ++k) {
        if (!have[k]) continue;
        float e2 = 0;
        for (int r = 0; r < 3; ++r) {
            const float e = skin[k][r] - (model[k][0] * t.m[0][r] + model[k][1] * t.m[1][r] + model[k][2] * t.m[2][r]) - shift[r];
            e2 += e * e;
        }
        t.residual = std::fmax(t.residual, std::sqrt(e2));
    }
    const bool fits = t.residual < kTurnFit;
    const float yaw = std::atan2(t.m[0][1], t.m[0][0]) * 57.29578f;
    const float tilt = std::acos(std::fmin(1.0f, std::fabs(t.m[2][2]))) * 57.29578f;
    if (fits && !g_turnSaid.exchange(true))
        LOG("shapes: the skinning space is model space turned %.1f deg about the vertical (tilted %.1f deg) and shifted by (%.3f %.3f %.3f); "
            "the spring bones fit it within %.1f cm: the bounce is on",
            yaw, tilt, shift[0], shift[1], shift[2], t.residual * 100.0f);
    if (!fits) g_turnMissCount.fetch_add(1, std::memory_order_relaxed);
    if (!fits && g_turnMisses.fetch_add(1) < kTurnMissesLogged)
        LOG("shapes: a turn measure that doesn't fit: turned %.1f deg, tilted %.1f deg, the worst spring bone %.1f cm off (not used)", yaw, tilt,
            t.residual * 100.0f);
    return fits ? 1 : -1;
}

// How long ago `seen` (a GetTickCount64 low word) was, signed: another thread may have stored a tick 1 ms newer than
// `now` (then it is fresh, not 49 days old).
int32_t Age(uint32_t now, uint32_t seen) { return static_cast<int32_t>(now - seen); }

bool IsArmour(uintptr_t list) {
    if (!list) return false;
    for (const auto& w : g_armourLists) {
        const uintptr_t l = w.load(std::memory_order_relaxed);
        if (!l) return false;  // filled from the front
        if (l == list) return true;
    }
    return false;
}

bool IsWomenBody(uintptr_t list) {
    if (!list) return false;
    for (const auto& w : g_womenLists)
        if (w.load(std::memory_order_relaxed) == list) return true;
    return false;
}

// A woman's pose object, seen now with her body: remembered (or kept fresh).
void MarkFemale(uintptr_t pose, uint32_t now) {
    Female* free = nullptr;
    for (Female& f : g_female) {
        const uintptr_t p = f.pose.load(std::memory_order_relaxed);
        if (p == pose) {
            f.seen.store(now, std::memory_order_relaxed);
            return;
        }
        if (!free && (!p || Age(now, f.seen.load(std::memory_order_relaxed)) > static_cast<int32_t>(kFemaleForgetMs))) free = &f;
    }
    if (!free) return;  // full: she is shaped once a slot frees
    free->seen.store(now, std::memory_order_relaxed);
    free->pose.store(pose, std::memory_order_relaxed);
}

bool IsFemale(uintptr_t pose, uint32_t now) {
    for (const Female& f : g_female)
        if (f.pose.load(std::memory_order_relaxed) == pose) return Age(now, f.seen.load(std::memory_order_relaxed)) <= static_cast<int32_t>(kFemaleForgetMs);
    return false;
}

void Detour(void* unused, const void* boneList, const uint16_t* map, uintptr_t pose, float scale, float* out) {
    g_orig(unused, boneList, map, pose, scale, out);
    const int hero = g_hero.load(std::memory_order_relaxed);
    const int cur = g_current[hero].load(std::memory_order_acquire);
    const int women = g_current[kWomenTable].load(std::memory_order_acquire);  // every woman takes Kassandra's
    const bounce::Offsets* b = bounce::Current();
    if ((cur < 0 && women < 0 && !b) || !pose || !out || !boneList) return;
    if (pose == g_heroPose[0].load(std::memory_order_relaxed) || pose == g_heroPose[1].load(std::memory_order_relaxed)) {
        if (IsArmour(*reinterpret_cast<const uintptr_t*>(boneList)))
            g_armourSeen.store(static_cast<uint32_t>(GetTickCount64()) | 1u, std::memory_order_relaxed);
        const Turn* turn = nullptr;
        if (b && map) {
            Turn t;
            if (MeasureTurn(boneList, map, pose, out, t) == 1) {  // her body: measured now (before anything is changed)
                const unsigned slot = g_turnNext.fetch_add(1) % kTurns;
                g_turn[slot] = t;
                g_turnCur.store(static_cast<int>(slot), std::memory_order_release);
                g_turnFits.fetch_add(1, std::memory_order_relaxed);
            }
            const int c = g_turnCur.load(std::memory_order_acquire);  // gear: her body's latest
            if (c >= 0) turn = &g_turn[c];
        }
        if (Apply(cur >= 0 ? &g_tables[hero][cur] : nullptr, turn ? b : nullptr, turn, boneList, out)) g_heroChanged.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (women < 0 || !g_everyWoman.load(std::memory_order_relaxed)) return;
    const uint32_t now = static_cast<uint32_t>(GetTickCount64());
    // (the game's routine read this word itself a moment ago)
    if (IsWomenBody(*reinterpret_cast<const uintptr_t*>(boneList))) MarkFemale(pose, now);
    else if (!IsFemale(pose, now)) return;
    if (Apply(&g_tables[kWomenTable][women], nullptr, nullptr, boneList, out)) g_womenChanged.fetch_add(1, std::memory_order_relaxed);
}

template <class T>
bool Get(uintptr_t at, T& out) {
    return at >= 0x10000 && camdata::SafeRead(at, &out, sizeof out);
}

// The bone lists of the women's body meshes the game has loaded now.
// The bone lists of the chest armour meshes the game has loaded now (any character's: a mesh is shared).
void RefreshArmour() {
    int n = 0;
    for (unsigned long long id : armourmeshes::kIds) {
        if (n >= kMaxArmourLists) break;
        uintptr_t list = 0;
        const uintptr_t mesh = skins::LoadedObject(id, kMeshClass);
        if (mesh && Get(mesh + kMeshBoneList, list) && list) g_armourLists[n++].store(list, std::memory_order_relaxed);
    }
    for (int i = n; i < kMaxArmourLists; ++i) g_armourLists[i].store(0, std::memory_order_relaxed);
}

void RefreshWomen() {
    int n = 0;
    auto add = [&](unsigned long long id) {
        if (n >= kMaxWomenMeshes) return;
        uintptr_t list = 0;
        const uintptr_t mesh = skins::LoadedObject(id, kMeshClass);
        if (mesh && Get(mesh + kMeshBoneList, list) && list) g_womenLists[n++].store(list, std::memory_order_relaxed);
    };
    for (unsigned long long id : kWomenBodies) add(id);
    for (int i = n; i < kMaxWomenMeshes; ++i) g_womenLists[i].store(0, std::memory_order_relaxed);
}

}  // namespace

bool Install() {
    InitCloth();
    int count = 0;
    bool hooked = false;
    const uintptr_t fn = sigscan::FindFunction(kSigSkinning, &count, &hooked);
    if (count != 1) {
        LOG("shapes: the game's skinning routine has %d matches (need 1): body shapes are off", count);
        return false;
    }
    void* target = reinterpret_cast<void*>(fn);
    const MH_STATUS st = MH_Initialize();
    if ((st != MH_OK && st != MH_ERROR_ALREADY_INITIALIZED) ||
        MH_CreateHook(target, reinterpret_cast<void*>(&Detour), reinterpret_cast<void**>(&g_orig)) != MH_OK || MH_EnableHook(target) != MH_OK) {
        LOG("shapes: the skinning routine couldn't be hooked: body shapes are off");
        return false;
    }
    LOG("shapes: hooked the game's skinning routine at exe+0x%llX%s",
        static_cast<unsigned long long>(fn - reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr))), hooked ? " (hooked by another plugin too)" : "");
    return true;
}

void Set(int hero, bool on, const float (&values)[kSliders], float breastRound, bool everyWoman) {
    if (hero <= 0 || hero >= kHeroes) return;
    Table& t = g_tables[hero][g_next[hero]];
    t.n = 0;
    for (const BoneShape& b : kBones) {
        const float v = values[b.slider];
        if (v > 1.0f - kNoChange && v < 1.0f + kNoChange) continue;
        float a[3][3], tr[3];
        const float len = std::sqrt(b.axis[0] * b.axis[0] + b.axis[1] * b.axis[1] + b.axis[2] * b.axis[2]);
        const float round = b.slider == Breasts ? std::clamp(breastRound, 0.0f, 1.0f) : 0.0f;
        const float ks[3] = {b.k[0] + kRoundSpread * round, b.k[1] * (1.0f - round), b.k[2] + kRoundSpread * round};
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) {
                const float id = i == j ? 1.0f : 0.0f;
                if (len > 0) {  // widen around the line: a = I + (s - 1) (I - axis axis^T)
                    const float s = 1.0f + (v - 1.0f) * b.strength;
                    const float ai = b.axis[i] / len, aj = b.axis[j] / len;
                    a[i][j] = id + (s - 1.0f) * (id - ai * aj);
                } else {
                    a[i][j] = id * (1.0f + (v - 1.0f) * ks[i] * b.strength);
                }
            }
        for (int j = 0; j < 3; ++j)  // the centre stays: t = centre - centre * a
            tr[j] = b.centre[j] - (b.centre[0] * a[0][j] + b.centre[1] * a[1][j] + b.centre[2] * a[2][j]);
        tr[1] -= (v - 1.0f) * kRoundPush * round * b.strength;  // the push: forward is -y
        Change* c = nullptr;
        for (int k = 0; k < t.n; ++k)
            if (t.c[k].bone == b.bone) c = &t.c[k];
        if (!c) {
            c = &t.c[t.n++];
            c->bone = b.bone;
            std::memcpy(c->a, a, sizeof a);
            std::memcpy(c->t, tr, sizeof tr);
            continue;
        }
        // Both changes, the earlier first: p -> (p a1 + t1) a + t = p (a1 a) + (t1 a + t).
        float a2[3][3], t2[3];
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) a2[i][j] = c->a[i][0] * a[0][j] + c->a[i][1] * a[1][j] + c->a[i][2] * a[2][j];
        for (int j = 0; j < 3; ++j) t2[j] = c->t[0] * a[0][j] + c->t[1] * a[1][j] + c->t[2] * a[2][j] + tr[j];
        std::memcpy(c->a, a2, sizeof a2);
        std::memcpy(c->t, t2, sizeof t2);
    }
    if (hero == kWomenTable) g_everyWoman.store(everyWoman, std::memory_order_relaxed);
    g_current[hero].store(on && t.n ? g_next[hero] : -1, std::memory_order_release);
    g_next[hero] = (g_next[hero] + 1) % kTables;
    char list[512];
    int at = 0;
    for (int k = 0; k < kSliders && at < static_cast<int>(sizeof list) - 32; ++k)
        at += std::snprintf(list + at, sizeof list - at, "%s%s %.2f", k ? ", " : "", kSliderNames[k], values[k]);
    if (hero == kWomenTable)
        LOG("shapes: Kassandra: %s (%s, breast shape %.2f: %d bone(s) changed; %s; skirts follow %.2f)", on ? "on" : "off", list, breastRound,
            t.n, everyWoman ? "Kassandra and every woman" : "Kassandra only", g_skirtsFollow.load(std::memory_order_relaxed));
    else
        LOG("shapes: Alexios: %s (%s, chest shape %.2f: %d bone(s) changed)", on ? "on" : "off", list, breastRound, t.n);
}


bool InChestArmour() {
    const uint32_t seen = g_armourSeen.load(std::memory_order_relaxed);
    // Signed: `seen` has its low bit set (0 = never), so it can be 1 ms ahead of the clock read here.
    return seen && Age(static_cast<uint32_t>(GetTickCount64()), seen) <= static_cast<int32_t>(kArmourForgetMs);
}

void SetSkirtsFollow(float amount) { g_skirtsFollow.store(amount < 0 ? 0 : amount, std::memory_order_relaxed); }

const char* SliderName(int slider) { return slider >= 0 && slider < kSliders ? kSliderNames[slider] : "?"; }

void Frame(uintptr_t character, int hero) {
    if (hero < 0 || hero >= kHeroes) hero = 0;
    g_hero.store(hero, std::memory_order_relaxed);
    static ULONGLONG refreshedAt = 0;
    const ULONGLONG now = GetTickCount64();
    if (g_everyWoman.load(std::memory_order_relaxed) && now - refreshedAt >= kWomenRefreshMs) {
        refreshedAt = now;
        RefreshWomen();
    }
    static ULONGLONG armourAt = 0;
    if (hero && now - armourAt >= kArmourRefreshMs) {
        armourAt = now;
        RefreshArmour();
    }
    uintptr_t holder = 0, pose = 0;
    if (!character || !hero || !Get(character + kCharacterPose, holder) || !Get(holder + kHolderPose, pose) || !pose) {
        g_heroPose[0].store(0, std::memory_order_relaxed);
        g_heroPose[1].store(0, std::memory_order_relaxed);
        return;
    }
    if (pose == g_heroPose[0].load(std::memory_order_relaxed) || pose == g_heroPose[1].load(std::memory_order_relaxed)) return;
    // A new one: it takes the place of the older of the two (the game takes turns with two at a time).
    static int older = 0;
    g_heroPose[older].store(pose, std::memory_order_relaxed);
    older ^= 1;
}

bool TakeTurn(unsigned& fits, unsigned& misses, float& yawDeg) {
    fits = g_turnFits.exchange(0);
    misses = g_turnMissCount.exchange(0);
    const int c = g_turnCur.load(std::memory_order_acquire);
    if (c < 0) return false;
    yawDeg = std::atan2(g_turn[c].m[0][1], g_turn[c].m[0][0]) * 57.29578f;
    return true;
}

void TakeCounts(unsigned& hero, unsigned& women, int& womenNow) {
    hero = g_heroChanged.exchange(0);
    women = g_womenChanged.exchange(0);
    const uint32_t now = static_cast<uint32_t>(GetTickCount64());
    womenNow = 0;
    for (const Female& f : g_female)
        if (f.pose.load(std::memory_order_relaxed) && Age(now, f.seen.load(std::memory_order_relaxed)) <= static_cast<int32_t>(kFemaleForgetMs)) ++womenNow;
}

}  // namespace shapes
