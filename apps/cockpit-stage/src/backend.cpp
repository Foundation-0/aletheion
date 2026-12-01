#include "backend.h"

#include <QColor>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QLocale>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTextStream>

#include <algorithm>
#include <cmath>
#include <unistd.h>

namespace {

struct DiscoveryTrackSpec {
    const char *id;
    const char *dirName;
    const char *title;
    int defaultScene;
    const char *receiptPrimary;
    const char *receiptFallback;
    const char *auditPrefix;
    int defaultTheorems;
    const char *tier;
    const char *highlight;
};

static constexpr DiscoveryTrackSpec kDiscoverySpecs[] = {
    {"STEKLOV-PI", "schur-steklov-pi-galois", "All-Even-N Schur-Steklov-pi Galois Descent",
     cockpit::SCENE_STEKLOV_GALOIS, "RECEIPT.md", "VERIFICATION_RECEIPT.md", "PEER-STEKLOV-",
     65, "Tier-0", "S_N in M_M(Q) iff N in {2,4,6,8,12}; strict descent {8,12}; g_d(N)->2/(pi^2 d^2)"},
    {"V120-PI", "lattice-isotropy-v120-pi-defect", "V_120/V_720 pi-Defect & 4-Design Zener Isotropy",
     cockpit::SCENE_V120_ADE, "RECEIPT.md", "VERIFICATION_RECEIPT.md", "PEER-V120-",
     113, "Tier-0", "V_720 global covering 13.8923 deg (mod-151 quartic pi-defect); G_24 -> Leech A=1"},
    {"KAHLER-PT", "kahler-schur-ptkrein", "Kahler-Schur & PT-Krein Formalization",
     cockpit::SCENE_KAHLER_BREGMAN, "VERIFICATION_RECEIPT.md", "RECEIPT.md", "PEER-KAHLER-",
     88, "Tier-0", "Exact Q(i) Krein-space PT symmetry, Schur complements & Kahler stability"},
    {"BRUHAT-RG", "bruhat-tits-kjet-bregman", "Bruhat-Tits RG, WaterWaveJets & Bregman Cones",
     cockpit::SCENE_KAHLER_BREGMAN, "RECEIPT.md", "VERIFICATION_RECEIPT.md", "PEER-BRUHAT-",
     241, "Tier-0", "Kirchhoff Phi_L, Q[[eps]] water-wave jets (arXiv:2611.36584v1), curved F_4 Bregman"},
    {"STRASSEN-DSI", "strassen-spectrum-dsi-bath", "Strassen Spectrum, Zero-Log chi^2-DPI & DSI Bath",
     cockpit::SCENE_DISCOVERY_HUB, "RECEIPT.md", "ATTRIBUTION.md", "PEER-STRASSEN-",
     188, "Tier-0", "Catalytic obstruction, RatPolymatroid fibring, 3-regime Fin-4 & Hankel3 DSI"},
    {"BOLTZMANN-HN", "boltzmann-lumpability-metashield", "Boltzmann Lumpability, HN Polygon & Meta-Shield",
     cockpit::SCENE_DISCOVERY_HUB, "RECEIPT.md", "ATTRIBUTION.md", "PEER-BOLTZMANN-",
     92, "Tier-0", "Kemeny-Snell intertwiner, cleared-denom HN polygon, fail-closed axiom classifier"},
    {"PORTAL-PI", "pi-packing-covering-dichotomy", "Universal Packing-vs-Covering pi-Defect Dichotomy",
     cockpit::SCENE_V120_ADE, "PI_DICHOTOMY_RECEIPT.md", "VERIFICATION_RECEIPT.md", "PEER-PORTAL-",
     128, "Tier-0", "Class I ADE EXACTLY {A2,A3,D4,A7,D8,E8}; d>=3 regular {beta4,gamma4,D4}; Leech deg-9 trap"},
    {"OPTION-II", "continuum-core-option2", "Option-II ContinuumCore (Tier-0 + Tier-1 Bridge)",
     cockpit::SCENE_STEKLOV_GALOIS, "core/CONTINUUM_CORE_RECEIPT.md", "CONTINUUM_CORE_RECEIPT.md", "PEER-CONTINUUM-",
     0, "Tier-0/1", "Unified RatQ, ConstructiveReal Cauchy limits, ContinuumTower & isolated analytic-bridge/"},
};

static QString sha256Prefix12(const QString &filePath) {
    QFileInfo fi(filePath);
    if (!fi.isFile() || fi.isSymLink()) return {};
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash h(QCryptographicHash::Sha256);
    while (!f.atEnd()) h.addData(f.read(65536));
    return QString::fromLatin1(h.result().toHex().left(12));
}

static QString readTextBounded(const QString &filePath, qint64 maxBytes = 32768) {
    QFileInfo fi(filePath);
    if (!fi.isFile() || fi.isSymLink()) return {};
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QString::fromUtf8(f.read(maxBytes));
}

// Count `theorem` declarations in a track's own Lean sources (skips .lake deps and axiom
// checkers). Cached by (path, mtime, size) so the 4 s refresh only re-reads changed files.
static int countLeanTheorems(const QString &trackDir) {
    struct Entry { qint64 mtime; qint64 size; int count; };
    static QHash<QString, Entry> cache;
    static const QRegularExpression declRe(QStringLiteral(R"(^\s*(?:@\[[^\]]*\]\s*)?(?:protected\s+)?theorem\s)"),
                                           QRegularExpression::MultilineOption);
    int total = 0;
    QDirIterator it(trackDir, {QStringLiteral("*.lean")}, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        if (path.contains(QStringLiteral("/.lake/")) || it.fileName().startsWith(QStringLiteral("VerifyAxioms")))
            continue;
        const QFileInfo fi = it.fileInfo();
        if (fi.isSymLink()) continue;
        const qint64 mt = fi.lastModified().toMSecsSinceEpoch();
        auto c = cache.constFind(path);
        if (c != cache.constEnd() && c->mtime == mt && c->size == fi.size()) { total += c->count; continue; }
        const QString text = readTextBounded(path, 8 * 1024 * 1024);
        int n = 0;
        auto mi = declRe.globalMatch(text);
        while (mi.hasNext()) { mi.next(); ++n; }
        cache.insert(path, {mt, fi.size(), n});
        total += n;
    }
    return total;
}

// Latest final verdict per discovery track from the tail of verification/VERIFICATION_LOG.md (rows are appended).
// Cached by (mtime, size); returns track slug -> (round, verdict).
struct LogVerdict { int round = 0; QString verdict; };
static QHash<QString, LogVerdict> parseAuditLogVerdicts(const QString &logPath) {
    static qint64 cachedMtime = -1, cachedSize = -1;
    static QHash<QString, LogVerdict> cached;
    QFileInfo fi(logPath);
    if (!fi.isFile() || fi.isSymLink()) return {};
    const qint64 mt = fi.lastModified().toMSecsSinceEpoch();
    if (mt == cachedMtime && fi.size() == cachedSize) return cached;
    QFile f(logPath);
    if (!f.open(QIODevice::ReadOnly)) return {};
    constexpr qint64 kTail = 768 * 1024;
    if (f.size() > kTail) f.seek(f.size() - kTail);
    const QString text = QString::fromUtf8(f.read(kTail));
    static const QRegularExpression rowRe(QStringLiteral(R"(^\|\s*\*\*PEER-([A-Z0-9]+)-R(\d+)[^*]*\*\*([^\n]*)$)"),
                                          QRegularExpression::MultilineOption);
    static const QRegularExpression finalRe(QStringLiteral(R"(\*\*`(UNANIMOUS_PASS|UNCONDITIONAL_PASS|CONDITIONAL_PASS|PASS|FAIL|REJECT)\b)"));
    QHash<QString, LogVerdict> out;
    auto it = rowRe.globalMatch(text);
    while (it.hasNext()) {
        const auto m = it.next();
        const QString track = m.captured(1);
        const int round = m.captured(2).toInt();
        QString verdict;
        auto vi = finalRe.globalMatch(m.captured(3));
        while (vi.hasNext()) verdict = vi.next().captured(1);  // last bold verdict = final column
        if (verdict.isEmpty()) continue;
        if (!out.contains(track) || round >= out[track].round) out[track] = {round, verdict};
    }
    cachedMtime = mt;
    cachedSize = fi.size();
    cached = out;
    return out;
}

static QString defaultExpeditionPath() {
    const QString env = qEnvironmentVariable("ALETHEIA_EXPEDITION_DIR").trimmed();
    if (!env.isEmpty()) return env;
    return QDir::homePath() + QStringLiteral("/Projects/expedition");
}

static QString defaultStateHomePath() {
    const QString env = qEnvironmentVariable("XDG_STATE_HOME").trimmed();
    if (!env.isEmpty()) return env;
    return QDir::homePath() + QStringLiteral("/.local/state");
}

}  // namespace

