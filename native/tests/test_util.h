// Shared by the native test files: CHECK macros, mesh helpers and test registration.
// Tests in other files register with FSV_TEST(name) { ... } and run after the ones in
// tests.cpp, inside the same EGL context.
#pragma once

#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "loaders.h"
#include "mapped_file.h"
#include "model.h"

namespace fsv {

inline int gFailures = 0, gChecks = 0;
#define CHECK(c)                                                                  \
    do {                                                                          \
        ++gChecks;                                                                \
        if (!(c)) { ++gFailures; std::printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } \
    } while (0)
#define CHECK_NEAR(a, b, eps)                                                                         \
    do {                                                                                              \
        ++gChecks;                                                                                    \
        double _a = (a), _b = (b);                                                                    \
        if (std::fabs(_a - _b) > (eps)) {                                                             \
            ++gFailures;                                                                              \
            std::printf("  FAIL %s:%d: %s = %g, expected %g\n", __FILE__, __LINE__, #a, _a, _b);       \
        }                                                                                             \
    } while (0)

// Axis-aligned box as 12 outward-facing triangles.
inline std::vector<float> boxTris(Vec3 mn, Vec3 mx) {
    Vec3 c[8] = {{mn.x, mn.y, mn.z}, {mx.x, mn.y, mn.z}, {mx.x, mx.y, mn.z}, {mn.x, mx.y, mn.z},
                 {mn.x, mn.y, mx.z}, {mx.x, mn.y, mx.z}, {mx.x, mx.y, mx.z}, {mn.x, mx.y, mx.z}};
    int f[12][3] = {{0, 2, 1}, {0, 3, 2}, {4, 5, 6}, {4, 6, 7}, {0, 1, 5}, {0, 5, 4},
                    {1, 2, 6}, {1, 6, 5}, {2, 3, 7}, {2, 7, 6}, {3, 0, 4}, {3, 4, 7}};
    std::vector<float> out;
    for (auto& t : f)
        for (int k = 0; k < 3; ++k) out.insert(out.end(), {c[t[k]].x, c[t[k]].y, c[t[k]].z});
    return out;
}

inline std::vector<uint8_t> binaryStl(const std::vector<float>& tris) {
    size_t n = tris.size() / 9;
    std::vector<uint8_t> b(84 + n * 50, 0);
    uint32_t c = (uint32_t)n;
    std::memcpy(b.data() + 80, &c, 4);
    for (size_t i = 0; i < n; ++i) std::memcpy(b.data() + 84 + i * 50 + 12, &tris[i * 9], 36);
    return b;
}

inline std::string asciiStl(const std::vector<std::vector<float>>& solids) {
    std::string s;
    int k = 0;
    for (auto& tris : solids) {
        s += "solid part" + std::to_string(k++) + "\n";
        for (size_t i = 0; i < tris.size(); i += 9) {
            s += "  facet normal 0 0 0\n    outer loop\n";
            for (int v = 0; v < 3; ++v) {
                char buf[128];
                std::snprintf(buf, sizeof buf, "      vertex %g %g %g\n", tris[i + v * 3], tris[i + v * 3 + 1], tris[i + v * 3 + 2]);
                s += buf;
            }
            s += "    endloop\n  endfacet\n";
        }
        s += "endsolid\n";
    }
    return s;
}

inline std::unique_ptr<Model> load(const std::vector<uint8_t>& bytes, const std::string& ext, float crease = 35.f) {
    auto f = MappedFile::fromBuffer(std::vector<uint8_t>(bytes));
    LoadRequest req;
    req.name = "test." + ext;
    req.ext = ext;
    req.process.creaseAngleDeg = crease;
    return loadModel(*f, req, nullptr);
}

inline std::vector<uint8_t> bytesOf(const std::string& s) { return std::vector<uint8_t>(s.begin(), s.end()); }

// A washer: outer cylinder, a through hole, flat top and bottom rings (outward winding).
inline std::vector<float> washerTris(float ro, float ri, float h, int seg) {
    std::vector<float> out;
    auto P = [&](float r, int i, float z) {
        float a = 2.f * kPi * (float)(i % seg) / (float)seg;
        return Vec3(r * std::cos(a), r * std::sin(a), z);
    };
    auto tri = [&](Vec3 a, Vec3 b, Vec3 c) { out.insert(out.end(), {a.x, a.y, a.z, b.x, b.y, b.z, c.x, c.y, c.z}); };
    for (int i = 0; i < seg; ++i) {
        tri(P(ro, i, 0), P(ro, i + 1, 0), P(ro, i + 1, h));  // outer wall, facing out
        tri(P(ro, i, 0), P(ro, i + 1, h), P(ro, i, h));
        tri(P(ri, i, 0), P(ri, i + 1, h), P(ri, i + 1, 0));  // hole wall, facing the axis
        tri(P(ri, i, 0), P(ri, i, h), P(ri, i + 1, h));
        tri(P(ri, i, h), P(ro, i, h), P(ro, i + 1, h));      // top ring, facing up
        tri(P(ri, i, h), P(ro, i + 1, h), P(ri, i + 1, h));
        tri(P(ri, i, 0), P(ro, i + 1, 0), P(ro, i, 0));      // bottom ring, facing down
        tri(P(ri, i, 0), P(ri, i + 1, 0), P(ro, i + 1, 0));
    }
    return out;
}

// Runs one named test and prints [ ok ] or [FAIL].
inline void test(const char* name, const std::function<void()>& fn) {
    int before = gFailures;
    try {
        fn();
    } catch (const std::exception& e) {
        ++gFailures;
        std::printf("  EXCEPTION: %s\n", e.what());
    }
    std::printf("%s %s\n", gFailures == before ? "[ ok ]" : "[FAIL]", name);
}

struct TestCase {
    const char* name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& testRegistry() {
    static std::vector<TestCase> r;
    return r;
}

struct TestRegistrar {
    TestRegistrar(const char* name, std::function<void()> fn) { testRegistry().push_back({name, std::move(fn)}); }
};

#define FSV_TEST_CAT2(a, b) a##b
#define FSV_TEST_CAT(a, b) FSV_TEST_CAT2(a, b)
// FSV_TEST("what it checks") { ...CHECKs... }
#define FSV_TEST(name)                                                                                \
    static void FSV_TEST_CAT(fsvTestFn_, __LINE__)();                                                  \
    static ::fsv::TestRegistrar FSV_TEST_CAT(fsvTestReg_, __LINE__)(name, FSV_TEST_CAT(fsvTestFn_, __LINE__)); \
    static void FSV_TEST_CAT(fsvTestFn_, __LINE__)()

}  // namespace fsv
