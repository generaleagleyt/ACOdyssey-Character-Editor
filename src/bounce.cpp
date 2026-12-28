#include <windows.h>

#include "bounce.h"

#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>

#include "camdata.h"
#include "log.h"
#include "shapes.h"

namespace bounce {
namespace {

// ---- Knobs: the game's data (Steam 1.5.6; live 2026-12-24) ----------------------------------------------------------
constexpr uintptr_t kCharacterPose = 0x158;  // character +0x158 -> holder +0x158 -> the pose object now
constexpr uintptr_t kHolderPose = 0x158;
constexpr uintptr_t kPoseArray = 0x158;      // pose object +0x158: the pose array, 32 bytes a bone: position x y z
constexpr size_t kPoseEntry = 0x20;          // (w 0), then the rotation quaternion; model space
constexpr uintptr_t kPoseSkeleton = 0x140;   // pose object +0x140: its skeleton's bone map holder
constexpr uintptr_t kMapList = 0x38;         // holder +0x38: the map, 8 bytes a bone: u32 bone id, u16 pose index, u16
constexpr uintptr_t kMapCount = 0x40;        // holder +0x40: dword, >> 17 = the map's count
constexpr int kCountShift = 17;
constexpr size_t kMapEntry = 8;
constexpr int kMaxMap = 2048;                // bones in a skeleton at most (568-733 seen)
constexpr uintptr_t kWorldMatrix = 0x20;     // character +0x20: its world matrix, 4x4 (rows = axes, row 4 = position)

// ---- Tuning ----------------------------------------------------------------------------------------------------------
// The bones that bounce: the helper bones the shape sliders move too. Each gets a
// spring of its own, so the two sides can differ a little when she turns. Each vertex the bone carries moves by its
// share c + n.p of the bone's move (p = the vertex in the rest pose, metres: +x her left, -y forward, z up).
struct SpringBone {
    uint32_t bone;
    Group group;
    float c, n[3];
};
// The butt has no bone of its own: the hip helper carries ~50% of the cheek but ~66% of the front of the upper thigh
// (moved as a block, the thigh bounced more than the butt: game test 2026-12-24). Its share is fitted by least squares
// on Kassandra's vanilla LOD0 to "the cheek, fading at its edges": the cheek now moves 0.69 of
// the lag on average (was 0.50), the front of the thigh -0.07 (was 0.66), inner thigh and belly ~0.
constexpr SpringBone kSprings[] = {
    // The breasts: their helper carries ~0.2 of every breast vertex, base and tip alike, so moved whole the breast
    // slid as a block. Its share is fitted to grow from the chest wall to the tip (Skyrim's
    // softbody physics bend the breast from its base): tip 0.28, middle 0.23, base 0.14, above the breast 0.04 (were
    // 0.20 / 0.23 / 0.22 / 0.10); a bigger breast reaching further forward leads more. No x term: the same both sides.
    // On the men's NPC body (Alexios's chest) the same share gives tip 0.25, base 0.14.
    {0xD25153F7u, Breasts, 8.408f, {0.0f, -8.020f, -5.612f}},  // right breast helper
    {0x16FF9F56u, Breasts, 8.408f, {0.0f, -8.020f, -5.612f}},  // left breast helper
    {0xD6C5A49Du, Butt, -2.58f, {-0.59f, 6.75f, 3.39f}},    // right hip helper: more toward the back and up
    {0x9608010Fu, Butt, -2.58f, {0.59f, 6.75f, 3.39f}},     // left hip helper (mirrored)
    // The tummy: the belly helper (24-26% of the front of the stomach, as much of the waist's sides), its share fitted
    // the same way to "the front of the stomach": front 0.71 (whole bone 0.26), waist
    // sides 0.14, under the breasts 0.17, lower back -0.06.
    {0x4E932416u, Tummy, 12.32f, {0.0f, -21.52f, -10.41f}},  // belly helper
};
constexpr int kSpringCount = static_cast<int>(sizeof kSprings / sizeof kSprings[0]);
// The thighs' share of the butt bounce (ButtThighs, cheeks only): a second falloff, times the knob, on the hip helper
// (added to its cheek falloff) and on two bones that take the hip helper's move: the thigh bone and the back-of-thigh
// helper. Fitted on Kassandra's vanilla LOD0 to "the thigh, fading out at the knee and under
// the cheek": at 0.15 the middle of the thigh moves 0.12 of the lag (the cheek 0.73, the back of the thigh 0.29, the
// front of its top 0.05), the knee and below 0. Right side; the left is mirrored (n.x negated).
struct ThighBone {
    uint32_t right, left;
    float c, n[3];
};
constexpr ThighBone kThighs[] = {
    {0xD6C5A49Du, 0x9608010Fu, 5.352f, {0.465f, 0.280f, -5.492f}},   // hip helper (a spring bone: added to its falloff)
    {0x757F1291u, 0x176183F0u, -0.944f, {-1.100f, -6.993f, 2.364f}}, // thigh bone
    {0xD8E7EC42u, 0xA96BC4D4u, -2.966f, {-1.352f, -5.972f, 9.575f}}, // back-of-thigh helper
};
constexpr int kThighCount = static_cast<int>(sizeof kThighs / sizeof kThighs[0]);
static_assert(kSpringCount + 2 * (kThighCount - 1) <= kMaxBones, "Offsets holds kMaxBones bones");
static_assert(kSpringCount >= kRoles, "kSprings starts in Role order: right breast, left breast, right hip, left hip");

// Per hero and group. The lag's soft limits are in the body's axes (model space: +x her left, -y forward, z up),
// metres; a bone moves by lag x gain x strength per axis (the bone carries only part of each vertex, so the gain
// makes up for it). Skyrim's tuned breast physics move most up and down: CBPC's 3BA config scales the motion 0.58 up
// and down, 0.40 sideways, 0.21 forward and back; Shape Physics gives big breasts ~10x more travel up and down (4.6 up,
// 2.2 down) than sideways (0.2 / 0.4). Game test 0.3.0: ours moved "mostly to the sides" (all axes alike); steering
// while running leans the lag sideways for as long as the turn lasts, so the breasts' sideways gain is now 0.4 of
// the up-and-down one and their sideways travel 0.3 of it. Estimates for a run (a 3 cm bob per step at ~2.8 Hz, a
// 5 m/s^2 steer; simulated offline), breasts at size 3 and strength 2.2: up and down at the tip ~5.5 cm (0.3.0:
// ~2.6), sideways ~0.8 cm (0.3.0: ~1.1). Alexios at strength 1: chest ~0.7 cm, butt ~0.8 cm (Kassandra's ~3.6 cm).
struct GroupTuning {
    float hz;                       // how often it bounces a second at Firmness 1 (its natural frequency)
    float gainUp, gainSide, gainOut;
    float up, down, side, out, in;  // soft limits: up, down, sideways, away from the body, into the body
    float outY;                     // the model's y direction pointing away from the body (-1 = forward)
};
constexpr GroupTuning kGroupTuning[kHeroes][kGroups] = {
    {},  // no hero
    {
        // Alexios: his chest (pecs) and butt are firm: quicker and much smaller bounces.
        {4.5f, 2.5f, 1.0f, 1.0f, 0.02f, 0.015f, 0.01f, 0.01f, 0.005f, -1.0f},  // chest
        {5.0f, 1.5f, 1.2f, 1.5f, 0.025f, 0.02f, 0.015f, 0.02f, 0.008f, 1.0f},  // butt
        {5.0f, 0.6f, 0.6f, 0.6f, 0.015f, 0.015f, 0.01f, 0.01f, 0.005f, -1.0f}, // tummy
    },
    {
        // Kassandra.
        {3.5f, 2.0f, 0.8f, 1.0f, 0.05f, 0.04f, 0.015f, 0.025f, 0.01f, -1.0f},  // breasts (0.3.0: gain 2, up/down 0.05, side 0.03, out 0.03)
        {4.5f, 1.5f, 1.5f, 1.5f, 0.04f, 0.04f, 0.025f, 0.03f, 0.010f, 1.0f},   // butt (as 0.3.0: "much better now")
        {4.0f, 1.0f, 1.0f, 1.0f, 0.03f, 0.03f, 0.02f, 0.02f, 0.008f, -1.0f},   // tummy (small: it should only quiver)
    },
};
// "Heavier when bigger" (Shape Physics tunes its physics by body size): at shape slider s and SizeWeight 1, a group
// bounces s^-kSizeSlower as often and travels s^kSizeFurther as far (breasts at 3: x0.76 and x1.32; at 5: x0.67, x1.5).
constexpr float kSizeSlower = 0.25f, kSizeFurther = 0.25f;
constexpr float kSizeMin = 0.5f, kSizeMax = 5.0f;
// The anchor's acceleration is smoothed this long (seconds): poses come at the game's pace and are timed by ours, so
// a raw second difference jitters (Skyrim's softbody gets the same calm from its chain of springs).
constexpr double kAccelSmoothing = 0.03;
constexpr float kPi = 3.14159265f;
constexpr double kStepSeconds = 1.0 / 240.0;   // the spring is moved in steps this long at most
constexpr int kMaxSteps = 64;
constexpr double kMaxFrameSeconds = 0.25;      // a gap this long between poses (loading, a hitch): start again
constexpr double kArmourEaseSeconds = 0.3;    // a chest armour put on or taken off: the breasts' bounce eases this long
constexpr double kRepeatSeconds = 0.1;         // a pose identical to the last (not posed again yet) is skipped this long
constexpr float kMaxJump = 1.0f;               // metres an anchor may move between two poses (more = moved: start again)
constexpr float kMaxAccel = 40.0f;             // m/s2: the anchor's acceleration is cut to this (hard landings, bad reads)
constexpr float kMaxLag = 0.3f;                // metres: a lag this big is an error: start again
constexpr float kRigid = 0.02f;                // the world matrix's axes must be this close to length 1
constexpr int kRing = 8;                       // the skinning hook may still read an older Offsets: a ring of them

// ---- State (render thread unless said) -------------------------------------------------------------------------------
struct V3 {
    float x, y, z;
};
V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 operator*(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
float Len(V3 a) { return std::sqrt(Dot(a, a)); }

std::mutex g_setLock;  // Set (any thread) and Frame
Tuning g_set[kHeroes];
int g_hero = 0;   // the hero the springs follow now
Tuning g_cfg;     // that hero's settings, this frame

struct Spring {
    V3 r{}, v{};  // the lag behind the anchor (world, metres) and its speed
    V3 acc{};     // the anchor's smoothed acceleration
};
Spring g_spring[kSpringCount];
struct Sample {
    V3 a[kSpringCount];  // the anchors in the world
    double t;
};
Sample g_sample[3];  // the last three poses, oldest first
int g_samples = 0;
V3 g_lastModel[kSpringCount] = {};  // the last pose read (model space) and the character's place, to spot repeats
float g_lastMatrix[16] = {};
double g_lastNew = 0;
float g_armourScale = 1.0f;  // the breasts' bounce share now (eased towards inArmour or 1)
double g_armourAt = 0;      // when it was last eased
int g_armourSaid = -1;      // the chest armour state last logged (-1 none yet)

uintptr_t g_mapAt = 0;  // the skeleton map the indices are for
uint32_t g_mapWord = 0;
int g_index[kSpringCount];
uint8_t g_mapBuf[kMaxMap * kMapEntry];

Offsets g_ring[kRing];
std::atomic<int> g_current{-1};
int g_next = 0;
Stats g_stats;
double g_rmsSum[3] = {};
unsigned g_rmsCount = 0;

template <class T>
bool Get(uintptr_t at, T& out) {
    return at >= 0x10000 && camdata::SafeRead(at, &out, sizeof out);
}

double Now() {
    static LARGE_INTEGER freq = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return static_cast<double>(c.QuadPart) / static_cast<double>(freq.QuadPart);
}

void Rest() {
    for (Spring& s : g_spring) s = Spring{};
    g_samples = 0;
}

// The pose indices of the spring bones in this skeleton (looked up again when the skeleton changes). False = no map.
bool Indices(uintptr_t holder) {
    uintptr_t at = 0;
    uint32_t word = 0;
    if (!Get(holder + kMapList, at) || !Get(holder + kMapCount, word) || !at) return false;
    if (at == g_mapAt && word == g_mapWord) return true;
    const int count = static_cast<int>(word >> kCountShift);
    if (count <= 0 || count > kMaxMap || !camdata::SafeRead(at, g_mapBuf, count * kMapEntry)) return false;
    g_mapAt = at;
    g_mapWord = word;
    int found = 0;
    for (int k = 0; k < kSpringCount; ++k) {
        g_index[k] = -1;
        for (int i = 0; i < count; ++i) {
            const uint8_t* e = g_mapBuf + i * kMapEntry;
            if (*reinterpret_cast<const uint32_t*>(e) == kSprings[k].bone) {
                g_index[k] = *reinterpret_cast<const uint16_t*>(e + 4);
                ++found;
                break;
            }
        }
    }
    LOG("bounce: a skeleton of %d bones: %d of %d spring bones in it (pose indices %d %d %d %d %d)", count, found, kSpringCount, g_index[0],
        g_index[1], g_index[2], g_index[3], g_index[4]);
    Rest();
    return true;
}

float Soft(float v, float limit) { return limit * std::tanh(v / limit); }

// The group's size factor (its shape slider, weighted by SizeWeight).
float SizeFactor(Group grp, float exponent) {
    float size = g_cfg.size[grp];
    if (size < kSizeMin) size = kSizeMin;
    if (size > kSizeMax) size = kSizeMax;
    return std::pow(size, exponent * g_cfg.sizeWeight);
}

void Publish(bool any) {
    if (!any || !g_hero) {
        g_current.store(-1, std::memory_order_release);
        return;
    }
    Offsets& o = g_ring[g_next];
    o.n = 0;
    float matrix[16];
    std::memcpy(matrix, g_lastMatrix, sizeof matrix);
    const V3 ax{matrix[0], matrix[1], matrix[2]}, ay{matrix[4], matrix[5], matrix[6]}, az{matrix[8], matrix[9], matrix[10]};
    for (int k = 0; k < kSpringCount; ++k) {
        const Group grp = kSprings[k].group;
        const float strength = g_cfg.strength[grp] * (grp == Breasts ? g_armourScale : 1.0f);
        if (g_index[k] < 0 || strength <= 0) continue;
        const GroupTuning& tu = kGroupTuning[g_hero][grp];
        const float travel = SizeFactor(grp, kSizeFurther);
        const float upGain = tu.gainUp * (grp == Breasts ? g_cfg.upDown : 1.0f);
        const float sideGain = tu.gainSide * (grp == Breasts ? g_cfg.sideways : 1.0f);
        const V3 r = g_spring[k].r;
        // The lag in the body's axes (the world matrix's rows are its axes in the world).
        const float side = Dot(r, ax), y = Dot(r, ay), up = Dot(r, az);
        const float away = y * tu.outY;
        const float awayLimited = away > 0 ? Soft(away, tu.out * travel) : Soft(away, tu.in * travel);
        const float upLimited = up > 0 ? Soft(up, tu.up * travel) : Soft(up, tu.down * travel);
        const V3 move = V3{Soft(side, tu.side * travel) * sideGain, awayLimited * tu.outY * tu.gainOut, upLimited * upGain} * strength;
        o.bone[o.n] = kSprings[k].bone;
        o.d[o.n][0] = move.x;
        o.d[o.n][1] = move.y;
        o.d[o.n][2] = move.z;
        // The butt's falloff, or (switched off) the whole bone: every vertex takes all of the move.
        const bool whole = grp == Butt && !g_cfg.buttCheeksOnly;
        o.c[o.n] = whole ? 1.0f : kSprings[k].c;
        for (int j = 0; j < 3; ++j) o.nrm[o.n][j] = whole ? 0.0f : kSprings[k].n[j];
        const int hip = o.n++;
        // Cheeks only: the thighs' share, on this hip helper and on the bones that follow it.
        const float thighs = grp == Butt && !whole ? g_cfg.buttThighs : 0.0f;
        if (thighs > 0) {
            const bool left = k == LeftHip;
            const float mirror = left ? -1.0f : 1.0f;
            for (int f = 0; f < kThighCount; ++f) {
                const ThighBone& tb = kThighs[f];
                const uint32_t bone = left ? tb.left : tb.right;
                int at = bone == o.bone[hip] ? hip : -1;
                if (at < 0) {
                    if (o.n >= kMaxBones) continue;
                    at = o.n++;
                    o.bone[at] = bone;
                    std::memcpy(o.d[at], o.d[hip], sizeof o.d[at]);
                    o.c[at] = 0;
                    o.nrm[at][0] = o.nrm[at][1] = o.nrm[at][2] = 0;
                }
                o.c[at] += thighs * tb.c;
                o.nrm[at][0] += thighs * tb.n[0] * mirror;
                o.nrm[at][1] += thighs * tb.n[1];
                o.nrm[at][2] += thighs * tb.n[2];
            }
        }
        if (Len(r) > g_stats.maxLag[grp]) g_stats.maxLag[grp] = Len(r);
        if (Len(move) > g_stats.maxMove[grp]) g_stats.maxMove[grp] = Len(move);
    }
    g_current.store(o.n ? g_next : -1, std::memory_order_release);
    g_next = (g_next + 1) % kRing;
}

}  // namespace

void Set(int hero, const Tuning& t) {
    if (hero <= 0 || hero >= kHeroes) return;
    {
        std::lock_guard<std::mutex> lock(g_setLock);
        g_set[hero] = t;
    }
    if (!t.on) {
        LOG("bounce: %s: off (the bounce values are kept for when it is on again)", hero == 2 ? "Kassandra" : "Alexios");
        return;
    }
    LOG("bounce: %s: %s %.2f (firmness %.2f, settling %.2f, up and down %.2f, sideways %.2f), butt %.2f (firmness %.2f, settling %.2f, %s, "
        "thighs %.2f), tummy %.2f (firmness %.2f, settling %.2f); heavier when bigger %.2f",
        hero == 2 ? "Kassandra" : "Alexios", hero == 2 ? "breasts" : "chest", t.strength[Breasts], t.firmness[Breasts], t.settling[Breasts], t.upDown,
        t.sideways, t.strength[Butt], t.firmness[Butt], t.settling[Butt], t.buttCheeksOnly ? "cheeks only" : "the whole hip, thighs too", t.buttThighs,
        t.strength[Tummy], t.firmness[Tummy], t.settling[Tummy], t.sizeWeight);
}

int SpringRole(uint32_t bone) {
    for (int k = 0; k < kRoles; ++k)
        if (kSprings[k].bone == bone) return k;  // kSprings starts in Role order
    return -1;
}

const Offsets* Current() {
    const int c = g_current.load(std::memory_order_acquire);
    return c < 0 ? nullptr : &g_ring[c];
}

Stats TakeStats() {
    Stats s = g_stats;
    s.headingDeg = std::atan2(g_lastMatrix[1], g_lastMatrix[0]) * 57.29578f;
    s.hero = g_hero;
    for (int a = 0; a < 3; ++a) s.breastRms[a] = g_rmsCount ? static_cast<float>(std::sqrt(g_rmsSum[a] / g_rmsCount)) : 0.0f;
    g_stats = Stats{};
    g_rmsSum[0] = g_rmsSum[1] = g_rmsSum[2] = 0;
    g_rmsCount = 0;
    return s;
}

void Frame(uintptr_t ch, int hero) {
    if (hero < 0 || hero >= kHeroes) hero = 0;
    if (hero != g_hero) {  // another hero (or none): start again
        if (g_samples) ++g_stats.resets;
        Rest();
        g_hero = hero;
    }
    {
        std::lock_guard<std::mutex> lock(g_setLock);
        g_cfg = g_set[hero];
    }
    bool any = false;
    for (int g = 0; g < kGroups; ++g) any = any || g_cfg.strength[g] > 0;
    if (!hero || !g_cfg.on) any = false;
    uintptr_t holder = 0, pose = 0, arr = 0, skel = 0;
    if (!any || !ch || !Get(ch + kCharacterPose, holder) || !Get(holder + kHolderPose, pose) || !Get(pose + kPoseArray, arr) ||
        !Get(pose + kPoseSkeleton, skel) || !arr || !skel || !Indices(skel)) {
        if (g_samples) ++g_stats.resets;
        Rest();
        Publish(false);
        return;
    }
    ++g_stats.frames;
    const double t = Now();
    {  // a chest armour on the hero: the breasts bounce less (eased)
        const bool armour = shapes::InChestArmour();
        const float target = armour ? g_cfg.inArmour : 1.0f;
        const double dt = g_armourAt > 0 ? t - g_armourAt : 1.0;
        g_armourAt = t;
        const float step = static_cast<float>(dt / kArmourEaseSeconds);
        g_armourScale = g_armourScale < target ? std::fmin(target, g_armourScale + step) : std::fmax(target, g_armourScale - step);
        if ((armour ? 1 : 0) != g_armourSaid) {
            g_armourSaid = armour ? 1 : 0;
            LOG("bounce: %s", armour ? "a chest armour covers the breasts: their bounce goes to its \"in chest armour\" share" : "no chest armour on the breasts: full bounce");
        }
    }
    // This pose: the anchors (model space) and the character's world matrix.
    V3 model[kSpringCount] = {};
    for (int k = 0; k < kSpringCount; ++k)
        if (g_index[k] >= 0 && !Get(arr + static_cast<uintptr_t>(g_index[k]) * kPoseEntry, model[k])) g_index[k] = -1;
    float m[16];
    bool world = Get(ch + kWorldMatrix, m);
    for (int r = 0; world && r < 3; ++r) {
        const float l = std::sqrt(m[r * 4] * m[r * 4] + m[r * 4 + 1] * m[r * 4 + 1] + m[r * 4 + 2] * m[r * 4 + 2]);
        world = std::fabs(l - 1.0f) < kRigid;
    }
    if (!world) {  // her motion in the model only (the animation): still bounces, but not with jumps and turns
        std::memset(m, 0, sizeof m);
        m[0] = m[5] = m[10] = m[15] = 1.0f;
    }
    g_stats.world = g_stats.world || world;
    // The same pose as last frame (the game hasn't posed her again yet): skipped for a moment.
    if (g_samples && !std::memcmp(model, g_lastModel, sizeof model) && !std::memcmp(m, g_lastMatrix, sizeof m) && t - g_lastNew < kRepeatSeconds) {
        ++g_stats.repeats;
        Publish(true);
        return;
    }
    std::memcpy(g_lastModel, model, sizeof model);
    std::memcpy(g_lastMatrix, m, sizeof m);
    g_lastNew = t;
    Sample s;
    s.t = t;
    for (int k = 0; k < kSpringCount; ++k) {
        const V3 p = model[k];
        s.a[k] = V3{m[12], m[13], m[14]} + V3{m[0], m[1], m[2]} * p.x + V3{m[4], m[5], m[6]} * p.y + V3{m[8], m[9], m[10]} * p.z;
    }
    // A long gap or a jump (loading, a cut, being moved): start again from this pose.
    if (g_samples) {
        const Sample& last = g_sample[g_samples - 1];
        bool jump = t - last.t > kMaxFrameSeconds;
        for (int k = 0; k < kSpringCount && !jump; ++k) jump = Len(s.a[k] - last.a[k]) > kMaxJump;
        if (jump) {
            ++g_stats.resets;
            Rest();
        }
    }
    if (g_samples == 3) {
        g_sample[0] = g_sample[1];
        g_sample[1] = g_sample[2];
        g_samples = 2;
    }
    g_sample[g_samples++] = s;
    if (g_samples < 3) {
        Publish(true);
        return;
    }
    // Each anchor's acceleration over the last three poses, then the springs moved over the last frame:
    // lag'' = -w^2 lag - 2 z w lag' - (the anchor's acceleration).
    const Sample &s0 = g_sample[0], &s1 = g_sample[1], &s2 = g_sample[2];
    const double dt = s2.t - s1.t;
    const float d01 = static_cast<float>(s1.t - s0.t), d12 = static_cast<float>(dt), d02 = static_cast<float>(s2.t - s0.t);
    if (d01 <= 0 || d12 <= 0) {
        Publish(true);
        return;
    }
    int steps = static_cast<int>(std::ceil(dt / kStepSeconds));
    if (steps < 1) steps = 1;
    if (steps > kMaxSteps) steps = kMaxSteps;
    const float h = d12 / static_cast<float>(steps);
    for (int k = 0; k < kSpringCount; ++k) {
        if (g_index[k] < 0) continue;
        const Group grp = kSprings[k].group;
        const float zeta = g_cfg.settling[grp];
        const float w = 2.0f * kPi * kGroupTuning[hero][grp].hz * g_cfg.firmness[grp] * SizeFactor(grp, -kSizeSlower);
        V3 acc = ((s2.a[k] - s1.a[k]) * (1.0f / d12) - (s1.a[k] - s0.a[k]) * (1.0f / d01)) * (2.0f / d02);
        const float al = Len(acc);
        if (al > kMaxAccel) acc = acc * (kMaxAccel / al);
        Spring& sp = g_spring[k];
        sp.acc = sp.acc + (acc - sp.acc) * static_cast<float>(1.0 - std::exp(-dt / kAccelSmoothing));
        for (int i = 0; i < steps; ++i) {
            sp.v = sp.v + (sp.r * (-w * w) - sp.v * (2.0f * zeta * w) - sp.acc) * h;
            sp.r = sp.r + sp.v * h;
        }
        if (!(Len(sp.r) < kMaxLag) || !(Len(sp.v) < 100.0f)) {  // also NaN
            ++g_stats.resets;
            sp = Spring{};
        }
        if (grp == Breasts) {  // for the log: how much of the lag is up/down, sideways, out/in
            const V3 ax{m[0], m[1], m[2]}, ay{m[4], m[5], m[6]}, az{m[8], m[9], m[10]};
            const double u = Dot(sp.r, az), sd = Dot(sp.r, ax), o = Dot(sp.r, ay);
            g_rmsSum[0] += u * u;
            g_rmsSum[1] += sd * sd;
            g_rmsSum[2] += o * o;
            ++g_rmsCount;
        }
    }
    Publish(true);
}

}  // namespace bounce