CockpitBackend::CockpitBackend(const QString &arenaPath,
                               const QString &doorbellPath,
                               const QString &expeditionDir,
                               const QString &stateHome,
                               QObject *parent)
    : QObject(parent),
      m_expeditionDir(expeditionDir.isEmpty() ? defaultExpeditionPath() : expeditionDir),
      m_stateHome(stateHome.isEmpty() ? defaultStateHomePath() : stateHome) {
    const std::string aPath = arenaPath.isEmpty() ? cockpit::ShmArenaHandle::defaultArenaPath() : arenaPath.toStdString();
    const std::string dPath = doorbellPath.isEmpty() ? cockpit::ShmArenaHandle::defaultDoorbellPath() : doorbellPath.toStdString();

    std::string err;
    m_arena.openOrCreate(aPath, true, &err);

    if (m_doorbell.bind(dPath, &err) && m_doorbell.fd() >= 0) {
        m_doorbellNotifier = new QSocketNotifier(m_doorbell.fd(), QSocketNotifier::Read, this);
        connect(m_doorbellNotifier, &QSocketNotifier::activated, this, &CockpitBackend::onDoorbellActivated);
    }

    refreshLiveReceipts();
    rebuildActiveGeometry();
    refreshSystemTelemetry();

    m_receiptTimer.setInterval(4000);
    connect(&m_receiptTimer, &QTimer::timeout, this, &CockpitBackend::refreshLiveReceipts);
    m_receiptTimer.start();

    m_sysTimer.setInterval(2500);
    connect(&m_sysTimer, &QTimer::timeout, this, &CockpitBackend::refreshSystemTelemetry);
    m_sysTimer.start();
}

CockpitBackend::~CockpitBackend() {
    flushTelemetryToRingLog();
    if (m_doorbellNotifier) {
        m_doorbellNotifier->setEnabled(false);
    }
    m_doorbell.close();
    m_arena.close();
}

double CockpitBackend::readSelfRssMiB() {
    QFile f(QStringLiteral("/proc/self/statm"));
    if (!f.open(QIODevice::ReadOnly)) return 0.0;
    const QList<QByteArray> parts = f.readAll().trimmed().split(' ');
    if (parts.size() < 2) return 0.0;
    bool ok = false;
    const qulonglong rssPages = parts[1].toULongLong(&ok);
    if (!ok) return 0.0;
    const long pageSize = ::sysconf(_SC_PAGESIZE);
    return static_cast<double>(rssPages * static_cast<qulonglong>(pageSize > 0 ? pageSize : 4096)) / (1024.0 * 1024.0);
}

