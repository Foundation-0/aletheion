#include "shm_arena.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

namespace cockpit {

static inline uint64_t rotl64(uint64_t v, int r) {
    return (v << r) | (v >> (64 - r));
}

// Spliceware-compatible 256-bit ARX sponge digest (4-word state, 4 rounds per 8B word).
void arxSpongeHash256(const void *data, size_t len, uint8_t out[32]) {
    uint64_t s[4] = {
        0x6a09e667f3bcc908ULL,
        0xbb67ae8584caa73bULL,
        0x3c6ef372fe94f82bULL,
        0xa54ff53a5f1d36f1ULL,
    };
    const auto *bytes = static_cast<const uint8_t *>(data);
    size_t words = len / 8;
    for (size_t i = 0; i < words; ++i) {
        uint64_t w = 0;
        std::memcpy(&w, bytes + i * 8, 8);
        s[i & 3] ^= w;
        for (int r = 0; r < 4; ++r) {
            s[0] += s[1]; s[1] = rotl64(s[1], 13) ^ s[0];
            s[2] += s[3]; s[3] = rotl64(s[3], 17) ^ s[2];
            s[0] += s[3]; s[3] = rotl64(s[3], 21) ^ s[0];
            s[2] += s[1]; s[1] = rotl64(s[1], 29) ^ s[2];
        }
    }
    if (len % 8 != 0) {
        uint64_t tail = 0;
        std::memcpy(&tail, bytes + words * 8, len % 8);
        tail ^= (static_cast<uint64_t>(len) << 56);
        s[words & 3] ^= tail;
        for (int r = 0; r < 4; ++r) {
            s[0] += s[1]; s[1] = rotl64(s[1], 13) ^ s[0];
            s[2] += s[3]; s[3] = rotl64(s[3], 17) ^ s[2];
            s[0] += s[3]; s[3] = rotl64(s[3], 21) ^ s[0];
            s[2] += s[1]; s[1] = rotl64(s[1], 29) ^ s[2];
        }
    }
    // Final length domain separation.
    s[0] ^= static_cast<uint64_t>(len);
    for (int r = 0; r < 4; ++r) {
        s[0] += s[1]; s[1] = rotl64(s[1], 13) ^ s[0];
        s[2] += s[3]; s[3] = rotl64(s[3], 17) ^ s[2];
        s[0] += s[3]; s[3] = rotl64(s[3], 21) ^ s[0];
        s[2] += s[1]; s[1] = rotl64(s[1], 29) ^ s[2];
    }
    std::memcpy(out, s, 32);
}

std::string hexDigest(const uint8_t digest[32], size_t bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    const size_t n = std::min<size_t>(bytes, 32);
    std::string out;
    out.reserve(n * 2);
    for (size_t i = 0; i < n; ++i) {
        out.push_back(kHex[(digest[i] >> 4) & 0xF]);
        out.push_back(kHex[digest[i] & 0xF]);
    }
    return out;
}

uint64_t monotonicNowNs() {
    struct timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL + static_cast<uint64_t>(ts.tv_nsec);
}

static bool ensureDir0700(const std::string &dir, std::string *errorOut) {
    struct stat st {};
    if (lstat(dir.c_str(), &st) == 0) {
        if (!S_ISDIR(st.st_mode)) {
            if (errorOut) *errorOut = "runtime path exists and is not a directory: " + dir;
            return false;
        }
        return true;
    }
    if (mkdir(dir.c_str(), 0700) != 0 && errno != EEXIST) {
        if (errorOut) *errorOut = "mkdir failed for " + dir + ": " + std::strerror(errno);
        return false;
    }
    return true;
}

static void copyBoundedStr(char *dst, size_t cap, const std::string &src) {
    if (cap == 0) return;
    const size_t n = std::min(src.size(), cap - 1);
    if (n > 0) std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

std::string ShmArenaHandle::defaultRuntimeDir() {
    if (const char *overrideDir = std::getenv("ALETHEION_COCKPIT_RUNTIME_DIR")) {
        if (overrideDir[0] != '\0') return std::string(overrideDir);
    }
    const char *xdg = std::getenv("XDG_RUNTIME_DIR");
    std::string base = (xdg && xdg[0] != '\0') ? std::string(xdg) : ("/run/user/" + std::to_string(getuid()));
    return base + "/aletheion-cockpit";
}

std::string ShmArenaHandle::defaultArenaPath() {
    return defaultRuntimeDir() + "/stage_arena.shm";
}

std::string ShmArenaHandle::defaultDoorbellPath() {
    return defaultRuntimeDir() + "/doorbell.sock";
}

ShmArenaHandle::~ShmArenaHandle() {
    close();
}

bool ShmArenaHandle::openOrCreate(const std::string &path, bool initializeIfNew, std::string *errorOut) {
    close();
    const auto slash = path.find_last_of('/');
    if (slash != std::string::npos) {
        std::string parent = path.substr(0, slash);
        if (!parent.empty() && !ensureDir0700(parent, errorOut))
            return false;
    }

    int flags = O_RDWR | O_NOFOLLOW;
    if (initializeIfNew) flags |= O_CREAT;
    int fd = ::open(path.c_str(), flags, 0600);
    if (fd < 0) {
        if (errorOut) *errorOut = "open arena failed (" + path + "): " + std::strerror(errno);
        return false;
    }

    struct stat st {};
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        ::close(fd);
        if (errorOut) *errorOut = "arena path is not a regular file";
        return false;
    }

    const size_t needSize = sizeof(CockpitArena);
    bool newlySized = false;
    if (static_cast<size_t>(st.st_size) != needSize) {
        if (!initializeIfNew) {
            ::close(fd);
            if (errorOut) *errorOut = "existing arena size mismatch";
            return false;
        }
        if (ftruncate(fd, static_cast<off_t>(needSize)) != 0) {
            ::close(fd);
            if (errorOut) *errorOut = "ftruncate failed: " + std::string(std::strerror(errno));
            return false;
        }
        newlySized = true;
    }

    void *mem = mmap(nullptr, needSize, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mem == MAP_FAILED) {
        ::close(fd);
        if (errorOut) *errorOut = "mmap failed: " + std::string(std::strerror(errno));
        return false;
    }

    m_fd = fd;
    m_arena = static_cast<CockpitArena *>(mem);
    m_path = path;

    if (initializeIfNew && (newlySized || m_arena->magic != kArenaMagic || m_arena->version != kArenaVersion)) {
        std::memset(static_cast<void *>(m_arena), 0, sizeof(CockpitArena));
        m_arena->magic = kArenaMagic;
        m_arena->version = kArenaVersion;
        m_arena->active_geom_slot = 0;
        m_arena->seqlock.store(0, std::memory_order_relaxed);
        m_arena->generation.store(1, std::memory_order_relaxed);
        m_arena->shader_gen.store(0, std::memory_order_relaxed);
        m_arena->qml_gen.store(0, std::memory_order_relaxed);
        m_arena->updated_ns = monotonicNowNs();
        m_arena->scene_id = SCENE_V120_ADE;
        m_arena->layout_mode = LAYOUT_MODE_A;
        m_arena->steklov_n = 12;
        m_arena->polytope_index = 0;
        m_arena->rot_xw = 0.35f;
        m_arena->rot_yw = 0.22f;
        m_arena->rot_zw = 0.08f;
        m_arena->yaw = 0.45f;
        m_arena->pitch = 0.28f;
        m_arena->zoom = 1.0f;
        m_arena->kahler_gamma = 0.65f;
        m_arena->auto_orbit = 1.0f;
        copyBoundedStr(m_arena->title, sizeof(m_arena->title),
                       "4D -> 3D V_120 / V_720 + ADE Class-I pi-Defect Explorer");
        copyBoundedStr(m_arena->subtitle, sizeof(m_arena->subtitle),
                       "Bare-metal OpenGL 4.6 | POSIX mmap + AF_UNIX <100us IPC | Zero Chromium");
        copyBoundedStr(m_arena->narration, sizeof(m_arena->narration),
                       "Native Wayland Stage ready. Touch-drag to orbit 4D S^3, pinch to zoom, or dictate via Superwhisper.");
        arxSpongeHash256(m_arena->title, sizeof(m_arena->title), m_arena->content_hash);
    }

    return true;
}

void ShmArenaHandle::close() {
    if (m_arena != nullptr) {
        munmap(m_arena, sizeof(CockpitArena));
        m_arena = nullptr;
    }
    if (m_fd >= 0) {
        ::close(m_fd);
        m_fd = -1;
    }
    m_path.clear();
}

uint64_t ShmArenaHandle::publishGeometry(const std::vector<Vertex4D> &vertices,
                                         const std::vector<uint32_t> &edgeIndices,
                                         uint32_t highlightOffset,
                                         uint32_t highlightCount,
                                         uint32_t renderPrimitive,
                                         uint32_t vertexFormat) {
    if (!m_arena) return 0;

    // Write into inactive back slot BEFORE touching seqlock (zero reader stall!).
    const uint32_t cur = m_arena->active_geom_slot & 1u;
    const uint32_t next = 1u - cur;
    GeometrySlot &slot = m_arena->geom[next];

    const uint32_t vCount = static_cast<uint32_t>(std::min<size_t>(vertices.size(), kMaxVertices));
    const uint32_t eCount = static_cast<uint32_t>(std::min<size_t>(edgeIndices.size(), kMaxEdgeIndices));

    slot.vertex_count = vCount;
    slot.edge_index_count = eCount;
    slot.highlight_offset = std::min(highlightOffset, vCount);
    slot.highlight_count = std::min(highlightCount, vCount - slot.highlight_offset);
    slot.render_primitive = renderPrimitive;
    slot.vertex_format = vertexFormat;

    if (vCount > 0) {
        std::memcpy(slot.vertices, vertices.data(), static_cast<size_t>(vCount) * sizeof(Vertex4D));
    }
    if (eCount > 0) {
        std::memcpy(slot.edge_indices, edgeIndices.data(), static_cast<size_t>(eCount) * sizeof(uint32_t));
    }

    uint8_t digest[32];
    arxSpongeHash256(slot.vertices, static_cast<size_t>(vCount) * sizeof(Vertex4D), digest);

    const uint64_t seq0 = m_arena->seqlock.load(std::memory_order_relaxed);
    m_arena->seqlock.store(seq0 + 1, std::memory_order_release);
    m_arena->active_geom_slot = next;
    std::memcpy(m_arena->content_hash, digest, 32);
    m_arena->updated_ns = monotonicNowNs();
    const uint64_t gen = m_arena->generation.fetch_add(1, std::memory_order_acq_rel) + 1;
    m_arena->seqlock.store(seq0 + 2, std::memory_order_release);
    return gen;
}

uint64_t ShmArenaHandle::publishShaders(const std::string &vertGlsl, const std::string &fragGlsl) {
    if (!m_arena) return 0;
    const uint64_t seq0 = m_arena->seqlock.load(std::memory_order_relaxed);
    m_arena->seqlock.store(seq0 + 1, std::memory_order_release);

    if (!vertGlsl.empty()) {
        const size_t n = std::min<size_t>(vertGlsl.size(), kMaxShaderBytes - 1);
        std::memcpy(m_arena->vert_shader, vertGlsl.data(), n);
        m_arena->vert_shader[n] = '\0';
        m_arena->vert_shader_len = static_cast<uint32_t>(n);
    }
    if (!fragGlsl.empty()) {
        const size_t n = std::min<size_t>(fragGlsl.size(), kMaxShaderBytes - 1);
        std::memcpy(m_arena->frag_shader, fragGlsl.data(), n);
        m_arena->frag_shader[n] = '\0';
        m_arena->frag_shader_len = static_cast<uint32_t>(n);
    }
    m_arena->shader_gen.fetch_add(1, std::memory_order_acq_rel);
    m_arena->updated_ns = monotonicNowNs();
    const uint64_t gen = m_arena->generation.fetch_add(1, std::memory_order_acq_rel) + 1;
    m_arena->seqlock.store(seq0 + 2, std::memory_order_release);
    return gen;
}

uint64_t ShmArenaHandle::publishQmlFragment(const std::string &qmlSource) {
    if (!m_arena) return 0;
    const uint64_t seq0 = m_arena->seqlock.load(std::memory_order_relaxed);
    m_arena->seqlock.store(seq0 + 1, std::memory_order_release);

    const size_t n = std::min<size_t>(qmlSource.size(), kMaxQmlBytes - 1);
    if (n > 0) std::memcpy(m_arena->qml_source, qmlSource.data(), n);
    m_arena->qml_source[n] = '\0';
    m_arena->qml_len = static_cast<uint32_t>(n);

    m_arena->qml_gen.fetch_add(1, std::memory_order_acq_rel);
    m_arena->updated_ns = monotonicNowNs();
    const uint64_t gen = m_arena->generation.fetch_add(1, std::memory_order_acq_rel) + 1;
    m_arena->seqlock.store(seq0 + 2, std::memory_order_release);
    return gen;
}

uint64_t ShmArenaHandle::publishMetadata(uint32_t sceneId,
                                         uint32_t layoutMode,
                                         uint32_t steklovN,
                                         uint32_t polytopeIndex,
                                         const std::string &title,
                                         const std::string &subtitle,
                                         const std::string &callout,
                                         const std::string &narration) {
    if (!m_arena) return 0;
    const uint64_t seq0 = m_arena->seqlock.load(std::memory_order_relaxed);
    m_arena->seqlock.store(seq0 + 1, std::memory_order_release);

    m_arena->scene_id = sceneId;
    m_arena->layout_mode = layoutMode;
    m_arena->steklov_n = steklovN;
    m_arena->polytope_index = polytopeIndex;
    if (!title.empty()) copyBoundedStr(m_arena->title, sizeof(m_arena->title), title);
    if (!subtitle.empty()) copyBoundedStr(m_arena->subtitle, sizeof(m_arena->subtitle), subtitle);
    copyBoundedStr(m_arena->callout, sizeof(m_arena->callout), callout);
    if (!narration.empty()) copyBoundedStr(m_arena->narration, sizeof(m_arena->narration), narration);

    m_arena->updated_ns = monotonicNowNs();
    const uint64_t gen = m_arena->generation.fetch_add(1, std::memory_order_acq_rel) + 1;
    m_arena->seqlock.store(seq0 + 2, std::memory_order_release);
    return gen;
}

bool ShmArenaHandle::pushTelemetry(TelemetryKind kind, float f0, float f1, float f2, float f3,
                                   const std::string &label, const std::string &detail) {
    if (!m_arena) return false;
    const uint32_t head = m_arena->telem_head.load(std::memory_order_relaxed);
    const uint32_t tail = m_arena->telem_tail.load(std::memory_order_acquire);
    if (head - tail >= kTelemetryRingCap) {
        // Advance tail by 1 to keep ring non-blocking under high touch refresh rates.
        m_arena->telem_tail.store(tail + 1, std::memory_order_release);
    }
    TelemetryEvent &ev = m_arena->telem_ring[head % kTelemetryRingCap];
    ev.timestamp_ns = monotonicNowNs();
    ev.kind = static_cast<uint32_t>(kind);
    ev.seq = head + 1;
    ev.f0 = f0;
    ev.f1 = f1;
    ev.f2 = f2;
    ev.f3 = f3;
    copyBoundedStr(ev.label, sizeof(ev.label), label);
    copyBoundedStr(ev.detail, sizeof(ev.detail), detail);
    m_arena->telem_head.store(head + 1, std::memory_order_release);
    return true;
}

std::vector<TelemetryEvent> ShmArenaHandle::drainTelemetry(size_t maxCount) {
    std::vector<TelemetryEvent> out;
    if (!m_arena) return out;
    uint32_t tail = m_arena->telem_tail.load(std::memory_order_relaxed);
    const uint32_t head = m_arena->telem_head.load(std::memory_order_acquire);
    while (tail != head && out.size() < maxCount) {
        out.push_back(m_arena->telem_ring[tail % kTelemetryRingCap]);
        ++tail;
    }
    m_arena->telem_tail.store(tail, std::memory_order_release);
    return out;
}

DoorbellServer::~DoorbellServer() {
    close();
}

bool DoorbellServer::bind(const std::string &socketPath, std::string *errorOut) {
    close();
    if (socketPath.size() >= sizeof(sockaddr_un::sun_path)) {
        if (errorOut) *errorOut = "doorbell socket path too long";
        return false;
    }
    const auto slash = socketPath.find_last_of('/');
    if (slash != std::string::npos) {
        std::string parent = socketPath.substr(0, slash);
        if (!parent.empty() && !ensureDir0700(parent, errorOut))
            return false;
    }

    int fd = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        if (errorOut) *errorOut = "socket(AF_UNIX) failed: " + std::string(std::strerror(errno));
        return false;
    }

