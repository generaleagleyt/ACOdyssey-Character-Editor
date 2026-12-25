#include "armourfit.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace armourfit {
namespace {

// ---- Tuning (tools\retie\retie.py: change both together) ------------------------------------------------------------
constexpr double kFull = 0.04;      // metres: a gear point this close to the body takes the body's ties whole
constexpr double kFade = 0.03;      // ... fading back to its own ties over this much further
constexpr double kMaxLost = 0.30;   // left alone if more than this share of the body's ties there is on bones the gear lacks
constexpr double kMaxOwn = 0.50;    // ... or if this much of the gear point is on bones the body does not have (cloth bones)
constexpr int kNearest = 4;         // body points blended
constexpr double kMinDistance = 0.002;  // metres: the closest a body point counts as (its blend weight is 1 / distance)
// Bones the game leaves unposed on some townsfolk (parked kilometres away; seen on about 1 in 5 of a town's characters,
// never on the heroes): the shoulder helpers, the biceps helpers and two more. The game's own pieces barely use them, so
// a point never gets more of its tie on one of these than its own piece gave it; the rest goes to its other body bones.
// (A chiton tied 38% to the shoulder helpers stretched kilometres out of a townsman's chest.)
constexpr uint32_t kUnposed[] = {0x5DF05931, 0xE8F4CDED, 0x2CD4956B, 0x9CB84634, 0x1058F55D, 0x3DAD7B86, 0xBAF9F1CA, 0x3462D0F4};
// Cups: a cup point's tie to its side's breast helper is raised to the strongest of the skin above it within kCupReach.
constexpr uint32_t kBreastBones[2] = {0xD25153F7, 0x16FF9F56};  // right (x < 0), left breast helpers
constexpr double kCupReach = 0.08;
constexpr double kCupAbove = 0.005;  // "above": skin no more than this below the cup point
constexpr double kCupLow = 1.15, kCupHigh = 1.50, kCupFront = -0.02, kCupSide = 0.20;  // the cup area: heights, front (y), |x|
constexpr double kCupEnough = 0.01;  // a cup point already this close to the wanted tie is left alone
constexpr int kWeightTotal = 255;    // a point's weight bytes add up to this
// The mesh layout (tools\retie\gearmesh.py, meshload.py).
constexpr uint32_t kMeshBoneTag = 0x9EF0E7A1;  // zlib.crc32(b"MeshBone"), little-endian: then the bone's id
constexpr double kPositionScale = 16384.0;     // positions: 3 of 6 int16 per point, / this = metres
constexpr uint32_t kMinFirstStream = 24;       // the stream before the positions: at least this many bytes, a multiple of 8
constexpr int kMaxTies = 8;
// The body's grid (for the nearest points; not part of the rule).
constexpr double kCell = 0.03;

uint32_t U32(const uint8_t* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}

struct Mesh {
    std::vector<uint32_t> bones;  // the bone list (index -> id)
    size_t n = 0, skinAt = 0, stride = 0;
    std::vector<double> pos;      // 3 per point
    std::vector<uint8_t> bi, bw;  // kMaxTies per point (stride / 2 used: 8, or 4 on LOD1 and on)
};

// gearmesh.mesh(): the MeshBone ids, then the first set of consecutive size-prefixed streams (a = 8 or 16 bytes per point,
// then 12-byte positions, then 16- or 8-byte skin: ties' bone indices, then their weights). As gearmesh, every place is
// tried and one whose skin would run past the end fails the whole mesh.
bool ReadMesh(const uint8_t* d, size_t len, Mesh& m, std::string& error) {
    m = Mesh{};
    for (size_t p = 0; p + 8 <= len; ++p) {
        if (U32(d + p) != kMeshBoneTag) continue;
        if (p + 8 > len) break;
        m.bones.push_back(U32(d + p + 4));
        p += 3;  // (the loop's ++p: the next search starts 4 on, as meshload.load)
    }
    bool found = false;
    for (size_t o = 0; o + 12 < len; ++o) {
        const uint64_t s0 = U32(d + o);
        if (s0 < kMinFirstStream || s0 % 8 || o + 8 + s0 >= len) continue;
        for (uint64_t a : {8ull, 16ull}) {
            if (s0 % a) continue;
            const uint64_t n = s0 / a;
            if (U32(d + o + 4 + s0) != 12 * n) continue;
            const uint64_t o2 = o + 8 + s0 + 12 * n;
            if (o2 + 4 > len) continue;
            const uint64_t v = U32(d + o2);
            const uint64_t st = v == 16 * n ? 16 : v == 8 * n ? 8 : 0;
            if (!st) continue;
            if (o2 + 4 + n * st > len) {
                error = "a vertex stream runs past the end";
                return false;
            }
            if (found) continue;
            found = true;
            m.n = static_cast<size_t>(n);
            m.stride = static_cast<size_t>(st);
            m.skinAt = static_cast<size_t>(o2 + 4);
            m.pos.resize(3 * m.n);
            m.bi.assign(kMaxTies * m.n, 0);
            m.bw.assign(kMaxTies * m.n, 0);
            const uint8_t* pp = d + o + 8 + s0;
            const size_t k = m.stride / 2;
            for (size_t i = 0; i < m.n; ++i) {
                for (int c = 0; c < 3; ++c) {
                    int16_t q;
                    std::memcpy(&q, pp + 12 * i + 2 * c, 2);
                    m.pos[3 * i + c] = q / kPositionScale;
                }
                const uint8_t* s = d + m.skinAt + m.stride * i;
                for (size_t t = 0; t < k; ++t) {
                    m.bi[kMaxTies * i + t] = s[t];
                    m.bw[kMaxTies * i + t] = s[k + t];
                }
            }
        }
    }
    if (!found) {
        error = "no vertex streams";
        return false;
    }
    return true;
}

// numpy's sum of a short row (a reduce: the first, plus the rest added in order from 0).
template <class It>
double RowSum(It first, It last) {
    if (first == last) return 0;
    double rest = 0;
    for (It i = first + 1; i != last; ++i) rest += *i;
    return *first + rest;
}
double Distance2(const double* a, const double* b) {
    const double x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return x * x + (y * y + z * z);
}

// An insertion-ordered bone -> weight list (a Python dict).
using Ties = std::vector<std::pair<uint32_t, double>>;
void Add(Ties& t, uint32_t bone, double w) {
    for (auto& [b, v] : t)
        if (b == bone) {
            v += w;
            return;
        }
    t.emplace_back(bone, w);
}
Ties TiesOf(const Mesh& m, size_t i) {
    Ties t;
    for (int k = 0; k < kMaxTies; ++k) {
        const uint8_t w = m.bw[kMaxTies * i + k], b = m.bi[kMaxTies * i + k];
        if (w > 0 && b < m.bones.size()) Add(t, m.bones[b], w / 255.0);
    }
    return t;
}

double Share(const Ties& t, uint32_t bone) {
    for (const auto& [b, w] : t)
        if (b == bone) return w;
    return 0;
}

bool IsUnposed(uint32_t bone) {
    for (const uint32_t u : kUnposed)
        if (u == bone) return true;
    return false;
}

}  // namespace

