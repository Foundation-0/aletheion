#pragma once

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace cockpit {

// Magic constants matching Spliceware-style fixed-layout zero-copy mmap arena.
static constexpr uint64_t kArenaMagic = 0x414C5448434B5054ULL;  // "ALTHCKPT"
static constexpr uint32_t kArenaVersion = 1;
static constexpr uint32_t kDoorbellMagic = 0x4442454CU;          // "DBEL"

static constexpr uint32_t kMaxVertices = 16384;
static constexpr uint32_t kMaxEdgeIndices = 65536;
static constexpr uint32_t kMaxShaderBytes = 32768;
static constexpr uint32_t kMaxQmlBytes = 65536;
static constexpr uint32_t kTelemetryRingCap = 256;

enum SceneId : uint32_t {
    SCENE_V120_ADE = 0,
    SCENE_STEKLOV_GALOIS = 1,
    SCENE_KAHLER_BREGMAN = 2,
    SCENE_DISCOVERY_HUB = 3,
    SCENE_CUSTOM_LIVE = 4,
};

enum LayoutModeId : uint32_t {
    LAYOUT_MODE_A = 0,     // Stage-Top (eDP-1) / Command-Pad (DP-3)
    LAYOUT_MODE_B = 1,     // Work-Top (eDP-1) / Compact Touch Stage (DP-3)
    LAYOUT_SINGLE = 2,     // Single OLED (DP-3 power-gated off)
};

enum DoorbellFlags : uint32_t {
    DB_GEOMETRY = 1u << 0,
    DB_SHADER = 1u << 1,
    DB_QML = 1u << 2,
    DB_PARAMS = 1u << 3,
    DB_LAYOUT = 1u << 4,
    DB_TELEMETRY = 1u << 5,
};

// Tightly packed 32-byte GPU vertex for zero-copy glBufferSubData upload:
// (x, y, z, w) in R^4 / S^3 + (r, g, b, point_size).
struct alignas(16) Vertex4D {
    float x;
    float y;
    float z;
    float w;
    float r;
    float g;
    float b;
    float size;
};
static_assert(sizeof(Vertex4D) == 32, "Vertex4D must be exactly 32 bytes");

// Stage v2.0 per-vertex visual class, packed into Vertex4D::size as `base + kClassStride * class`
// whenever GeometrySlot::vertex_format == kVertexFormatClassTagged. Plain (format 0) producers such
// as tools/cockpit_push.py are untouched: every vertex then decodes as VC_NORMAL with its raw size.
static constexpr uint32_t kVertexFormatPlain = 0;
static constexpr uint32_t kVertexFormatClassTagged = 1;
static constexpr float kClassStride = 64.0f;

enum VertexClass : uint32_t {
    VC_NORMAL = 0,     // steady orb + depth-fogged glow edge
    VC_WITNESS = 1,    // covering / deep-hole witness: breathing hot orb, rays pulse outward
    VC_FLOW = 2,       // energy flowing along consecutive vertices (bridges, staircases)
    VC_WAVE = 3,       // Steklov boundary eigenmode displacement sin(k*theta - omega*t)
    VC_HALO = 4,       // faint translucent wire (halos, orbits, spokes, chords)
    VC_DUST = 5,       // twinkling satellite sparkles
    VC_ASYMPTOTE = 6,  // golden asymptote plane (slow luminous sweep)
    VC_ROTOR = 7,      // rotates about the vertical axis (PT-Krein stability ring)
    VC_CONTOUR = 8,    // animated level-set contour bands travelling with height
    VC_HUB = 9,        // central aggregate hub (slow heartbeat)
    VC_PULSE = 10,     // active audit-round heartbeat (cyan)
    VC_COUNT = 11,
};

inline float classedSize(float base, VertexClass c) {
    return base + kClassStride * static_cast<float>(c);
}
inline uint32_t vertexClassOf(float taggedSize) {
    if (!(taggedSize >= kClassStride)) return VC_NORMAL;
    const uint32_t c = static_cast<uint32_t>(taggedSize / kClassStride);
    return c < VC_COUNT ? c : VC_NORMAL;
}
inline float baseSizeOf(float taggedSize) {
    return taggedSize >= kClassStride ? std::fmod(taggedSize, kClassStride) : taggedSize;
}

struct GeometrySlot {
    uint32_t vertex_count;
    uint32_t edge_index_count;
    uint32_t highlight_offset;
    uint32_t highlight_count;
    uint32_t render_primitive;  // 0 = points+lines, 1 = triangles+wireframe
    uint32_t vertex_format;     // kVertexFormatPlain | kVertexFormatClassTagged
    uint32_t reserved[2];
    Vertex4D vertices[kMaxVertices];
    uint32_t edge_indices[kMaxEdgeIndices];
};

enum TelemetryKind : uint32_t {
    TELEM_NONE = 0,
    TELEM_TOUCH_ORBIT = 1,
    TELEM_PINCH_ZOOM = 2,
    TELEM_SCENE_SELECT = 3,
    TELEM_STEKLOV_N = 4,
    TELEM_POLYTOPE_FOCUS = 5,
    TELEM_LAYOUT_FLIP = 6,
    TELEM_SLICE_ASSIGN = 7,
    TELEM_VOICE_CMD = 8,
    TELEM_SHADER_STATUS = 9,
};

struct alignas(16) TelemetryEvent {
    uint64_t timestamp_ns;
    uint32_t kind;
    uint32_t seq;
    float f0;
    float f1;
    float f2;
    float f3;
    char label[32];
    char detail[64];
};
static_assert(sizeof(TelemetryEvent) == 128, "TelemetryEvent must be 128 bytes");

struct DoorbellPacket {
    uint32_t magic;
    uint32_t flags;
    uint64_t generation;
};
static_assert(sizeof(DoorbellPacket) == 16, "DoorbellPacket must be 16 bytes");

// Unified POSIX mmap shared-memory layout (double-buffered geometry + hot GLSL + hot QML + SPSC telemetry).
struct alignas(4096) CockpitArena {
    uint64_t magic;
    uint32_t version;
    uint32_t active_geom_slot;          // 0 or 1 (double-buffered)
    std::atomic<uint64_t> seqlock;      // odd = writer active, even = stable
    std::atomic<uint64_t> generation;   // monotonically bumped on every push
    std::atomic<uint64_t> shader_gen;
    std::atomic<uint64_t> qml_gen;
    uint64_t updated_ns;

    uint32_t scene_id;
    uint32_t layout_mode;
    uint32_t steklov_n;
    uint32_t polytope_index;

    float rot_xw;
    float rot_yw;
    float rot_zw;
    float yaw;
    float pitch;
    float zoom;
    float kahler_gamma;
    float auto_orbit;

    uint8_t content_hash[32];           // Spliceware-compatible 256-bit ARX sponge digest

    char title[128];
    char subtitle[256];
    char callout[256];
    char narration[512];

    uint32_t vert_shader_len;
    uint32_t frag_shader_len;
    char vert_shader[kMaxShaderBytes];
    char frag_shader[kMaxShaderBytes];

    uint32_t qml_len;
    uint32_t qml_flags;
    char qml_source[kMaxQmlBytes];

    // Lock-free SPSC telemetry ring (Stage -> swarm agents)
    std::atomic<uint32_t> telem_head;
    std::atomic<uint32_t> telem_tail;
    TelemetryEvent telem_ring[kTelemetryRingCap];

    // Double-buffered raw float32 GPU geometry slots (zero-copy VBO/EBO source)
    GeometrySlot geom[2];
};

// Spliceware-exact 256-bit ARX sponge hash over arbitrary memory spans.
void arxSpongeHash256(const void *data, size_t len, uint8_t out[32]);
std::string hexDigest(const uint8_t digest[32], size_t bytes = 16);
uint64_t monotonicNowNs();

class ShmArenaHandle {
public:
    ShmArenaHandle() = default;
    ~ShmArenaHandle();

    ShmArenaHandle(const ShmArenaHandle &) = delete;
    ShmArenaHandle &operator=(const ShmArenaHandle &) = delete;

    static std::string defaultRuntimeDir();
    static std::string defaultArenaPath();
    static std::string defaultDoorbellPath();

    bool openOrCreate(const std::string &path, bool initializeIfNew, std::string *errorOut = nullptr);
    void close();

    bool isOpen() const { return m_arena != nullptr; }
    CockpitArena *arena() { return m_arena; }
    const CockpitArena *arena() const { return m_arena; }
    const std::string &path() const { return m_path; }
    size_t mappedBytes() const { return sizeof(CockpitArena); }

    // Double-buffered zero-copy geometry publication under seqlock.
    uint64_t publishGeometry(const std::vector<Vertex4D> &vertices,
                             const std::vector<uint32_t> &edgeIndices,
                             uint32_t highlightOffset,
                             uint32_t highlightCount,
                             uint32_t renderPrimitive = 0,
                             uint32_t vertexFormat = kVertexFormatPlain);

    uint64_t publishShaders(const std::string &vertGlsl, const std::string &fragGlsl);
    uint64_t publishQmlFragment(const std::string &qmlSource);
    uint64_t publishMetadata(uint32_t sceneId,
                             uint32_t layoutMode,
                             uint32_t steklovN,
                             uint32_t polytopeIndex,
                             const std::string &title,
                             const std::string &subtitle,
                             const std::string &callout,
                             const std::string &narration);

    // SPSC Telemetry ring push & drain (Stage -> swarm consumers).
    bool pushTelemetry(TelemetryKind kind, float f0, float f1, float f2, float f3,
                       const std::string &label, const std::string &detail);
    std::vector<TelemetryEvent> drainTelemetry(size_t maxCount = 64);

private:
    int m_fd = -1;
    CockpitArena *m_arena = nullptr;
    std::string m_path;
};

class DoorbellServer {
public:
    DoorbellServer() = default;
    ~DoorbellServer();

    bool bind(const std::string &socketPath, std::string *errorOut = nullptr);
    void close();
    int fd() const { return m_fd; }
    const std::string &path() const { return m_path; }

    // Drains pending doorbell datagrams, returns number of packets drained and OR'd flags.
    int drain(uint32_t *flagsOut, uint64_t *latestGenOut);

private:
    int m_fd = -1;
    std::string m_path;
};

// Non-blocking AF_UNIX SOCK_DGRAM doorbell tap (<20 us).
bool ringDoorbell(const std::string &socketPath, uint32_t flags, uint64_t generation, std::string *errorOut = nullptr);

}  // namespace cockpit
