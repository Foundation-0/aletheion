// cockpit-stage — Bare-metal native Wayland/OpenGL 4.6 + Qt Quick 6 live visual stage
// for ASUS ZenBook Pro Duo UX582HS (Omarchy 4.5.0 / Hyprland 0.56.2 / Aletheion).
// Zero Chromium, zero HTTP/WebSocket/SSE: POSIX mmap arena + AF_UNIX doorbell (<100 us IPC).

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QIcon>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSurfaceFormat>
#include <QUrl>

#include <algorithm>
#include <cstdio>
#include <iostream>
#include <numeric>
#include <unistd.h>
#include <vector>

#include "backend.h"
#include "hypr_ipc.h"
#include "math_engine.h"
#include "shm_arena.h"
#include "stage_gl_item.h"
#include "theme.h"
#include "translator.h"

namespace {

int runCliPush(const QStringList &args) {
    QString arenaPath = QString::fromStdString(cockpit::ShmArenaHandle::defaultArenaPath());
    QString doorbellPath = QString::fromStdString(cockpit::ShmArenaHandle::defaultDoorbellPath());
    int scene = -1;
    int polytope = -1;
    int steklovN = -1;
    QString vertFile, fragFile, qmlFile, callout, narration, layoutStr;

    for (int i = 0; i < args.size(); ++i) {
        const QString &a = args[i];
        auto nextVal = [&]() -> QString { return (i + 1 < args.size()) ? args[++i] : QString(); };
        if (a == QStringLiteral("--arena")) arenaPath = nextVal();
        else if (a == QStringLiteral("--doorbell")) doorbellPath = nextVal();
        else if (a == QStringLiteral("--scene")) scene = nextVal().toInt();
        else if (a == QStringLiteral("--polytope")) polytope = nextVal().toInt();
        else if (a == QStringLiteral("--N")) steklovN = nextVal().toInt();
        else if (a == QStringLiteral("--vert")) vertFile = nextVal();
        else if (a == QStringLiteral("--frag")) fragFile = nextVal();
        else if (a == QStringLiteral("--qml")) qmlFile = nextVal();
        else if (a == QStringLiteral("--callout")) callout = nextVal();
        else if (a == QStringLiteral("--narration")) narration = nextVal();
        else if (a == QStringLiteral("--layout")) layoutStr = nextVal();
    }

    cockpit::ShmArenaHandle arena;
    std::string err;
    if (!arena.openOrCreate(arenaPath.toStdString(), true, &err)) {
        std::cerr << "ERROR: " << err << "\n";
        return 1;
    }

    const uint64_t t0 = cockpit::monotonicNowNs();
    uint32_t flags = 0;
    uint64_t gen = arena.arena()->generation.load(std::memory_order_relaxed);

    if (scene >= 0 || polytope >= 0 || steklovN >= 0 || !callout.isEmpty() || !narration.isEmpty() || !layoutStr.isEmpty()) {
        uint32_t sId = scene >= 0 ? static_cast<uint32_t>(scene) : arena.arena()->scene_id;
        uint32_t pIdx = polytope >= 0 ? static_cast<uint32_t>(polytope) : arena.arena()->polytope_index;
        uint32_t sN = steklovN >= 0 ? static_cast<uint32_t>(steklovN) : arena.arena()->steklov_n;
        uint32_t lm = arena.arena()->layout_mode;
        if (!layoutStr.isEmpty()) {
            const QString u = layoutStr.toUpper();
            lm = (u == QStringLiteral("B")) ? cockpit::LAYOUT_MODE_B
                 : (u == QStringLiteral("SINGLE") ? cockpit::LAYOUT_SINGLE : cockpit::LAYOUT_MODE_A);
            flags |= cockpit::DB_LAYOUT;
        }
        gen = arena.publishMetadata(sId, lm, sN, pIdx, "", "", callout.toStdString(), narration.toStdString());
        flags |= cockpit::DB_PARAMS;

        if (sId == cockpit::SCENE_V120_ADE) {
            auto mesh = cockpit::buildPolytopeMesh(static_cast<int>(pIdx), true, true);
            gen = arena.publishGeometry(mesh.vertices, mesh.edges, mesh.highlightOffset, mesh.highlightCount);
            flags |= cockpit::DB_GEOMETRY;
        } else if (sId == cockpit::SCENE_STEKLOV_GALOIS) {
            auto mesh = cockpit::buildSteklovMorphMesh(static_cast<int>(sN));
            gen = arena.publishGeometry(mesh.vertices, mesh.edges, mesh.highlightOffset, mesh.highlightCount);
            flags |= cockpit::DB_GEOMETRY;
        } else if (sId == cockpit::SCENE_KAHLER_BREGMAN) {
            auto mesh = cockpit::buildKahlerBregmanMesh(arena.arena()->kahler_gamma);
            gen = arena.publishGeometry(mesh.vertices, mesh.edges, mesh.highlightOffset, mesh.highlightCount);
            flags |= cockpit::DB_GEOMETRY;
        }
    }

    if (!vertFile.isEmpty() || !fragFile.isEmpty()) {
        std::string vSrc, fSrc;
        if (!vertFile.isEmpty()) {
            QFile vf(vertFile);
            if (!vf.open(QIODevice::ReadOnly)) { std::cerr << "ERROR: cannot read " << vertFile.toStdString() << "\n"; return 1; }
            vSrc = vf.readAll().toStdString();
        }
        if (!fragFile.isEmpty()) {
            QFile ff(fragFile);
            if (!ff.open(QIODevice::ReadOnly)) { std::cerr << "ERROR: cannot read " << fragFile.toStdString() << "\n"; return 1; }
            fSrc = ff.readAll().toStdString();
        }
        gen = arena.publishShaders(vSrc, fSrc);
        flags |= cockpit::DB_SHADER;
    }

    if (!qmlFile.isEmpty()) {
        QFile qf(qmlFile);
        if (!qf.open(QIODevice::ReadOnly)) { std::cerr << "ERROR: cannot read " << qmlFile.toStdString() << "\n"; return 1; }
        const QString qSrc = QString::fromUtf8(qf.readAll());
        QString qErr;
        if (!CockpitBackend::validateQmlFragment(qSrc, &qErr)) {
            std::cerr << "ERROR: " << qErr.toStdString() << "\n";
            return 1;
        }
        gen = arena.publishQmlFragment(qSrc.toStdString());
        flags |= cockpit::DB_QML;
    }

    std::string dbErr;
    const bool rang = cockpit::ringDoorbell(doorbellPath.toStdString(), flags, gen, &dbErr);
    const uint64_t elapsedUs = (cockpit::monotonicNowNs() - t0) / 1000ULL;

    QJsonObject out;
    out.insert(QStringLiteral("ok"), true);
    out.insert(QStringLiteral("generation"), static_cast<qint64>(gen));
    out.insert(QStringLiteral("flags"), static_cast<int>(flags));
    out.insert(QStringLiteral("doorbell_rang"), rang);
    if (!rang && !dbErr.empty()) out.insert(QStringLiteral("doorbell_note"), QString::fromStdString(dbErr));
    out.insert(QStringLiteral("elapsed_us"), static_cast<qint64>(elapsedUs));
    std::cout << QJsonDocument(out).toJson(QJsonDocument::Indented).toStdString();
    return 0;
}

int runCliBenchmarkIpc(int iters) {
    iters = std::clamp(iters, 10, 20000);
    const QString tmpDir = QDir::tempPath() + QStringLiteral("/cockpit-ipc-bench-%1").arg(::getpid());
    QDir().mkpath(tmpDir);
    const std::string aPath = (tmpDir + QStringLiteral("/bench.shm")).toStdString();
    const std::string dPath = (tmpDir + QStringLiteral("/bench.sock")).toStdString();

    cockpit::ShmArenaHandle writer, reader;
    cockpit::DoorbellServer server;
    std::string err;
    if (!writer.openOrCreate(aPath, true, &err) || !reader.openOrCreate(aPath, false, &err) || !server.bind(dPath, &err)) {
        std::cerr << "ERROR: " << err << "\n";
        return 1;
    }

    const auto mesh = cockpit::buildPolytopeMesh(0, true, false);  // Exact V_120 (120V / 720E)
    std::vector<uint64_t> latenciesNs;
    latenciesNs.reserve(static_cast<size_t>(iters));

    for (int i = 0; i < iters; ++i) {
        const uint64_t t0 = cockpit::monotonicNowNs();
        const uint64_t gen = writer.publishGeometry(mesh.vertices, mesh.edges, mesh.highlightOffset, mesh.highlightCount);
        cockpit::ringDoorbell(dPath, cockpit::DB_GEOMETRY, gen);
        uint32_t flags = 0;
        uint64_t rxGen = 0;
        server.drain(&flags, &rxGen);
        const uint32_t slot = reader.arena()->active_geom_slot & 1u;
        volatile uint32_t vc = reader.arena()->geom[slot].vertex_count;
        Q_UNUSED(vc);
        const uint64_t t1 = cockpit::monotonicNowNs();
        latenciesNs.push_back(t1 - t0);
    }

    std::sort(latenciesNs.begin(), latenciesNs.end());
    const double p50Us = static_cast<double>(latenciesNs[latenciesNs.size() / 2]) / 1000.0;
    const double p99Us = static_cast<double>(latenciesNs[(latenciesNs.size() * 99) / 100]) / 1000.0;
    const double minUs = static_cast<double>(latenciesNs.front()) / 1000.0;

    server.close();
    writer.close();
    reader.close();
    QDir(tmpDir).removeRecursively();

    QJsonObject out;
    out.insert(QStringLiteral("ok"), p99Us < 500.0);
    out.insert(QStringLiteral("iterations"), iters);
    out.insert(QStringLiteral("payload"), QStringLiteral("V_120 raw float32 (121V, 724E) + 256-bit ARX + AF_UNIX doorbell"));
    out.insert(QStringLiteral("min_us"), minUs);
    out.insert(QStringLiteral("p50_us"), p50Us);
    out.insert(QStringLiteral("p99_us"), p99Us);
    out.insert(QStringLiteral("sub_100us_p50"), p50Us < 100.0);
    out.insert(QStringLiteral("rss_mib"), CockpitBackend::readSelfRssMiB());
    std::cout << QJsonDocument(out).toJson(QJsonDocument::Indented).toStdString();
    return (p50Us < 100.0) ? 0 : 1;
}

}  // namespace