struct Body {
    Mesh m;
    std::vector<Ties> ties;
    std::unordered_set<uint32_t> bones;
    std::vector<double> breast[2];  // per point: its weight on each breast helper
    // the grid
    double lo[3] = {}, cell = kCell;
    int dim[3] = {};
    std::vector<std::vector<int>> cells;
    int CellOf(double v, int axis) const {
        return std::clamp(static_cast<int>(std::floor((v - lo[axis]) / cell)), 0, dim[axis] - 1);
    }
    const std::vector<int>& At(int x, int y, int z) const { return cells[(static_cast<size_t>(z) * dim[1] + y) * dim[0] + x]; }
};

void BodyDeleter::operator()(Body* b) const { delete b; }

BodyPtr ReadBody(const std::vector<uint8_t>& data, std::string& error) {
    BodyPtr b(new Body);
    if (!ReadMesh(data.data(), data.size(), b->m, error)) return nullptr;
    const Mesh& m = b->m;
    for (uint32_t id : m.bones) b->bones.insert(id);
    b->ties.reserve(m.n);
    for (size_t i = 0; i < m.n; ++i) b->ties.push_back(TiesOf(m, i));
    for (int side = 0; side < 2; ++side) {
        const auto it = std::find(m.bones.begin(), m.bones.end(), kBreastBones[side]);
        if (it == m.bones.end()) {
            error = "the body has no breast helper bones";
            return nullptr;
        }
        const uint8_t index = static_cast<uint8_t>(it - m.bones.begin());
        b->breast[side].resize(m.n);
        double row[kMaxTies];
        for (size_t i = 0; i < m.n; ++i) {
            for (int k = 0; k < kMaxTies; ++k)
                row[k] = m.bi[kMaxTies * i + k] == index ? m.bw[kMaxTies * i + k] / 255.0 : 0.0;
            b->breast[side][i] = RowSum(row, row + kMaxTies);
        }
    }
    if (m.n < static_cast<size_t>(kNearest)) {
        error = "the body has too few points";
        return nullptr;
    }
    double hi[3];
    for (int c = 0; c < 3; ++c) {
        b->lo[c] = std::numeric_limits<double>::max();
        hi[c] = -std::numeric_limits<double>::max();
    }
    for (size_t i = 0; i < m.n; ++i)
        for (int c = 0; c < 3; ++c) {
            b->lo[c] = std::min(b->lo[c], m.pos[3 * i + c]);
            hi[c] = std::max(hi[c], m.pos[3 * i + c]);
        }
    for (int c = 0; c < 3; ++c) b->dim[c] = std::max(1, static_cast<int>(std::ceil((hi[c] - b->lo[c]) / b->cell)) + 1);
    b->cells.assign(static_cast<size_t>(b->dim[0]) * b->dim[1] * b->dim[2], {});
    for (size_t i = 0; i < m.n; ++i) {
        const double* p = &m.pos[3 * i];
        const int x = b->CellOf(p[0], 0), y = b->CellOf(p[1], 1), z = b->CellOf(p[2], 2);
        b->cells[(static_cast<size_t>(z) * b->dim[1] + y) * b->dim[0] + x].push_back(static_cast<int>(i));
    }
    return b;
}

