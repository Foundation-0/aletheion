#include <QDir>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlExpression>
#include <QQuickStyle>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <algorithm>
#include <cmath>
#include <vector>

#include "backend.h"
#include "hypr_ipc.h"
#include "math_engine.h"
#include "shm_arena.h"
#include "stage_gl_item.h"
#include "theme.h"
#include "translator.h"

class CockpitStageTests : public QObject {
    Q_OBJECT

private slots:
    void testPosixMmapAndDoorbellSub100Us() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const std::string aPath = (tmp.path() + QStringLiteral("/arena.shm")).toStdString();
        const std::string dPath = (tmp.path() + QStringLiteral("/doorbell.sock")).toStdString();

        cockpit::ShmArenaHandle writer, reader;
        cockpit::DoorbellServer server;
        std::string err;
        QVERIFY2(writer.openOrCreate(aPath, true, &err), err.c_str());
        QVERIFY2(reader.openOrCreate(aPath, false, &err), err.c_str());
        QVERIFY2(server.bind(dPath, &err), err.c_str());

        const auto mesh = cockpit::buildPolytopeMesh(0, true, false);
        QCOMPARE(mesh.vertices.size(), size_t(121));  // 120 V_120 + 1 circumcenter witness
        QCOMPARE(mesh.edges.size(), size_t(720 * 2 + 4 * 2));  // 720 exact edges + 4 witness tethers

        // Benchmark 200 zero-copy mmap + AF_UNIX doorbell roundtrips
        std::vector<uint64_t> ns;
        ns.reserve(200);
        for (int i = 0; i < 200; ++i) {
            const uint64_t t0 = cockpit::monotonicNowNs();
            const uint64_t gen = writer.publishGeometry(mesh.vertices, mesh.edges, mesh.highlightOffset, mesh.highlightCount);
            QVERIFY(cockpit::ringDoorbell(dPath, cockpit::DB_GEOMETRY, gen));
            uint32_t flags = 0;
            uint64_t rxGen = 0;
            const int drained = server.drain(&flags, &rxGen);
            QCOMPARE(drained, 1);
            QCOMPARE(rxGen, gen);
            QVERIFY((flags & cockpit::DB_GEOMETRY) != 0);
            const uint32_t slot = reader.arena()->active_geom_slot & 1u;
            QCOMPARE(reader.arena()->geom[slot].vertex_count, uint32_t(121));
            const uint64_t t1 = cockpit::monotonicNowNs();
            ns.push_back(t1 - t0);
        }

        std::sort(ns.begin(), ns.end());
        const double p50Us = static_cast<double>(ns[ns.size() / 2]) / 1000.0;
        qInfo("POSIX mmap + AF_UNIX doorbell p50 latency = %.2f us", p50Us);
        QVERIFY2(p50Us < 100.0, qPrintable(QStringLiteral("p50 latency exceeded 100 us: %1").arg(p50Us)));

