// ArmourFitTool.exe: the in-game armour fit (armourfit.cpp) run on decoded meshes, against the Python reference
// (tools\retie\all_retie.py's ties\<id>.npy), for the developer. Not shipped.
//
// Usage: ArmourFitTool <body .bin> <meshes folder> <ties folder> <ArmourFit.txt>
//   For each "fit" line: <meshes>\<id>.bin is fitted; its new skin stream is compared with <ties>\<id>.npy.
#include <windows.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "armourfit.h"

namespace {
bool ReadAll(const std::wstring& path, std::vector<uint8_t>& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), {});
    return true;
}
// A .npy file's data (version 1 or 2 header).
bool NpyData(const std::vector<uint8_t>& f, std::vector<uint8_t>& out) {
    if (f.size() < 12 || std::memcmp(f.data(), "\x93NUMPY", 6)) return false;
    size_t head = 0, at = 0;
    if (f[6] == 1) {
        head = f[8] | (f[9] << 8);
        at = 10 + head;
    } else {
        head = f[8] | (f[9] << 8) | (f[10] << 16) | (static_cast<size_t>(f[11]) << 24);
        at = 12 + head;
    }
    if (at > f.size()) return false;
    out.assign(f.begin() + static_cast<ptrdiff_t>(at), f.end());
    return true;
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 5) {
        std::fwprintf(stderr, L"usage: ArmourFitTool <body .bin> <meshes folder> <ties folder> <ArmourFit.txt>\n");
        return 2;
    }
    std::vector<uint8_t> bodyBytes;
    if (!ReadAll(argv[1], bodyBytes)) return 2;
    std::string error;
    const armourfit::BodyPtr body = armourfit::ReadBody(bodyBytes, error);
    if (!body) {
        std::printf("body: %s\n", error.c_str());
        return 1;
    }
    std::ifstream list(argv[4]);
    std::string line;
    size_t meshes = 0, same = 0, failed = 0, missing = 0, points = 0, diffPoints = 0, worst = 0;
    std::string worstId;
    double seconds = 0;
    while (std::getline(list, line)) {
        if (line.rfind("fit ", 0) != 0) continue;
        std::istringstream ss(line.substr(4));
        std::string id;
        ss >> id;
        std::vector<uint8_t> mesh, npy, want;
        const std::wstring wid(id.begin(), id.end());
        if (!ReadAll(std::wstring(argv[2]) + L"\\" + wid + L".bin", mesh) || !ReadAll(std::wstring(argv[3]) + L"\\" + wid + L".npy", npy) ||
            !NpyData(npy, want)) {
            ++missing;
            continue;
        }
        ++meshes;
        size_t at = 0, len = 0;
        armourfit::Stats st;
        const auto t0 = std::chrono::steady_clock::now();
        const bool ok = armourfit::Fit(*body, mesh, at, len, st, error);
        seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        if (!ok || len != want.size()) {
            ++failed;
            std::printf("%s: %s\n", id.c_str(), ok ? "a different stream size" : error.c_str());
            continue;
        }
        const size_t stride = len / st.points;
        size_t d = 0;
        const char* show = std::getenv("FIT_SHOW");
        for (size_t i = 0; i < st.points; ++i)
            if (std::memcmp(mesh.data() + at + i * stride, want.data() + i * stride, stride)) {
                if (show && id == show && d < 12) {
                    std::printf("  point %zu\n    C++:   ", i);
                    for (size_t t = 0; t < stride; ++t) std::printf("%3d ", mesh[at + i * stride + t]);
                    std::printf("\n    Python:");
                    for (size_t t = 0; t < stride; ++t) std::printf("%3d ", want[i * stride + t]);
                    std::printf("\n");
                }
                ++d;
            }
        points += st.points;
        diffPoints += d;
        if (!d) ++same;
        if (d > worst) {
            worst = d;
            worstId = id;
        }
    }
    std::printf("%zu meshes (%zu missing, %zu failed): %zu the same as Python; %zu of %zu points differ; most in one: %zu (%s); fit took %.1f s\n",
                meshes, missing, failed, same, diffPoints, points, worst, worstId.c_str(), seconds);
    return 0;
}