namespace {

// The kNearest body points nearest p (by distance, then index), with their squared distances. False = none is within
// kFull + kFade (the gear point is too far from the body to change: the others are not needed then).
bool Nearest(const Body& b, const double* p, int (&out)[kNearest], double (&d2)[kNearest]) {
    std::vector<std::pair<double, int>> best;  // sorted, at most kNearest
    auto offer = [&](int j) {
        const double d = Distance2(&b.m.pos[3 * static_cast<size_t>(j)], p);
        const std::pair<double, int> e{d, j};
        if (best.size() == kNearest && !(e < best.back())) return;
        best.insert(std::upper_bound(best.begin(), best.end(), e), e);
        if (best.size() > kNearest) best.pop_back();
    };
    // Rings of cells around p's cell (the nearest cell when p is outside the grid). After ring r every point not seen
    // is in a cell r + 1 or more cells away on some axis: at least r cells from p.
    int c[3];
    for (int a = 0; a < 3; ++a) c[a] = b.CellOf(p[a], a);
    const int maxRing = std::max({b.dim[0], b.dim[1], b.dim[2]});
    for (int r = 0; r <= maxRing; ++r) {
        for (int z = c[2] - r; z <= c[2] + r; ++z) {
            if (z < 0 || z >= b.dim[2]) continue;
            for (int y = c[1] - r; y <= c[1] + r; ++y) {
                if (y < 0 || y >= b.dim[1]) continue;
                for (int x = c[0] - r; x <= c[0] + r; ++x) {
                    if (x < 0 || x >= b.dim[0]) continue;
                    if (std::max({std::abs(x - c[0]), std::abs(y - c[1]), std::abs(z - c[2])}) != r) continue;
                    for (int j : b.At(x, y, z)) offer(j);
                }
            }
        }
        const double sure = r * b.cell;
        if (sure > kFull + kFade && (best.empty() || std::sqrt(best.front().first) > kFull + kFade)) return false;
        if (best.size() == kNearest && best.back().first < sure * sure) break;
    }
    for (int k = 0; k < kNearest; ++k) {
        out[k] = best[k].second;
        d2[k] = best[k].first;
    }
    return true;
}

// The body points within kCupReach of p and no more than kCupAbove below it.
template <class F>
void Above(const Body& b, const double* p, F&& each) {
    int c0[3], c1[3];
    for (int a = 0; a < 3; ++a) {
        c0[a] = b.CellOf(p[a] - kCupReach, a);
        c1[a] = b.CellOf(p[a] + kCupReach, a);
    }
    for (int z = c0[2]; z <= c1[2]; ++z)
        for (int y = c0[1]; y <= c1[1]; ++y)
            for (int x = c0[0]; x <= c1[0]; ++x)
                for (int j : b.At(x, y, z)) {
                    const double* q = &b.m.pos[3 * static_cast<size_t>(j)];
                    if (Distance2(q, p) < kCupReach * kCupReach && q[2] > p[2] - kCupAbove) each(j);
                }
}

}  // namespace

