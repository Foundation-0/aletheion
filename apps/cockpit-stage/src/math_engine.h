#pragma once

#include "shm_arena.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace cockpit {

// Exact 64-bit rational number (zero float in Steklov-Schur Galois-descent invariants).
struct RatQ {
    int64_t num = 0;
    int64_t den = 1;

    static RatQ make(int64_t n, int64_t d = 1);
    RatQ operator+(const RatQ &o) const;
    RatQ operator-(const RatQ &o) const;
    RatQ operator*(const RatQ &o) const;
    RatQ operator/(const RatQ &o) const;
    bool operator==(const RatQ &o) const { return num == o.num && den == o.den; }
    bool operator<(const RatQ &o) const;
    bool operator<=(const RatQ &o) const { return (*this < o) || (*this == o); }
    double toDouble() const { return static_cast<double>(num) / static_cast<double>(den); }
    std::string toString() const;
};

struct PolytopeSpec {
    std::string id;
    std::string name;
    std::string ambient;
    int vertices;
    std::string dichotomyClass;  // "Class I", "Class II", "Class III"
    std::string thetaPack;
    std::string thetaCov;
    std::string minPoly;
    std::string zenerA;
    std::string obstruction;
    std::string leanTheorem;
};

struct SteklovSummary {
    int N = 12;
    int M = 6;
    RatQ s0;
    std::string galoisClass;
    std::string galoisLabel;
    std::string fieldName;
    bool isRationalSn = false;
    bool isStrictDescent = false;
    std::string exactRowText;
    std::string obstructionNote;
    RatQ archLoD1;
    RatQ archHiD1;
    double g1Value = 0.0;
    double rieszLimitD1 = 0.0;
    double maxSymbolDefect = 0.0;
};

// Floating 3D caption anchored to a mesh vertex (projected live by the GPU stage each frame).
struct MeshLabel {
    uint32_t vertex = 0;
    std::string text;
    float r = 0.85f, g = 0.92f, b = 1.0f;
};

struct MeshBundle {
    std::vector<Vertex4D> vertices;
    std::vector<uint32_t> edges;
    uint32_t highlightOffset = 0;
    uint32_t highlightCount = 0;
    uint32_t renderPrimitive = 0;
    uint32_t vertexFormat = kVertexFormatClassTagged;  // sizes carry VertexClass tags
    std::vector<MeshLabel> labels;
};

// Exact root systems in their standard R^n embeddings (A_n in R^{n+1}, D_n / E_6..8 in R^n / R^8).
// Returns false for unknown ids. `simple` receives a base of simple roots, `coxeterH` the Coxeter number.
bool buildRootSystem(const std::string &id, std::vector<std::vector<double>> *roots,
                     std::vector<std::vector<double>> *simple, int *coxeterH);

// Renderer-side decoration for S^3-native meshes: for every VC_WITNESS vertex on the unit sphere,
// appends (a) three orthogonal circumsphere rings at the covering angle through its ray endpoints and
// (b) a packing-radius ring around each ray endpoint (half the nearest-neighbour angle), so covering
// vs packing radius are visible at a glance. Input must be class-tagged. Returns #vertices appended.
uint32_t appendWitnessOverlay(std::vector<Vertex4D> *vertices, std::vector<uint32_t> *edges);

// Scene-1 Steklov boundary ring placement (shared with the GPU eigenmode wave shader).
constexpr float kSteklovRingCenter[3] = {-0.62f, -0.30f, 0.0f};
constexpr float kSteklovRingRadius = 0.82f;

const std::vector<PolytopeSpec> &polytopeAtlas();

// Exact-Q Steklov-Schur oracle (Steklov-Schur pi-descent track).
SteklovSummary computeSteklovExact(int N);

// GPU float32 geometry builders for the 3 live interactive GPU scenes.
MeshBundle buildPolytopeMesh(int atlasIndex, bool showCoveringWitness, bool showShallowSplit);
MeshBundle buildSteklovMorphMesh(int N);
MeshBundle buildKahlerBregmanMesh(float gamma);

// Scene 3: Discovery live swarm constellation. status: 0 = unanimous PASS (emerald),
// 1 = in audit rounds R2/R3 (cyan), 2 = exploring / R1 (violet).
struct DiscoveryNode {
    int theorems = 0;
    int status = 2;
    std::string label;  // floating caption, e.g. "STEKLOV-PI · 230"
};
// bridges: pairs of node indices joined by golden exact-operator arcs (optionally captioned).
MeshBundle buildDiscoveryGraphMesh(const std::vector<DiscoveryNode> &nodes,
                                const std::vector<std::pair<int, int>> &bridges,
                                const std::vector<std::string> &bridgeNames = {},
                                const std::string &hubLabel = {});

}  // namespace cockpit