        // Verify deterministic Spliceware 256-bit ARX sponge digest
        uint8_t h1[32], h2[32];
        cockpit::arxSpongeHash256(mesh.vertices.data(), mesh.vertices.size() * sizeof(cockpit::Vertex4D), h1);
        cockpit::arxSpongeHash256(mesh.vertices.data(), mesh.vertices.size() * sizeof(cockpit::Vertex4D), h2);
        QCOMPARE(cockpit::hexDigest(h1, 16), cockpit::hexDigest(h2, 16));
    }

    void testSteklovSchurExactGaloisDescent() {
        // Pure-Q A_N and S_N: {2, 4, 6}
        for (int n : {2, 4, 6}) {
            const auto s = cockpit::computeSteklovExact(n);
            QVERIFY(s.isRationalSn);
            QVERIFY(!s.isStrictDescent);
        }
        // Strict Galois descent iff {8, 12}
        const auto s8 = cockpit::computeSteklovExact(8);
        QVERIFY(s8.isRationalSn && s8.isStrictDescent);
        QCOMPARE(s8.s0, cockpit::RatQ::make(19, 5));

        const auto s12 = cockpit::computeSteklovExact(12);
        QVERIFY(s12.isRationalSn && s12.isStrictDescent);
        QCOMPARE(s12.s0, cockpit::RatQ::make(109, 21));
        QCOMPARE(s12.archLoD1, cockpit::RatQ::make(49, 242));
        QCOMPARE(s12.archHiD1, cockpit::RatQ::make(10082, 49729));

        // Explicit Galois obstruction at N=10 in Q(sqrt(5))
        const auto s10 = cockpit::computeSteklovExact(10);
        QVERIFY(!s10.isRationalSn);
        QCOMPARE(s10.galoisClass, std::string("OBSTRUCTION"));
        QCOMPARE(s10.s0, cockpit::RatQ::make(9, 2));

        // Convergence check: g_1(48) strictly closer to 2/pi^2 than g_1(12)
        const auto s48 = cockpit::computeSteklovExact(48);
        QVERIFY(std::fabs(s48.g1Value - s48.rieszLimitD1) < std::fabs(s12.g1Value - s12.rieszLimitD1));
        QVERIFY(s48.maxSymbolDefect < (1.0 / 24.0));
    }

    void testV720AndAdeClassIExactSix() {
        const auto &atlas = cockpit::polytopeAtlas();
        QStringList classI;
        for (const auto &p : atlas) {
            if (p.dichotomyClass == "Class I") classI.append(QString::fromStdString(p.id));
        }
        QCOMPARE(classI, (QStringList{"A2", "A3", "D4", "A7", "D8", "E8"}));

        // V_720 = 120 (V_120) + 600 (exact tetrahedral duals V_600) + 1 (W_1 bisector witness) = 721!
        const auto v720 = cockpit::buildPolytopeMesh(1, true, false);
        QCOMPARE(v720.vertices.size(), size_t(721));
    }

    void testHotQmlValidatorFailClosed() {
        QString err;
        const QString good = QStringLiteral("import QtQuick\nimport QtQuick.Controls\nRectangle { width: 100; height: 40 }");
        QVERIFY2(CockpitBackend::validateQmlFragment(good, &err), qPrintable(err));

        const QString badImport = QStringLiteral("import QtQuick\nimport Qt.labs.platform\nItem {}");
        QVERIFY(!CockpitBackend::validateQmlFragment(badImport, &err));
        QVERIFY(err.contains(QStringLiteral("FORBIDDEN_QML_IMPORT")));

        const QString badEval = QStringLiteral("import QtQuick\nItem { Component.onCompleted: eval('1+1') }");
        QVERIFY(!CockpitBackend::validateQmlFragment(badEval, &err));
        QVERIFY(err.contains(QStringLiteral("FORBIDDEN_QML_SYMBOL")));
    }

    void testSlicePolicyGuardsAndTelemetryRing() {
        QString reason;
        QVERIFY(CockpitBackend::checkSlicePolicy(QStringLiteral("compute-peer"), QStringLiteral("ML-SILITRAIN"), &reason));
        QVERIFY(CockpitBackend::checkSlicePolicy(QStringLiteral("proof-only"), QStringLiteral("STEKLOV-PI lean proof"), &reason));
        QVERIFY(!CockpitBackend::checkSlicePolicy(QStringLiteral("untrusted-peer"), QStringLiteral("STEKLOV-PI"), &reason));
        QVERIFY(reason.contains(QStringLiteral("ASSIGNEE_DISABLED")));
        QVERIFY(!CockpitBackend::checkSlicePolicy(QStringLiteral("proof-only"), QStringLiteral("ML-SILITRAIN cuda quant"), &reason));
        QVERIFY(reason.contains(QStringLiteral("PROOF_ONLY_ON_ML_OR_INFERENCE")));

        // Verify telemetry ring wraparound and non-blocking SPSC drain
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        cockpit::ShmArenaHandle h;
        QVERIFY(h.openOrCreate((tmp.path() + QStringLiteral("/ring.shm")).toStdString(), true));
        for (int i = 0; i < 300; ++i) {
            QVERIFY(h.pushTelemetry(cockpit::TELEM_TOUCH_ORBIT, static_cast<float>(i), 0, 0, 0, "orbit", "touch"));
        }
        const auto drained = h.drainTelemetry(64);
        QCOMPARE(drained.size(), size_t(64));
    }

    void testHyprlandDirectModeDryRunZeroConfigEdits() {
        const auto resA = cockpit::HyprIpc::applyMode(QStringLiteral("A"), true);
        QVERIFY(resA.value(QStringLiteral("ok")).toBool());
        QVERIFY(resA.value(QStringLiteral("dry_run")).toBool());
        QCOMPARE(resA.value(QStringLiteral("config_hypr_mutated")).toBool(), false);
        QCOMPARE(resA.value(QStringLiteral("primary_output")).toString(), QStringLiteral("eDP-1"));
        QCOMPARE(resA.value(QStringLiteral("pad_output")).toString(), QStringLiteral("DP-3"));

        const auto resB = cockpit::HyprIpc::applyMode(QStringLiteral("B"), true);
        QVERIFY(resB.value(QStringLiteral("ok")).toBool());
        QVERIFY(resB.value(QStringLiteral("commands")).toArray().size() >= 4);
    }

    void testAllScenesProduceRichGeometry() {
        const int n = static_cast<int>(cockpit::polytopeAtlas().size());
        QCOMPARE(n, 11);
        for (int i = 0; i < n; ++i) {
            const auto m = cockpit::buildPolytopeMesh(i, true, true);
            QVERIFY2(m.vertices.size() >= 3 && m.edges.size() >= 2, cockpit::polytopeAtlas()[i].id.c_str());
            for (uint32_t e : m.edges) QVERIFY(e < m.vertices.size());
        }
        for (int N : {2, 4, 6, 8, 10, 12, 24, 64}) {
            const auto m = cockpit::buildSteklovMorphMesh(N);
            QVERIFY(m.vertices.size() > static_cast<size_t>(N + 32));  // ring + staircase
            for (uint32_t e : m.edges) QVERIFY(e < m.vertices.size());
        }
        const auto k = cockpit::buildKahlerBregmanMesh(0.65f);
        QVERIFY(k.vertices.size() > 28 * 28 + 48 + 100);  // dome + EP ring + cone + saddle
        for (uint32_t e : k.edges) QVERIFY(e < k.vertices.size());

        std::vector<cockpit::DiscoveryNode> nodes(8);
        for (int i = 0; i < 8; ++i) { nodes[i].theorems = 100 + 25 * i; nodes[i].status = i % 3; }
        const auto g = cockpit::buildDiscoveryGraphMesh(nodes, {{7, 0}, {6, 1}, {0, 2}, {-1, 3}});
        QVERIFY(g.vertices.size() > 9);
        QVERIFY(g.vertices[0].size < g.vertices[7].size);  // size scales with theorem count
        for (uint32_t e : g.edges) QVERIFY(e < g.vertices.size());
        QVERIFY(cockpit::buildDiscoveryGraphMesh({}, {}).vertices.empty());
    }

    void testOffscreenQmlLoadAndVoiceRouter() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        QQuickStyle::setStyle(QStringLiteral("Material"));

        Theme theme(tmp.path());
        Translator translator(tmp.path() + QStringLiteral("/lang"));
        CockpitBackend backend(tmp.path() + QStringLiteral("/arena.shm"),
                               tmp.path() + QStringLiteral("/doorbell.sock"),
                               {}, tmp.path());

        // Test deterministic Superwhisper voice command routing
        const auto r1 = backend.runVoiceCommand(QStringLiteral("switch to N equals 10 obstruction"));
        QVERIFY(r1.value(QStringLiteral("ok")).toBool());
        QCOMPARE(backend.activeScene(), int(cockpit::SCENE_STEKLOV_GALOIS));
        QCOMPARE(backend.steklovN(), 10);

        const auto r2 = backend.runVoiceCommand(QStringLiteral("show V720 covering defect"));
        QVERIFY(r2.value(QStringLiteral("ok")).toBool());
        QCOMPARE(backend.activeScene(), int(cockpit::SCENE_V120_ADE));
        QCOMPARE(backend.polytopeIndex(), 1);

        // Verify qrc:/Main.qml loads cleanly offscreen with ZERO QML warnings!
        QTest::failOnWarning(QRegularExpression(QStringLiteral("ReferenceError|TypeError|Binding loop|qrc:/Main\\.qml")));
        qmlRegisterType<StageGlItem>("Aletheion.Stage", 1, 0, "StageGlItem");
        QQmlApplicationEngine engine;
        engine.rootContext()->setContextProperty(QStringLiteral("translator"), &translator);
        engine.rootContext()->setContextProperty(QStringLiteral("theme"), &theme);
        engine.rootContext()->setContextProperty(QStringLiteral("backend"), &backend);
        engine.load(QUrl(QStringLiteral("qrc:/Main.qml")));
        QVERIFY2(!engine.rootObjects().isEmpty(), "Main.qml failed to load offscreen");

        // Regression: StageGlItem must receive the backend (not bind to itself) and see >0 V / >0 E.
        QObject *root = engine.rootObjects().first();
        auto *stage = root->findChild<StageGlItem *>(QStringLiteral("stageGl"));
        QVERIFY2(stage, "StageGlItem objectName=stageGl not found");
        QVERIFY2(stage->typedBackend() == &backend, "StageGlItem.backend is not bound to CockpitBackend");
        QCoreApplication::processEvents();
        QVERIFY2(stage->vertexCount() > 0, "StageGlItem vertexCount == 0 on startup");
        QVERIFY2(stage->edgeCount() > 0, "StageGlItem edgeCount == 0 on startup");

        // Every setter Main.qml calls must be callable as a function from QML (zero TypeErrors).
        const char *calls[] = {
            "backend.setActiveScene(0)", "backend.setPolytopeIndex(10)", "backend.setPolytopeIndex(2)",
            "backend.setShowCoveringWitness(false)", "backend.setShowShallowSplit(false)",
            "backend.setShowCoveringWitness(true)", "backend.setShowShallowSplit(true)",
            "backend.setActiveScene(1)", "backend.setSteklovN(10)", "backend.setSteklovN(12)",
            "backend.setActiveScene(2)", "backend.setKahlerGamma(0.9)",
            "backend.setActiveScene(3)", "backend.refreshLiveReceipts()",
        };
        for (const char *js : calls) {
            QQmlExpression expr(engine.rootContext(), root, QString::fromLatin1(js));
            expr.evaluate();
            QVERIFY2(!expr.hasError(), qPrintable(QString::fromLatin1(js) + QStringLiteral(": ") + expr.error().toString()));
            QCoreApplication::processEvents();
            QVERIFY2(stage->vertexCount() > 0 && stage->edgeCount() > 0, js);
        }
        QCOMPARE(backend.activeScene(), int(cockpit::SCENE_DISCOVERY_HUB));
        for (const auto &t : backend.discoveryTracks()) {
            const auto m = t.toMap();
            qInfo("%s %d thms | %s", qPrintable(m.value(QStringLiteral("track")).toString().left(10)),
                  m.value(QStringLiteral("theorems")).toInt(), qPrintable(m.value(QStringLiteral("status")).toString()));
        }

        // Exercise hot-swap QML fragment live inside offscreen engine!
        backend.applyHotQmlSample(1);
        QCOMPARE(backend.hotQmlGeneration(), 1);
        QVERIFY(backend.hotQmlError().isEmpty());
        QCoreApplication::processEvents();
        backend.applyHotQmlSample(2);
        QCOMPARE(backend.hotQmlGeneration(), 2);
        QVERIFY(backend.hotQmlError().isEmpty());
        QCoreApplication::processEvents();

        qInfo("Offscreen Qt6+QML test RSS = %.1f MiB", CockpitBackend::readSelfRssMiB());
    }
};

QTEST_MAIN(CockpitStageTests)
#include "cockpit-stage_tests.moc"