bool Fit(const Body& body, std::vector<uint8_t>& data, size_t& at, size_t& len, Stats& st, std::string& error) {
    Mesh g;
    if (!ReadMesh(data.data(), data.size(), g, error)) return false;
    st = Stats{};
    st.points = g.n;
    const size_t k = g.stride / 2;
    std::unordered_map<uint32_t, int> slot;  // bone id -> its index in the gear's list (the last, as a Python dict)
    for (size_t i = 0; i < g.bones.size(); ++i) slot[g.bones[i]] = static_cast<int>(i);
    std::vector<uint8_t> nbi = g.bi, nbw = g.bw;

    // retie.retie
    for (size_t i = 0; i < g.n; ++i) {
        const double* p = &g.pos[3 * i];
        int near[kNearest];
        double d2[kNearest], dist[kNearest];
        if (!Nearest(body, p, near, d2)) continue;
        double dmin = std::numeric_limits<double>::max();
        for (int q = 0; q < kNearest; ++q) {
            dist[q] = std::sqrt(d2[q]);
            dmin = std::min(dmin, dist[q]);
        }
        if (dmin > kFull + kFade) continue;
        const double f = dmin <= kFull ? 1.0 : 1.0 - (dmin - kFull) / kFade;
        double wk[kNearest];
        for (int q = 0; q < kNearest; ++q) wk[q] = 1.0 / std::max(dist[q], kMinDistance);
        const double wsum = RowSum(wk, wk + kNearest);
        for (double& w : wk) w /= wsum;
        Ties bodyTies;
        for (int q = 0; q < kNearest; ++q)
            for (const auto& [b, w] : body.ties[static_cast<size_t>(near[q])]) Add(bodyTies, b, w * wk[q]);
        double total = 0, lost = 0;
        for (const auto& [b, w] : bodyTies) {
            total += w;
            if (!slot.count(b)) lost += w;
        }
        if (total <= 0 || lost / total > kMaxLost) continue;
        const Ties own = TiesOf(g, i);
        Ties keep;
        double kept = 0;
        for (const auto& [b, w] : own)
            if (!body.bones.count(b)) {
                keep.emplace_back(b, w);
                kept += w;
            }
        if (kept >= kMaxOwn) continue;
        Ties blend;
        for (const auto& [b, w] : bodyTies)
            if (slot.count(b)) Add(blend, b, w / (total - lost) * f);
        if (kept < 1)
            for (const auto& [b, w] : own)
                if (body.bones.count(b)) Add(blend, b, w / (1 - kept) * (1 - f));
        Ties out = keep;
        for (const auto& [b, w] : blend) Add(out, b, w * (1 - kept));
        for (const uint32_t u : kUnposed) {
            const double mine = Share(own, u);
            auto it = std::find_if(out.begin(), out.end(), [u](const auto& t) { return t.first == u; });
            if (it == out.end() || it->second <= mine) continue;
            std::vector<std::pair<size_t, double>> others;  // the point's other body bones, with their weights now
            for (size_t t = 0; t < out.size(); ++t)
                if (out[t].first != u && body.bones.count(out[t].first) && !IsUnposed(out[t].first) && out[t].second > 0)
                    others.emplace_back(t, out[t].second);
            double osum = 0;
            for (const auto& o : others) osum += o.second;
            if (osum <= 0) continue;
            const double excess = it->second - mine;
            it->second = mine;
            for (const auto& [t, w] : others) out[t].second += excess * w / osum;
            ++st.unposed;
        }
        std::stable_sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        if (out.size() > k) out.resize(k);
        double s = 0;
        for (const auto& t : out) s += t.second;
        std::vector<int> q(out.size());
        int qsum = 0;
        for (size_t t = 0; t < out.size(); ++t) {
            q[t] = static_cast<int>(std::nearbyint(out[t].second / s * kWeightTotal));
            qsum += q[t];
        }
        q[0] += kWeightTotal - qsum;
        std::vector<std::pair<int, int>> pairs;
        for (size_t t = 0; t < out.size(); ++t)
            if (q[t] > 0) pairs.emplace_back(slot.at(out[t].first), q[t]);
        std::sort(pairs.begin(), pairs.end());
        uint8_t* ri = &nbi[kMaxTies * i];
        uint8_t* rw = &nbw[kMaxTies * i];
        std::fill(ri, ri + kMaxTies, uint8_t{0});
        std::fill(rw, rw + kMaxTies, uint8_t{0});
        for (size_t t = 0; t < pairs.size() && t < k; ++t) {
            ri[t] = static_cast<uint8_t>(pairs[t].first);
            rw[t] = static_cast<uint8_t>(pairs[t].second);
        }
    }

    // retie.cups
    int breastSlot[2] = {-1, -1};
    for (int side = 0; side < 2; ++side)
        if (auto it = slot.find(kBreastBones[side]); it != slot.end()) breastSlot[side] = it->second;
    for (size_t i = 0; i < g.n; ++i) {
        const double* p = &g.pos[3 * i];
        if (!(p[2] > kCupLow && p[2] < kCupHigh && p[1] < kCupFront && std::abs(p[0]) < kCupSide)) continue;
        const int side = p[0] < 0 ? 0 : 1;
        bool any = false;
        double want = 0;
        Above(body, p, [&](int j) {
            const double v = body.breast[side][static_cast<size_t>(j)];
            want = any ? std::max(want, v) : v;
            any = true;
        });
        if (!any || breastSlot[side] < 0) continue;
        const int bs = breastSlot[side];
        uint8_t* ix = &nbi[kMaxTies * i];  // (changed in place, as retie.py's view of the array)
        double w[kMaxTies];
        for (size_t t = 0; t < k; ++t) w[t] = nbw[kMaxTies * i + t] / 255.0;
        bool on[kMaxTies] = {};
        double onW[kMaxTies];
        size_t nOn = 0;
        for (size_t t = 0; t < k; ++t)
            if (ix[t] == bs && w[t] > 0) {
                on[t] = true;
                onW[nOn++] = w[t];
            }
        const double cur = RowSum(onW, onW + nOn);
        if (want <= cur + kCupEnough) continue;
        if (!nOn) {
            int j = -1;
            for (size_t t = 0; t < k && j < 0; ++t)
                if (w[t] == 0) j = static_cast<int>(t);
            if (j < 0) {  // the weakest tie that is not on a breast helper
                double lowest = std::numeric_limits<double>::max();
                for (size_t t = 0; t < k; ++t) {
                    const bool breastTie = (breastSlot[0] >= 0 && ix[t] == breastSlot[0]) || (breastSlot[1] >= 0 && ix[t] == breastSlot[1]);
                    const double v = breastTie ? 9.0 : w[t];
                    if (v < lowest) {
                        lowest = v;
                        j = static_cast<int>(t);
                    }
                }
            }
            w[j] = 0;
            ix[j] = static_cast<uint8_t>(bs);
            on[j] = true;
        }
        double otherW[kMaxTies];
        size_t nOther = 0;
        for (size_t t = 0; t < k; ++t)
            if (!on[t] && w[t] > 0) otherW[nOther++] = w[t];
        const double rest = RowSum(otherW, otherW + nOther);
        if (rest <= 0) continue;
        const double add = std::min(want - cur, rest);
        for (size_t t = 0; t < k; ++t)
            if (!on[t] && w[t] > 0) w[t] *= (rest - add) / rest;
        for (size_t t = 0; t < k; ++t)
            if (on[t]) {
                w[t] += add;
                break;
            }
        size_t o[kMaxTies];
        for (size_t t = 0; t < k; ++t) o[t] = t;
        std::stable_sort(o, o + k, [&](size_t a, size_t b) {
            const bool za = w[a] == 0, zb = w[b] == 0;
            return za != zb ? !za : ix[a] < ix[b];
        });
        const double total = RowSum(w, w + k);
        int q[kMaxTies], qsum = 0;
        size_t top = 0;
        for (size_t t = 0; t < k; ++t) {
            q[t] = static_cast<int>(std::nearbyint(w[o[t]] / total * kWeightTotal));
            qsum += q[t];
            if (q[t] > q[top]) top = t;
        }
        q[top] += kWeightTotal - qsum;
        uint8_t newI[kMaxTies];
        for (size_t t = 0; t < k; ++t) newI[t] = q[t] > 0 ? ix[o[t]] : 0;
        for (size_t t = 0; t < k; ++t) {
            ix[t] = newI[t];
            nbw[kMaxTies * i + t] = static_cast<uint8_t>(q[t]);
        }
        ++st.cups;
    }

    // The new skin stream (every point's weights add up to kWeightTotal, as the game's).
    for (size_t i = 0; i < g.n; ++i) {
        int sum = 0;
        for (size_t t = 0; t < k; ++t) sum += nbw[kMaxTies * i + t];
        if (sum != kWeightTotal) {
            error = "a point's weights do not add up";
            return false;
        }
    }
    at = g.skinAt;
    len = g.n * g.stride;
    for (size_t i = 0; i < g.n; ++i) {
        uint8_t* s = data.data() + g.skinAt + g.stride * i;
        bool changed = false;
        for (size_t t = 0; t < k; ++t) {
            changed = changed || s[t] != nbi[kMaxTies * i + t] || s[k + t] != nbw[kMaxTies * i + t];
            s[t] = nbi[kMaxTies * i + t];
            s[k + t] = nbw[kMaxTies * i + t];
        }
        if (changed) ++st.changed;
    }
    return true;
}

}  // namespace armourfit