    ::unlink(socketPath.c_str());

    struct sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, socketPath.c_str(), socketPath.size() + 1);

    if (::bind(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0) {
        if (errorOut) *errorOut = "bind(" + socketPath + ") failed: " + std::strerror(errno);
        ::close(fd);
        return false;
    }
    ::chmod(socketPath.c_str(), 0600);

    m_fd = fd;
    m_path = socketPath;
    return true;
}

void DoorbellServer::close() {
    if (m_fd >= 0) {
        ::close(m_fd);
        m_fd = -1;
    }
    if (!m_path.empty()) {
        ::unlink(m_path.c_str());
        m_path.clear();
    }
}

int DoorbellServer::drain(uint32_t *flagsOut, uint64_t *latestGenOut) {
    if (m_fd < 0) return 0;
    uint32_t flags = 0;
    uint64_t gen = 0;
    int count = 0;
    DoorbellPacket pkt {};
    while (true) {
        ssize_t n = ::recv(m_fd, &pkt, sizeof(pkt), MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            break;
        }
        if (n == static_cast<ssize_t>(sizeof(pkt)) && pkt.magic == kDoorbellMagic) {
            flags |= pkt.flags;
            if (pkt.generation > gen) gen = pkt.generation;
            ++count;
        }
    }
    if (flagsOut) *flagsOut = flags;
    if (latestGenOut) *latestGenOut = gen;
    return count;
}

bool ringDoorbell(const std::string &socketPath, uint32_t flags, uint64_t generation, std::string *errorOut) {
    if (socketPath.size() >= sizeof(sockaddr_un::sun_path)) {
        if (errorOut) *errorOut = "doorbell socket path too long";
        return false;
    }
    int fd = ::socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        if (errorOut) *errorOut = "socket(AF_UNIX) failed: " + std::string(std::strerror(errno));
        return false;
    }
    struct sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, socketPath.c_str(), socketPath.size() + 1);

    DoorbellPacket pkt {kDoorbellMagic, flags, generation};
    ssize_t sent = ::sendto(fd, &pkt, sizeof(pkt), MSG_DONTWAIT,
                            reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr));
    int savedErr = errno;
    ::close(fd);
    if (sent != static_cast<ssize_t>(sizeof(pkt))) {
        if (errorOut) *errorOut = "sendto doorbell failed: " + std::string(std::strerror(savedErr));
        return false;
    }
    return true;
}

}  // namespace cockpit