int main(int argc, char *argv[]) {
    QStringList rawArgs;
    for (int i = 1; i < argc; ++i) rawArgs.append(QString::fromLocal8Bit(argv[i]));

    // Headless CLI agent subcommands (zero display needed, per omarchy-app SKILL.md)
    if (!rawArgs.isEmpty()) {
        const QString cmd = rawArgs[0];
        if (cmd == QStringLiteral("push")) {
            return runCliPush(rawArgs.mid(1));
        }
        if (cmd == QStringLiteral("benchmark-ipc")) {
            int iters = 1000;
            for (int i = 1; i < rawArgs.size(); ++i) {
                if (rawArgs[i] == QStringLiteral("--iters") && i + 1 < rawArgs.size()) {
                    iters = rawArgs[++i].toInt();
                }
            }
            return runCliBenchmarkIpc(iters);
        }
        if (cmd == QStringLiteral("mode")) {
            const QString modeArg = rawArgs.size() >= 2 ? rawArgs[1] : QStringLiteral("A");
            const bool applyLive = rawArgs.contains(QStringLiteral("--apply"));
            const QJsonObject res = cockpit::HyprIpc::applyMode(modeArg, !applyLive);
            std::cout << QJsonDocument(res).toJson(QJsonDocument::Indented).toStdString();
            return res.value(QStringLiteral("ok")).toBool() ? 0 : 1;
        }
        if (cmd == QStringLiteral("status")) {
            qputenv("QT_QPA_PLATFORM", "offscreen");
            QCoreApplication coreApp(argc, argv);
            CockpitBackend backend;
            std::cout << QJsonDocument(backend.buildStatusJson()).toJson(QJsonDocument::Indented).toStdString();
            return 0;
        }
        if (cmd == QStringLiteral("--help") || cmd == QStringLiteral("-h")) {
            std::cout
                << "cockpit-stage — Bare-metal Native Wayland/OpenGL 4.6 + Qt Quick 6 Stage\n"
                << "Usage:\n"
                << "  cockpit-stage [open] [--mode A|B]      Launch native Wayland GUI\n"
                << "  cockpit-stage status                   Print live JSON hardware/arena/Discovery status\n"
                << "  cockpit-stage push [--scene 0..4] [--polytope 0..10] [--N 12] [--frag f.glsl] [--qml f.qml]\n"
                << "  cockpit-stage mode <A|B|single> [--apply]  Preview (or live-apply) Hyprland AF_UNIX layout\n"
                << "  cockpit-stage benchmark-ipc [--iters 1000] Measure POSIX mmap + AF_UNIX latency (us)\n";
            return 0;
        }
    }

    // Native OpenGL 4.6 Core on Intel Iris Xe Mesa (ZERO discrete RTX 3080 VRAM touched!).
    QQuickWindow::setGraphicsApi(QSGRendererInterface::OpenGL);
    QSurfaceFormat fmt;
    fmt.setRenderableType(QSurfaceFormat::OpenGL);
    fmt.setProfile(QSurfaceFormat::CoreProfile);
    fmt.setVersion(4, 6);
    fmt.setDepthBufferSize(24);
    fmt.setSamples(4);
    fmt.setSwapInterval(1);  // Native Wayland VSync
    QSurfaceFormat::setDefaultFormat(fmt);

    QGuiApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("cockpit-stage"));
    app.setApplicationVersion(QStringLiteral("0.1.0"));
    app.setDesktopFileName(QStringLiteral("cockpit-stage"));
    app.setWindowIcon(QIcon::fromTheme(QStringLiteral("cockpit-stage")));

    QQuickStyle::setStyle(QStringLiteral("Material"));

    Translator translator;
    app.installTranslator(&translator);

    Theme theme;
    CockpitBackend backend;

    for (int i = 0; i < rawArgs.size(); ++i) {
        if (rawArgs[i] == QStringLiteral("--mode") && i + 1 < rawArgs.size()) {
            backend.switchLayoutMode(rawArgs[++i], false);
        }
    }

    qmlRegisterType<StageGlItem>("Aletheion.Stage", 1, 0, "StageGlItem");

    QQmlApplicationEngine engine;
    QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
    engine.rootContext()->setContextProperty(QStringLiteral("translator"), &translator);
    engine.rootContext()->setContextProperty(QStringLiteral("theme"), &theme);
    engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
    engine.load(QUrl(QStringLiteral("qrc:/Main.qml")));
    if (engine.rootObjects().isEmpty())
        return 1;

    return app.exec();
}
