#pragma once
// Armour fit: gear meshes re-tied to Kassandra's body on the player's PC, so armour, dresses and other gear move
// with the body shape sliders (shapes.cpp grows the skin through its bones; gear tied to the same bones grows with it).
// The port of tools\retie\retie.py (retie + cups): each gear point near the body takes the body's bone ties there
// (blended from the nearest body points, fading back to its own ties further out; points mostly on cloth bones keep
// theirs), and breast cups take at least the strongest breast tie of the skin above them, so a cup holds the breast as
// a whole. Only the skin stream's bytes change. Idea: Dynamic Clipping Fix's bone weight matching (our own code).
// Files only: no game code is called. Any thread.
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace armourfit {

struct Body;
struct BodyDeleter {
    void operator()(Body* b) const;
};
using BodyPtr = std::unique_ptr<Body, BodyDeleter>;

// The body the gear is fitted to, from its mesh record's last block (decoded). Null = not a mesh this can read.
BodyPtr ReadBody(const std::vector<uint8_t>& data, std::string& error);

struct Stats {
    size_t points = 0;   // the gear's points
    size_t changed = 0;  // points whose skin bytes changed
    size_t cups = 0;     // points raised to the breast
    size_t unposed = 0;  // ties held back on bones the game leaves unposed on some townsfolk (armourfit.cpp kUnposed)
};
// Re-ties a gear mesh: its record's last block (decoded), changed in place. at/len: the skin stream (the bytes that
// may have changed). False = not a mesh this can read (error says why; data unchanged).
bool Fit(const Body& body, std::vector<uint8_t>& data, size_t& at, size_t& len, Stats& stats, std::string& error);

}  // namespace armourfit