bool CockpitBackend::validateQmlFragment(const QString &source, QString *errorOut) {
    if (source.trimmed().isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Empty QML fragment");
        return false;
    }
    if (source.size() > static_cast<int>(cockpit::kMaxQmlBytes)) {
        if (errorOut) *errorOut = QStringLiteral("QML fragment exceeds 64 KiB limit");
        return false;
    }
    // Fail-closed import allowlist: only declarative QtQuick / Controls / Material / Layouts allowed.
    static const QRegularExpression importRe(QStringLiteral(R"(^\s*import\s+([A-Za-z0-9._-]+))"),
                                             QRegularExpression::MultilineOption);
    static const QStringList kAllowedImports = {
        QStringLiteral("QtQuick"),
        QStringLiteral("QtQuick.Controls"),
        QStringLiteral("QtQuick.Controls.Material"),
        QStringLiteral("QtQuick.Layouts"),
        QStringLiteral("QtQuick.Shapes"),
    };
    auto it = importRe.globalMatch(source);
    while (it.hasNext()) {
        const auto m = it.next();
        const QString mod = m.captured(1);
        if (!kAllowedImports.contains(mod)) {
            if (errorOut) *errorOut = QStringLiteral("FORBIDDEN_QML_IMPORT: %1").arg(mod);
            return false;
        }
    }
    // Forbid dynamic eval, XMLHttpRequest, Qt.openUrlExternally, file:// loaders
    static const QRegularExpression forbiddenRe(
        QStringLiteral(R"(\b(eval|Function|XMLHttpRequest|openUrlExternally|createQmlObject|WorkerScript)\b)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto bad = forbiddenRe.match(source);
    if (bad.hasMatch()) {
        if (errorOut) *errorOut = QStringLiteral("FORBIDDEN_QML_SYMBOL: %1").arg(bad.captured(1));
        return false;
    }
    return true;
}

bool CockpitBackend::checkSlicePolicy(const QString &assignee, const QString &sliceTag, QString *reasonOut) {
    const QString combined = (assignee + QStringLiteral(" ") + sliceTag).toLower();
    if (combined.contains(QStringLiteral("untrusted"))) {
        if (reasonOut) *reasonOut = QStringLiteral("ASSIGNEE_DISABLED: policy forbids untrusted assignees in all lanes");
        return false;
    }
    const bool proofOnly = assignee.toLower().contains(QStringLiteral("proof-only"));
    static const QRegularExpression mlRe(
        QStringLiteral(R"(\b(ml|rl|inference|cuda|ptx|quant|llm|train|silitrain|siliquant|holosphere|weight|gpu)\b)"),
        QRegularExpression::CaseInsensitiveOption);
    if (proofOnly && mlRe.match(sliceTag).hasMatch()) {
        if (reasonOut) *reasonOut = QStringLiteral("PROOF_ONLY_ON_ML_OR_INFERENCE: assign a compute-capable peer");
        return false;
    }
    return true;
}

void CockpitBackend::setActiveScene(int sceneId) {
    sceneId = std::clamp(sceneId, 0, static_cast<int>(cockpit::SCENE_CUSTOM_LIVE));
    if (m_activeScene == sceneId) return;
    m_activeScene = sceneId;
    rebuildActiveGeometry();
    recordTouchTelemetry(cockpit::TELEM_SCENE_SELECT, static_cast<float>(sceneId), 0, 0, 0,
                         QStringLiteral("scene"), QString::number(sceneId));
    emit sceneChanged();
}

void CockpitBackend::setPolytopeIndex(int idx) {
    const int maxIdx = static_cast<int>(cockpit::polytopeAtlas().size()) - 1;
    idx = std::clamp(idx, 0, maxIdx);
    if (m_polytopeIndex == idx && m_activeScene == cockpit::SCENE_V120_ADE) return;
    m_polytopeIndex = idx;
    m_activeScene = cockpit::SCENE_V120_ADE;
    rebuildActiveGeometry();
    recordTouchTelemetry(cockpit::TELEM_POLYTOPE_FOCUS, static_cast<float>(idx), 0, 0, 0,
                         QStringLiteral("polytope"), QString::fromStdString(cockpit::polytopeAtlas()[idx].id));
    emit sceneChanged();
}

void CockpitBackend::setSteklovN(int n) {
    n = std::clamp(n, 2, 64);
    if (n % 2 != 0) n += 1;
    if (m_steklovN == n && m_activeScene == cockpit::SCENE_STEKLOV_GALOIS) return;
    m_steklovN = n;
    m_activeScene = cockpit::SCENE_STEKLOV_GALOIS;
    rebuildActiveGeometry();
    recordTouchTelemetry(cockpit::TELEM_STEKLOV_N, static_cast<float>(n), 0, 0, 0,
                         QStringLiteral("steklov_n"), QString::number(n));
    emit sceneChanged();
}

void CockpitBackend::setKahlerGamma(double g) {
    g = std::clamp(g, 0.1, 1.45);
    if (std::fabs(m_kahlerGamma - g) < 1e-4 && m_activeScene == cockpit::SCENE_KAHLER_BREGMAN) return;
    m_kahlerGamma = g;
    m_activeScene = cockpit::SCENE_KAHLER_BREGMAN;
    rebuildActiveGeometry();
    emit sceneChanged();
}

void CockpitBackend::setShowCoveringWitness(bool v) {
    if (m_showCoveringWitness == v) return;
    m_showCoveringWitness = v;
    rebuildActiveGeometry();
    emit sceneChanged();
}

void CockpitBackend::setShowShallowSplit(bool v) {
    if (m_showShallowSplit == v) return;
    m_showShallowSplit = v;
    rebuildActiveGeometry();
    emit sceneChanged();
}

void CockpitBackend::rebuildActiveGeometry() {
    cockpit::MeshBundle mesh;
    if (m_activeScene == cockpit::SCENE_V120_ADE) {
        const auto &spec = cockpit::polytopeAtlas()[static_cast<size_t>(m_polytopeIndex)];
        m_stageTitle = QStringLiteral("4D -> 3D %1 (%2)").arg(QString::fromStdString(spec.name), QString::fromStdString(spec.dichotomyClass));
        m_stageSubtitle = QString::fromStdString(spec.minPoly);
        mesh = cockpit::buildPolytopeMesh(m_polytopeIndex, m_showCoveringWitness, m_showShallowSplit);
    } else if (m_activeScene == cockpit::SCENE_STEKLOV_GALOIS) {
        const auto st = cockpit::computeSteklovExact(m_steklovN);
        m_stageTitle = QStringLiteral("Steklov-Schur Galois-Descent Morph (N=%1, M=%2)").arg(st.N).arg(st.M);
        m_stageSubtitle = QString::fromStdString(st.galoisLabel + " | " + st.exactRowText);
        mesh = cockpit::buildSteklovMorphMesh(m_steklovN);
    } else if (m_activeScene == cockpit::SCENE_KAHLER_BREGMAN) {
        m_stageTitle = QStringLiteral("Kahler-Schur PT-Krein & F_4 Bregman Surface (gamma=%1)").arg(m_kahlerGamma, 0, 'f', 2);
        m_stageSubtitle = QStringLiteral("KAHLER-PT / BRUHAT-RG: PT-unbroken dome vs Krein-collision exceptional ring");
        mesh = cockpit::buildKahlerBregmanMesh(static_cast<float>(m_kahlerGamma));
    } else {
        m_stageTitle = QStringLiteral("Crystal Lattice Discovery & Swarm Hub");
        m_stageSubtitle = QStringLiteral("Live disk receipts + peer audits + zero-copy mmap touch telemetry -> telemetry ring");
        std::vector<cockpit::DiscoveryNode> nodes;
        int idxSteklov = -1, idxV120 = -1, idxKahler = -1, idxPortal = -1, idxContinuum = -1;
        for (int i = 0; i < m_discoveryTracks.size(); ++i) {
            const auto row = m_discoveryTracks[i].toMap();
            cockpit::DiscoveryNode nd;
            nd.theorems = row.value(QStringLiteral("theorems")).toInt();
            nd.status = row.value(QStringLiteral("statusCode")).toInt();
            const QString tr = row.value(QStringLiteral("track")).toString();
            nd.label = QStringLiteral("%1 \u00B7 %2 thm%3")
                           .arg(row.value(QStringLiteral("id")).toString(), QString::number(nd.theorems),
                                nd.status == 0 ? QStringLiteral(" \u2713") : QString())
                           .toStdString();
            nodes.push_back(nd);
            if (tr.startsWith(QStringLiteral("schur-steklov"))) idxSteklov = i;
            else if (tr.startsWith(QStringLiteral("lattice-isotropy"))) idxV120 = i;
            else if (tr.startsWith(QStringLiteral("kahler-schur"))) idxKahler = i;
            else if (tr.startsWith(QStringLiteral("pi-packing"))) idxPortal = i;
            else if (tr.startsWith(QStringLiteral("continuum-core"))) idxContinuum = i;
        }
        // ContinuumTower (continuum<->steklov), Portal x/pi prime 151 (portal<->v120), Steklov 2/(pi^2 d^2) (steklov<->kahler)
        const std::vector<std::pair<int, int>> bridges = {{idxContinuum, idxSteklov}, {idxPortal, idxV120}, {idxSteklov, idxKahler}};
        const std::vector<std::string> bridgeNames = {"ContinuumTower", "Portal x/\u03C0 \u00B7 prime 151",
                                                      "Steklov 2/(\u03C0\u00B2d\u00B2)"};
        m_stageSubtitle = QStringLiteral("%1 Lean theorem decls | gold arcs: ContinuumTower, Portal x/pi (151), Steklov 2/(pi^2 d^2)")
                              .arg(m_totalTheorems);
        const std::string hub = QStringLiteral("\u03A3 %1 theorems \u00B7 %2/%3 certified")
                                    .arg(QLocale(QLocale::English).toString(m_totalTheorems))
                                    .arg(m_certifiedTracks)
                                    .arg(m_discoveryTracks.size())
                                    .toStdString();
        mesh = cockpit::buildDiscoveryGraphMesh(nodes, bridges, bridgeNames, hub);
    }

    QVariantList labels;
    for (const auto &l : mesh.labels) {
        QVariantMap m;
        m.insert(QStringLiteral("v"), static_cast<int>(l.vertex));
        m.insert(QStringLiteral("text"), QString::fromStdString(l.text));
        m.insert(QStringLiteral("color"), QColor::fromRgbF(std::clamp(l.r, 0.0f, 1.0f), std::clamp(l.g, 0.0f, 1.0f),
                                                           std::clamp(l.b, 0.0f, 1.0f)).name());
        labels.append(m);
    }
    const int labelVc = static_cast<int>(mesh.vertices.size());
    if (labels != m_stageLabels || labelVc != m_stageLabelVertexCount) {
        m_stageLabels = labels;
        m_stageLabelVertexCount = labelVc;
        emit stageLabelsChanged();
    }

    if (m_arena.isOpen()) {
        const uint32_t lm = (m_layoutMode == QStringLiteral("B")) ? cockpit::LAYOUT_MODE_B
                            : (m_layoutMode == QStringLiteral("single") ? cockpit::LAYOUT_SINGLE : cockpit::LAYOUT_MODE_A);
        m_arena.publishGeometry(mesh.vertices, mesh.edges, mesh.highlightOffset, mesh.highlightCount, mesh.renderPrimitive,
                                mesh.vertexFormat);
        const uint64_t gen = m_arena.publishMetadata(static_cast<uint32_t>(m_activeScene), lm,
                                                     static_cast<uint32_t>(m_steklovN),
                                                     static_cast<uint32_t>(m_polytopeIndex),
                                                     m_stageTitle.toStdString(), m_stageSubtitle.toStdString(),
                                                     m_calloutText.toStdString(), m_narrationText.toStdString());
        const auto *a = m_arena.arena();
        const QString hashHex = QString::fromStdString(cockpit::hexDigest(a->content_hash, 6));
        m_ipcSummary = QStringLiteral("mmap gen=%1 | %2V/%3E | ARX=%4 | zero-HTTP")
                           .arg(static_cast<qulonglong>(gen))
                           .arg(mesh.vertices.size())
                           .arg(mesh.edges.size() / 2)
                           .arg(hashHex);
        emit arenaUpdated();
    }
}

void CockpitBackend::onDoorbellActivated() {
    uint32_t flags = 0;
    uint64_t latestGen = 0;
    const int n = m_doorbell.drain(&flags, &latestGen);
    if (n <= 0) return;
    pullFromArenaAfterDoorbell(flags);
}

void CockpitBackend::pullFromArenaAfterDoorbell(uint32_t flags) {
    cockpit::CockpitArena *a = m_arena.arena();
    if (!a) return;

    uint32_t sceneId = m_activeScene;
    uint32_t lm = 0;
    uint32_t stekN = m_steklovN;
    uint32_t polyIdx = m_polytopeIndex;
    QString title, sub, callout, narr, qmlSrc;
    uint64_t qGen = a->qml_gen.load(std::memory_order_acquire);

    for (int tries = 0; tries < 8; ++tries) {
        const uint64_t s0 = a->seqlock.load(std::memory_order_acquire);
        if (s0 & 1ULL) continue;
        sceneId = a->scene_id;
        lm = a->layout_mode;
        stekN = a->steklov_n;
        polyIdx = a->polytope_index;
        title = QString::fromUtf8(a->title);
        sub = QString::fromUtf8(a->subtitle);
        callout = QString::fromUtf8(a->callout);
        narr = QString::fromUtf8(a->narration);
        if (qGen != m_lastArenaQmlGen && a->qml_len > 0) {
            qmlSrc = QString::fromUtf8(a->qml_source, static_cast<int>(std::min(a->qml_len, cockpit::kMaxQmlBytes - 1)));
        }
        const uint64_t s1 = a->seqlock.load(std::memory_order_acquire);
        if (s0 == s1) break;
    }

    if (flags & cockpit::DB_PARAMS) {
        m_activeScene = std::clamp(static_cast<int>(sceneId), 0, static_cast<int>(cockpit::SCENE_CUSTOM_LIVE));
        m_steklovN = std::clamp(static_cast<int>(stekN), 2, 64);
        m_polytopeIndex = std::clamp(static_cast<int>(polyIdx), 0, static_cast<int>(cockpit::polytopeAtlas().size()) - 1);
        if (!title.isEmpty()) m_stageTitle = title;
        if (!sub.isEmpty()) m_stageSubtitle = sub;
        m_calloutText = callout;
        if (!narr.isEmpty()) m_narrationText = narr;
        if (!(flags & cockpit::DB_GEOMETRY)) {
            rebuildActiveGeometry();
        }
        emit sceneChanged();
    }

    if (flags & cockpit::DB_LAYOUT) {
        const QString nextMode = (lm == cockpit::LAYOUT_MODE_B) ? QStringLiteral("B")
                                 : (lm == cockpit::LAYOUT_SINGLE ? QStringLiteral("single") : QStringLiteral("A"));
        if (nextMode != m_layoutMode) {
            m_layoutMode = nextMode;
            emit layoutChanged();
        }
    }

    if ((flags & cockpit::DB_QML) && qGen != m_lastArenaQmlGen) {
        m_lastArenaQmlGen = qGen;
        QString err;
        if (validateQmlFragment(qmlSrc, &err)) {
            m_hotQmlSource = qmlSrc;
            m_hotQmlError.clear();
            ++m_hotQmlGen;
        } else {
            m_hotQmlError = err;
        }
        emit hotQmlChanged();
    }

    const QString hashHex = QString::fromStdString(cockpit::hexDigest(a->content_hash, 6));
    const uint32_t slotIdx = a->active_geom_slot & 1u;
    m_ipcSummary = QStringLiteral("mmap gen=%1 | %2V/%3E | ARX=%4 | doorbell-ok")
                       .arg(static_cast<qulonglong>(a->generation.load(std::memory_order_acquire)))
                       .arg(a->geom[slotIdx].vertex_count)
                       .arg(a->geom[slotIdx].edge_index_count / 2)
                       .arg(hashHex);
    emit arenaUpdated();
}

QVariantList CockpitBackend::polytopeList() const {
    QVariantList out;
    const auto &atlas = cockpit::polytopeAtlas();
    for (int i = 0; i < static_cast<int>(atlas.size()); ++i) {
        const auto &p = atlas[static_cast<size_t>(i)];
        QVariantMap m;
        m.insert(QStringLiteral("index"), i);
        m.insert(QStringLiteral("id"), QString::fromStdString(p.id));
        m.insert(QStringLiteral("name"), QString::fromStdString(p.name));
        m.insert(QStringLiteral("dichotomyClass"), QString::fromStdString(p.dichotomyClass));
        m.insert(QStringLiteral("vertices"), p.vertices);
        out.append(m);
    }
    return out;
}

QVariantMap CockpitBackend::currentPolytope() const {
    const auto &p = cockpit::polytopeAtlas()[static_cast<size_t>(m_polytopeIndex)];
    QVariantMap m;
    m.insert(QStringLiteral("id"), QString::fromStdString(p.id));
    m.insert(QStringLiteral("name"), QString::fromStdString(p.name));
    m.insert(QStringLiteral("ambient"), QString::fromStdString(p.ambient));
    m.insert(QStringLiteral("vertices"), p.vertices);
    m.insert(QStringLiteral("dichotomyClass"), QString::fromStdString(p.dichotomyClass));
    m.insert(QStringLiteral("thetaPack"), QString::fromStdString(p.thetaPack));
    m.insert(QStringLiteral("thetaCov"), QString::fromStdString(p.thetaCov));
    m.insert(QStringLiteral("minPoly"), QString::fromStdString(p.minPoly));
    m.insert(QStringLiteral("zenerA"), QString::fromStdString(p.zenerA));
    m.insert(QStringLiteral("obstruction"), QString::fromStdString(p.obstruction));
    m.insert(QStringLiteral("leanTheorem"), QString::fromStdString(p.leanTheorem));
    return m;
}

QVariantMap CockpitBackend::currentSteklov() const {
    const auto s = cockpit::computeSteklovExact(m_steklovN);
    QVariantMap m;
    m.insert(QStringLiteral("N"), s.N);
    m.insert(QStringLiteral("M"), s.M);
    m.insert(QStringLiteral("s0"), QString::fromStdString(s.s0.toString()));
    m.insert(QStringLiteral("galoisClass"), QString::fromStdString(s.galoisClass));
    m.insert(QStringLiteral("galoisLabel"), QString::fromStdString(s.galoisLabel));
    m.insert(QStringLiteral("fieldName"), QString::fromStdString(s.fieldName));
    m.insert(QStringLiteral("isRationalSn"), s.isRationalSn);
    m.insert(QStringLiteral("isStrictDescent"), s.isStrictDescent);
    m.insert(QStringLiteral("exactRowText"), QString::fromStdString(s.exactRowText));
    m.insert(QStringLiteral("obstructionNote"), QString::fromStdString(s.obstructionNote));
    m.insert(QStringLiteral("archBounds"), QStringLiteral("%1 <= 2/pi^2 <= %2")
                                               .arg(QString::fromStdString(s.archLoD1.toString()),
                                                    QString::fromStdString(s.archHiD1.toString())));
    m.insert(QStringLiteral("g1Value"), s.g1Value);
    m.insert(QStringLiteral("rieszLimitD1"), s.rieszLimitD1);
    m.insert(QStringLiteral("maxSymbolDefect"), s.maxSymbolDefect);
    return m;
}

void CockpitBackend::refreshLiveReceipts() {
    QVariantList tracks;
    int totalThm = 0;
    int laneExploring = 0;
    int lanePending = 0;
    int laneProven = 0;
    int laneKilled = 3;  // Killed mirage lanes retained for historical lane-count parity

    const QString reportsDir = m_expeditionDir + QStringLiteral("/verification/reports");
    static const QRegularExpression thmRe1(QStringLiteral(R"(\b(\d+)\s*/\s*(\d+)\s+(?:audited\s+)?(?:exported\s+|public\s+)?theorems?\b)"),
                                           QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression thmRe2(QStringLiteral(R"(`(\d+)`\s+(?:audited\s+)?theorems?)"),
                                           QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression verdictRe(QStringLiteral(R"(\b(CONDITIONAL_PASS|UNCONDITIONAL_PASS|PASS|FAIL|REJECT)\b)"));
    static const QRegularExpression promRe(QStringLiteral(R"(PROMOTE[A-Z0-9_]*\s*[:=]?\s*\**\s*`?\s*(YES|NO)\b)"),
                                           QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression releaseRe(QStringLiteral(R"(PUBLIC_RELEASE_READY\s*[:=]?\s*\**\s*`?\s*(YES|NO)\b)"),
                                              QRegularExpression::CaseInsensitiveOption);
    const QHash<QString, LogVerdict> logVerdicts =
        parseAuditLogVerdicts(m_expeditionDir + QStringLiteral("/verification/VERIFICATION_LOG.md"));
    int certified = 0;
    int activeAudit = 0;

    for (const auto &sp : kDiscoverySpecs) {
        const QString tdir = m_expeditionDir + QStringLiteral("/") + QString::fromLatin1(sp.dirName);
        const bool exists = QDir(tdir).exists();

        QString receiptPath;
        if (exists) {
            const QString p1 = tdir + QStringLiteral("/") + QString::fromLatin1(sp.receiptPrimary);
            const QString p2 = tdir + QStringLiteral("/") + QString::fromLatin1(sp.receiptFallback);
            if (QFileInfo::exists(p1)) receiptPath = p1;
            else if (QFileInfo::exists(p2)) receiptPath = p2;
        }

        const QString rText = receiptPath.isEmpty() ? QString() : readTextBounded(receiptPath, 24576);
        const QString sha12 = receiptPath.isEmpty() ? QStringLiteral("none") : sha256Prefix12(receiptPath);

        int thms = exists ? countLeanTheorems(tdir) : 0;
        if (thms <= 0) {
            thms = sp.defaultTheorems;
            auto m1 = thmRe1.match(rText);
            if (m1.hasMatch()) thms = m1.captured(1).toInt();
            else {
                auto m2 = thmRe2.match(rText);
                if (m2.hasMatch()) thms = m2.captured(1).toInt();
            }
        }
        totalThm += thms;

        // Parse real peer audit files from verification/reports
        QStringList auditSummary;
        int promoteYes = 0;
        QDir rdir(reportsDir);
        if (rdir.exists()) {
            const auto files = rdir.entryInfoList({QString::fromLatin1(sp.auditPrefix) + QStringLiteral("*.md")},
                                                  QDir::Files, QDir::Name);
            for (const auto &fi : files) {
                const QString at = readTextBounded(fi.absoluteFilePath(), 16384);
                const auto vm = verdictRe.match(at);
                const auto pm = promRe.match(at);
                const QString vStr = vm.hasMatch() ? vm.captured(1) : QStringLiteral("LOGGED");
                const QString pStr = pm.hasMatch() ? pm.captured(1).toUpper() : QStringLiteral("?");
                if (pStr == QStringLiteral("YES")) ++promoteYes;
                auditSummary.append(QStringLiteral("%1:%2/%3").arg(fi.baseName().right(9), vStr, pStr));
            }
        }

        // Latest audit round: unanimous iff every peer report of that round says VERDICT PASS.
        int latestRound = 0;
        QStringList latestVerdicts;
        int latestPromoteYes = 0, latestReleaseYes = 0, latestReports = 0;
        bool latestBlocking = false;
        if (rdir.exists()) {
            static const QRegularExpression roundRe(QStringLiteral(R"(-R(\d+)-)"));
            static const QRegularExpression vLineRe(QStringLiteral(R"((?i:verdict)[^\n]*?\b(CONDITIONAL_PASS|UNCONDITIONAL_PASS|PASS|FAIL|REJECT)\b)"));
            const auto files = rdir.entryInfoList({QString::fromLatin1(sp.auditPrefix) + QStringLiteral("R*.md")},
                                                  QDir::Files, QDir::Name);
            for (const auto &fi : files) {
                const auto rm = roundRe.match(fi.fileName());
                if (rm.hasMatch()) latestRound = std::max(latestRound, rm.captured(1).toInt());
            }
            for (const auto &fi : files) {
                const auto rm = roundRe.match(fi.fileName());
                if (!rm.hasMatch() || rm.captured(1).toInt() != latestRound) continue;
                const QString at = readTextBounded(fi.absoluteFilePath(), 16384);
                auto vm = vLineRe.match(at);
                if (!vm.hasMatch()) vm = verdictRe.match(at);
                const QString v = vm.hasMatch() ? vm.captured(1) : QStringLiteral("LOGGED");
                latestVerdicts.append(v);
                ++latestReports;
                if (v == QStringLiteral("FAIL") || v == QStringLiteral("REJECT")) latestBlocking = true;
                const auto pm = promRe.match(at);
                if (pm.hasMatch() && pm.captured(1).toUpper() == QStringLiteral("YES")) ++latestPromoteYes;
                const auto rr = releaseRe.match(at);
                if (rr.hasMatch() && rr.captured(1).toUpper() == QStringLiteral("YES")) ++latestReleaseYes;
            }
        }
        const bool unanimous = latestVerdicts.size() >= 2 &&
            std::all_of(latestVerdicts.begin(), latestVerdicts.end(), [](const QString &v) {
                return v == QStringLiteral("PASS") || v == QStringLiteral("UNCONDITIONAL_PASS");
            });
        // Certification sources (any one suffices, never with a FAIL/REJECT in the latest round):
        //   (a) unanimous PASS reports, (b) VERIFICATION_LOG.md final verdict PASS for the latest round,
        //   (c) every latest-round peer says PROMOTE...=YES or PUBLIC_RELEASE_READY=YES.
        const QString trackSlug = QString::fromLatin1(sp.auditPrefix).mid(5).chopped(1);
        const LogVerdict lv = logVerdicts.value(trackSlug);
        const bool logPass = lv.round >= latestRound && lv.round > 0 &&
                             (lv.verdict == QStringLiteral("PASS") || lv.verdict == QStringLiteral("UNANIMOUS_PASS") ||
                              lv.verdict == QStringLiteral("UNCONDITIONAL_PASS"));
        const bool promoteConsensus = latestReports >= 2 && !latestBlocking &&
                                      (latestPromoteYes == latestReports || latestReleaseYes == latestReports);
        const int shownRound = std::max(latestRound, lv.round);
        int statusCode = 2;
        QString status = QStringLiteral("EXPLORING");
        if (!latestBlocking && (unanimous || logPass || promoteConsensus)) {
            statusCode = 0;
            const QString why = unanimous ? QStringLiteral("UNANIMOUS PASS")
                                : (logPass ? QStringLiteral("CERTIFIED \u00B7 VERIFICATION_LOG PASS")
                                           : QStringLiteral("CERTIFIED \u00B7 PROMOTE %1/%2").arg(std::max(latestPromoteYes, latestReleaseYes)).arg(latestReports));
            status = QStringLiteral("R%1 %2").arg(shownRound).arg(why);
            ++certified;
        } else if (latestRound >= 2) {
            statusCode = 1;
            status = QStringLiteral("R%1 %2").arg(latestRound).arg(latestVerdicts.join(QStringLiteral("/")));
            ++activeAudit;
        } else if (latestRound == 1) {
            status = QStringLiteral("R1 %1").arg(latestVerdicts.join(QStringLiteral("/")));
        }

        QString lane = QStringLiteral("Exploring Lead");
        if (statusCode == 0 || promoteYes >= 2) {
            lane = QStringLiteral("Proven");
            ++laneProven;
        } else if (!auditSummary.isEmpty()) {
            lane = QStringLiteral("Pending Verification");
            ++lanePending;
        } else {
            ++laneExploring;
        }

        QVariantMap row;
        row.insert(QStringLiteral("id"), QString::fromLatin1(sp.id));
        row.insert(QStringLiteral("track"), QString::fromLatin1(sp.dirName));
        row.insert(QStringLiteral("title"), QString::fromLatin1(sp.title));
        row.insert(QStringLiteral("scene"), sp.defaultScene);
        row.insert(QStringLiteral("tier"), QString::fromLatin1(sp.tier));
        row.insert(QStringLiteral("lane"), lane);
        row.insert(QStringLiteral("theorems"), thms);
        row.insert(QStringLiteral("sha12"), sha12);
        row.insert(QStringLiteral("audits"), auditSummary.isEmpty() ? QStringLiteral("awaiting peer audit") : auditSummary.join(QStringLiteral(" | ")));
        row.insert(QStringLiteral("highlight"), QString::fromLatin1(sp.highlight));
        row.insert(QStringLiteral("status"), status);
        row.insert(QStringLiteral("statusCode"), statusCode);
        row.insert(QStringLiteral("round"), latestRound);
        tracks.append(row);
    }

    m_discoveryTracks = tracks;
    m_totalTheorems = totalThm;
    m_certifiedTracks = certified;
    m_activeAuditTracks = activeAudit;
    m_laneCounts = {
        {QStringLiteral("exploring"), laneExploring},
        {QStringLiteral("pending"), lanePending},
        {QStringLiteral("proven"), laneProven},
        {QStringLiteral("killed"), laneKilled},
    };

    // Read Aletheia Deck live swarm feed (sanctioned read-only state JSON)
    QVariantList msgs;
    QVariantList workers;
    const QString feedPath = m_stateHome + QStringLiteral("/aletheia-deck/swarm_feed.json");
    const QString feedRaw = readTextBounded(feedPath, 524288);
    if (!feedRaw.isEmpty()) {
        const auto doc = QJsonDocument::fromJson(feedRaw.toUtf8());
        if (doc.isObject()) {
            const auto obj = doc.object();
            const auto wArr = obj.value(QStringLiteral("workers")).toArray();
            for (int i = 0; i < std::min<int>(wArr.size(), 12); ++i) {
                const auto w = wArr[i].toObject();
                QVariantMap wm;
                wm.insert(QStringLiteral("name"), w.value(QStringLiteral("name")).toString());
                wm.insert(QStringLiteral("state"), w.value(QStringLiteral("state")).toString());
                workers.append(wm);
            }
            const auto mArr = obj.value(QStringLiteral("messages")).toArray();
            const int start = std::max<int>(0, mArr.size() - 10);
            for (int i = mArr.size() - 1; i >= start; --i) {
                const auto m = mArr[i].toObject();
                QVariantMap mm;
                mm.insert(QStringLiteral("seq"), m.value(QStringLiteral("seq")).toInt());
                mm.insert(QStringLiteral("agent"), m.value(QStringLiteral("agent")).toString());
                mm.insert(QStringLiteral("preview"), m.value(QStringLiteral("preview")).toString());
                mm.insert(QStringLiteral("time"), m.value(QStringLiteral("time")).toString());
                msgs.append(mm);
            }
        }
    }
    m_swarmMessages = msgs;
    m_swarmWorkers = workers;

    // Rebuild the scene-3 constellation only when live counts/verdicts actually change.
    QString sig = QString::number(m_totalTheorems) + QLatin1Char('/') + QString::number(m_certifiedTracks);
    for (const auto &t : m_discoveryTracks) sig += QLatin1Char('|') + t.toMap().value(QStringLiteral("status")).toString();
    const bool changed = sig != m_discoverySignature;
    m_discoverySignature = sig;
    emit discoveryChanged();
    if (changed && m_activeScene == cockpit::SCENE_DISCOVERY_HUB) {
        rebuildActiveGeometry();
        emit sceneChanged();
    }
}

void CockpitBackend::refreshSystemTelemetry() {
    m_rssMiB = readSelfRssMiB();
    m_hw = cockpit::HyprIpc::inspectHardware();
    m_hardwareSummary = QStringLiteral("%1 (%2x%3 %4) | %5 (%6x%7 %8) | Touch=%9")
                            .arg(m_hw.primaryOutput)
                            .arg(m_hw.primaryWidth)
                            .arg(m_hw.primaryHeight)
                            .arg(m_hw.primaryActive ? QStringLiteral("ON") : QStringLiteral("OFF"))
                            .arg(m_hw.padOutput)
                            .arg(m_hw.padWidth)
                            .arg(m_hw.padHeight)
                            .arg(m_hw.padActive ? QStringLiteral("ON") : QStringLiteral("OFF"))
                            .arg(m_hw.touchDevices.size());

    // Lightweight Superwhisper readiness check (non-blocking if absent)
    const QString swBin = QStandardPaths::findExecutable(QStringLiteral("superwhisper"));
    if (swBin.isEmpty()) {
        m_superwhisperSummary = QStringLiteral("superwhisper: not found");
    } else if (m_superwhisperSummary.isEmpty()) {
        QProcess p;
        p.start(swBin, {QStringLiteral("status")});
        if (p.waitForFinished(450) && p.exitCode() == 0) {
            const auto obj = QJsonDocument::fromJson(p.readAllStandardOutput()).object();
            const bool ready = obj.value(QStringLiteral("ready")).toBool(false);
            const QString phase = obj.value(QStringLiteral("phase")).toString(QStringLiteral("idle"));
            const QString key = obj.value(QStringLiteral("shortcuts")).toObject().value(QStringLiteral("toggle")).toString(QStringLiteral("Ctrl+Alt+Space"));
            m_superwhisperSummary = QStringLiteral("Superwhisper %1 (%2) [%3]")
                                        .arg(ready ? QStringLiteral("READY") : QStringLiteral("WARMING"), phase, key);
        } else {
            m_superwhisperSummary = QStringLiteral("Superwhisper installed (daemon standby)");
        }
    }

    flushTelemetryToRingLog();
    emit telemetryChanged();
}

void CockpitBackend::switchLayoutMode(const QString &mode, bool applyLive) {
    const QJsonObject res = cockpit::HyprIpc::applyMode(mode, !applyLive);
    const QString norm = mode.trimmed().toUpper();
    m_layoutMode = (norm == QStringLiteral("B") || norm == QStringLiteral("MODE_B"))
                       ? QStringLiteral("B")
                       : (norm == QStringLiteral("SINGLE") ? QStringLiteral("single") : QStringLiteral("A"));

    m_narrationText = applyLive
                          ? QStringLiteral("Applied live Hyprland AF_UNIX Mode %1 (%2 / %3; 0 edits to ~/.config/hypr).")
                                .arg(m_layoutMode, m_hw.primaryOutput, m_hw.padOutput)
                          : QStringLiteral("Preview Mode %1 active (click Live Flip to execute Hyprland AF_UNIX commands).")
                                .arg(m_layoutMode);

    recordTouchTelemetry(cockpit::TELEM_LAYOUT_FLIP, applyLive ? 1.0f : 0.0f, 0, 0, 0,
                         QStringLiteral("layout"), m_layoutMode);
    Q_UNUSED(res);
    emit layoutChanged();
    emit sceneChanged();
}

QVariantMap CockpitBackend::assignSlice(const QString &sliceId, const QString &kind,
                                        const QString &assignee, const QString &note) {
    QVariantMap out;
    QString reason;
    if (!checkSlicePolicy(assignee, sliceId + QStringLiteral(" ") + note, &reason)) {
        m_lastPolicyBanner = QStringLiteral("BLOCKED: %1").arg(reason);
        emit policyBannerChanged();
        out.insert(QStringLiteral("ok"), false);
        out.insert(QStringLiteral("error"), reason);
        return out;
    }

    recordTouchTelemetry(cockpit::TELEM_SLICE_ASSIGN, 1.0f, 0, 0, 0,
                         sliceId.left(30), (kind + QStringLiteral(":") + assignee + QStringLiteral(" ") + note).left(62));
    flushTelemetryToRingLog();
    m_lastPolicyBanner = QStringLiteral("ASSIGNED [%1] %2 -> %3 (logged to telemetry mmap ring)").arg(kind, sliceId, assignee);
    emit policyBannerChanged();
    out.insert(QStringLiteral("ok"), true);
    out.insert(QStringLiteral("banner"), m_lastPolicyBanner);
    return out;
}

void CockpitBackend::applyHotQmlSample(int sampleId) {
    QString qml;
    if (sampleId == 1) {
        qml = QStringLiteral(R"QML(
import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

Rectangle {
    color: theme.surfaceElevated
    radius: theme.radius
    border.color: theme.accent
    border.width: 1
    implicitHeight: 170

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 12
        spacing: 8
        Label {
            text: qsTr("Hot-Swapped QML Fragment #1 — Exact Galois Quick-Snap")
            color: theme.accent
            font.bold: true
            font.pixelSize: 13
        }
        Label {
            text: qsTr("Injected live over POSIX mmap + AF_UNIX doorbell (zero Chromium/DOM).")
            color: theme.muted
            font.pixelSize: 11
            wrapMode: Text.WordWrap
            Layout.fillWidth: true
        }
        RowLayout {
            spacing: 6
            Repeater {
                model: [2, 4, 6, 8, 10, 12, 24]
                Button {
                    text: "N=" + modelData
                    highlighted: backend.steklovN === modelData
                    onClicked: backend.setSteklovN(modelData)
                    implicitHeight: 42
                }
            }
        }
    }
}
)QML");
    } else {
        qml = QStringLiteral(R"QML(
import QtQuick
import QtQuick.Controls
import QtQuick.Controls.Material
import QtQuick.Layouts

Rectangle {
    color: theme.surfaceElevated
    radius: theme.radius
    border.color: theme.accent
    border.width: 1
    implicitHeight: 170

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 12
        spacing: 8
        Label {
            text: qsTr("Hot-Swapped QML Fragment #2 — ADE Class-I Exact-6 Launcher")
            color: theme.accent
            font.bold: true
            font.pixelSize: 13
        }
        RowLayout {
            spacing: 6
            Repeater {
                model: [
                    { idx: 2, label: "A2" },
                    { idx: 3, label: "A3" },
                    { idx: 4, label: "D4" },
                    { idx: 5, label: "A7" },
                    { idx: 6, label: "D8" },
                    { idx: 7, label: "E8" },
                    { idx: 1, label: "V720" }
                ]
                Button {
                    text: modelData.label
                    highlighted: backend.polytopeIndex === modelData.idx
                    onClicked: backend.setPolytopeIndex(modelData.idx)
                    implicitHeight: 42
                }
            }
        }
    }
}
)QML");
    }

    QString err;
    if (!validateQmlFragment(qml, &err)) {
        m_hotQmlError = err;
        emit hotQmlChanged();
        return;
    }
    if (m_arena.isOpen()) {
        const uint64_t gen = m_arena.publishQmlFragment(qml.toStdString());
        m_lastArenaQmlGen = m_arena.arena()->qml_gen.load(std::memory_order_acquire);
        cockpit::ringDoorbell(m_doorbell.path(), cockpit::DB_QML, gen);
    }
    m_hotQmlSource = qml;
    m_hotQmlError.clear();
    ++m_hotQmlGen;
    emit hotQmlChanged();
}

void CockpitBackend::clearHotQml() {
    m_hotQmlSource.clear();
    m_hotQmlError.clear();
    ++m_hotQmlGen;
    emit hotQmlChanged();
}

void CockpitBackend::triggerSuperwhisperToggle() {
    const QString swBin = QStandardPaths::findExecutable(QStringLiteral("superwhisper"));
    if (swBin.isEmpty()) {
        m_narrationText = QStringLiteral("Superwhisper CLI not found on PATH.");
        emit sceneChanged();
        return;
    }
    QProcess::startDetached(swBin, {QStringLiteral("record")});
    m_narrationText = QStringLiteral("Toggled Superwhisper dictation (shortcut: Ctrl+Alt+Space).");
    emit sceneChanged();
}

void CockpitBackend::readSuperwhisperAndDispatch() {
    const QString swBin = QStandardPaths::findExecutable(QStringLiteral("superwhisper"));
    if (swBin.isEmpty()) return;
    QProcess p;
    p.start(swBin, {QStringLiteral("read")});
    if (!p.waitForFinished(1200) || p.exitCode() != 0) return;
    const QString raw = QString::fromUtf8(p.readAllStandardOutput()).trimmed();
    QString text = raw;
    const auto doc = QJsonDocument::fromJson(raw.toUtf8());
    if (doc.isObject()) {
        text = doc.object().value(QStringLiteral("text")).toString(
            doc.object().value(QStringLiteral("result")).toString());
    }
    if (!text.trimmed().isEmpty()) {
        runVoiceCommand(text);
    }
}

QVariantMap CockpitBackend::runVoiceCommand(const QString &transcript) {
    const QString raw = transcript.trimmed();
    const QString low = raw.toLower();
    QString spoken;

    if (low.contains(QStringLiteral("mode b")) || low.contains(QStringLiteral("screenpad"))) {
        switchLayoutMode(QStringLiteral("B"), false);
        spoken = QStringLiteral("Mode B selected: compact touch stage on ScreenPad Plus.");
    } else if (low.contains(QStringLiteral("mode a")) || low.contains(QStringLiteral("stage top"))) {
        switchLayoutMode(QStringLiteral("A"), false);
        spoken = QStringLiteral("Mode A selected: visual stage on upper 4K OLED.");
    } else if (low.contains(QStringLiteral("kahler")) || low.contains(QStringLiteral("krein")) || low.contains(QStringLiteral("bregman"))) {
        setActiveScene(cockpit::SCENE_KAHLER_BREGMAN);
        spoken = QStringLiteral("Showing Kahler-Schur PT-Krein and F4 Bregman curvature surface.");
    } else if (low.contains(QStringLiteral("wave")) || low.contains(QStringLiteral("swarm")) || low.contains(QStringLiteral("receipt"))) {
        setActiveScene(cockpit::SCENE_DISCOVERY_HUB);
        spoken = QStringLiteral("Showing Epistemic Discovery and Swarm Hub.");
    } else if (low.contains(QStringLiteral("steklov")) || low.contains(QStringLiteral("schur")) || low.contains(QStringLiteral("galois")) ||
               QRegularExpression(QStringLiteral(R"(\bn\s*(?:equals?|=)?\s*\d+)")).match(low).hasMatch()) {
        const auto m = QRegularExpression(QStringLiteral(R"(\bn\s*(?:equals?|=)?\s*(\d{1,2})\b)")).match(low);
        int n = m.hasMatch() ? m.captured(1).toInt() : 12;
        if (low.contains(QStringLiteral("obstruction")) || low.contains(QStringLiteral("ten"))) n = 10;
        setSteklovN(n);
        spoken = QStringLiteral("Steklov-Schur morph at N equals %1.").arg(m_steklovN);
    } else if (low.contains(QStringLiteral("720")) || low.contains(QStringLiteral("151"))) {
        setPolytopeIndex(1);
        spoken = QStringLiteral("Focused on V 720 global covering witness at 13.89 degrees.");
    } else if (low.contains(QStringLiteral("e8")) || low.contains(QStringLiteral("shallow")) || low.contains(QStringLiteral("deep"))) {
        setPolytopeIndex(7);
        spoken = QStringLiteral("Focused on E 8 root shell with D 8 deep versus A 8 shallow pi-defect split.");
    } else if (low.contains(QStringLiteral("leech"))) {
        setPolytopeIndex(10);
        spoken = QStringLiteral("Focused on Leech lattice Euclidean versus spherical decoupling theorem.");
    } else if (low.contains(QStringLiteral("d4")) || low.contains(QStringLiteral("24-cell"))) {
        setPolytopeIndex(4);
        spoken = QStringLiteral("Focused on D 4 24-cell: unique elastic 4-design and Class I shell.");
    } else {
        m_calloutText = raw.left(240);
        spoken = QStringLiteral("Pinned voice callout: %1").arg(m_calloutText);
        rebuildActiveGeometry();
        emit sceneChanged();
    }

    m_narrationText = spoken;
    recordTouchTelemetry(cockpit::TELEM_VOICE_CMD, 1.0f, 0, 0, 0, QStringLiteral("voice"), raw.left(62));
    playTactileFeedback(spoken);
    emit sceneChanged();

    QVariantMap out;
    out.insert(QStringLiteral("ok"), true);
    out.insert(QStringLiteral("spoken"), spoken);
    return out;
}

void CockpitBackend::playTactileFeedback(const QString &spokenSummary) {
    // Non-blocking local TTS if installed (espeak-ng / spd-say), otherwise zero-latency UI narration.
    const QString espeak = QStandardPaths::findExecutable(QStringLiteral("espeak-ng"));
    if (!espeak.isEmpty() && !spokenSummary.isEmpty()) {
        QProcess::startDetached(espeak, {spokenSummary.left(240)});
    }
}

void CockpitBackend::recordTouchTelemetry(int kind, float f0, float f1, float f2, float f3,
                                          const QString &label, const QString &detail) {
    if (!m_arena.isOpen()) return;
    m_arena.pushTelemetry(static_cast<cockpit::TelemetryKind>(kind), f0, f1, f2, f3,
                          label.toStdString(), detail.toStdString());
    ++m_telemetryCount;
}

void CockpitBackend::flushTelemetryToRingLog() {
    if (!m_arena.isOpen()) return;
    const auto events = m_arena.drainTelemetry(64);
    if (events.empty()) return;

    const QString dirPath = m_stateHome + QStringLiteral("/aletheion-cockpit");
    QDir().mkpath(dirPath);
    QFile f(dirPath + QStringLiteral("/telemetry.ndjson"));
    if (f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) {
        for (const auto &ev : events) {
            QJsonObject o;
            o.insert(QStringLiteral("ts_ns"), static_cast<qint64>(ev.timestamp_ns));
            o.insert(QStringLiteral("seq"), static_cast<int>(ev.seq));
            o.insert(QStringLiteral("kind"), static_cast<int>(ev.kind));
            o.insert(QStringLiteral("f0"), ev.f0);
            o.insert(QStringLiteral("f1"), ev.f1);
            o.insert(QStringLiteral("label"), QString::fromUtf8(ev.label));
            o.insert(QStringLiteral("detail"), QString::fromUtf8(ev.detail));
            f.write(QJsonDocument(o).toJson(QJsonDocument::Compact));
            f.write("\n");
        }
    }
}

QJsonObject CockpitBackend::buildStatusJson() const {
    QJsonObject o;
    o.insert(QStringLiteral("schema"), QStringLiteral("cockpit-stage-native/v1"));
    o.insert(QStringLiteral("rss_mib"), readSelfRssMiB());
    o.insert(QStringLiteral("arena_path"), QString::fromStdString(m_arena.path()));
    o.insert(QStringLiteral("arena_bytes"), static_cast<qint64>(m_arena.mappedBytes()));
    o.insert(QStringLiteral("doorbell_path"), QString::fromStdString(m_doorbell.path()));
    o.insert(QStringLiteral("active_scene"), m_activeScene);
    o.insert(QStringLiteral("layout_mode"), m_layoutMode);
    o.insert(QStringLiteral("steklov_n"), m_steklovN);
    o.insert(QStringLiteral("total_discovery_theorems"), m_totalTheorems);
    o.insert(QStringLiteral("primary_output"), m_hw.primaryOutput);
    o.insert(QStringLiteral("pad_output"), m_hw.padOutput);
    o.insert(QStringLiteral("primary_active"), m_hw.primaryActive);
    o.insert(QStringLiteral("pad_active"), m_hw.padActive);
    o.insert(QStringLiteral("touch_devices"), QJsonArray::fromStringList(m_hw.touchDevices));
    o.insert(QStringLiteral("stylus_devices"), QJsonArray::fromStringList(m_hw.stylusDevices));
    o.insert(QStringLiteral("superwhisper"), m_superwhisperSummary);
    o.insert(QStringLiteral("ipc_summary"), m_ipcSummary);
    return o;
}
