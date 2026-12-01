// Unit tests for the console status probe parsers (stdlib QtTest, zero bare asserts).
#include <QtTest>

#include "status_probe.h"

using namespace console;

class ConsoleProbeTest : public QObject {
    Q_OBJECT
private slots:
    void radarFeedCountsAndOrder();
    void radarFeedModelsAndBadInput();
    void swarmFeedParsing();
    void cliToolMatching();
    void theoremDeclCensus();
};

void ConsoleProbeTest::radarFeedCountsAndOrder() {
    const QByteArray json = R"({"total":3,"by_harness":{"claude":1,"qwen":2},)"
                            R"("workers":[{"harness":"qwen","model":"model-x"},)"
                            R"({"harness":"qwen","model":"model-x"},{"harness":"claude","model":""}]})";
    const auto [total, breakdown] = parseRadarFeed(json);
    QCOMPARE(total, 3);
    QCOMPARE(breakdown, QStringLiteral("qwen×2 · claude×1 · model-x"));
}

void ConsoleProbeTest::radarFeedModelsAndBadInput() {
    const auto empty = parseRadarFeed(QByteArray());
    QCOMPARE(empty.first, 0);
    QVERIFY(empty.second.isEmpty());
    const auto garbage = parseRadarFeed("not json");
    QCOMPARE(garbage.first, 0);
    QVERIFY(garbage.second.isEmpty());
    const auto idle = parseRadarFeed(R"({"total":0,"by_harness":{},"workers":[]})");
    QCOMPARE(idle.first, 0);
    QVERIFY(idle.second.isEmpty());
    const auto dup = parseRadarFeed(R"({"total":2,"by_harness":{"vibe":2},)"
                                    R"("workers":[{"model":"m-a"},{"model":"m-b"},{"model":"m-a"}]})");
    QCOMPARE(dup.second, QStringLiteral("vibe×2 · m-a, m-b"));
}

void ConsoleProbeTest::swarmFeedParsing() {
    const QByteArray json = R"({"head":7,"workers":[{"state":"working"},{"state":"idle"}],)"
                            R"("queue":[{"status":"COMPLETE done"},{"status":"OPEN"}],)"
                            R"("messages":[{"seq":2,"agent":"b","preview":"old"},)"
                            R"({"seq":9,"agent":"a","preview":"hi   there"}],)"
                            R"("gpu_lease":{"held":true,"holder":"pid 5"}})";
    const SwarmSummary s = parseSwarmFeed(json);
    QVERIFY(s.valid);
    QCOMPARE(s.head, 7);
    QCOMPARE(s.workers, 2);
    QCOMPARE(s.working, 1);
    QCOMPARE(s.queueOpen, 1);
    QCOMPARE(s.lastAgent, QStringLiteral("a"));
    QCOMPARE(s.lastPreview, QStringLiteral("hi there"));
    QVERIFY(s.gpuLeaseHeld);
    QCOMPARE(s.gpuHolder, QStringLiteral("pid 5"));
    QVERIFY(!parseSwarmFeed("[]").valid);
}

void ConsoleProbeTest::cliToolMatching() {
    // QByteArrayLiteral keeps embedded NULs; the const char* ctor truncates at argv[0].
    QCOMPARE(matchCliTool("claude", QByteArrayLiteral("claude\0-p\0x")), QStringLiteral("claude"));
    QCOMPARE(matchCliTool("node-MainThread",
                          QByteArrayLiteral("node\0/home/t/.local/share/mise/installs/qwen/latest/cli.js\0-p")),
             QStringLiteral("qwen"));
    QCOMPARE(matchCliTool("opencode", QByteArrayLiteral("opencode.exe\0serve")), QStringLiteral("opencode"));
    QVERIFY(matchCliTool("bash", QByteArrayLiteral("bash\0-c\0qwen -p x")).isEmpty());
    QVERIFY(matchCliTool("ffmpeg", QByteArrayLiteral("ffmpeg\0-i\0x")).isEmpty());
}

void ConsoleProbeTest::theoremDeclCensus() {
    const QString source = QStringLiteral(
        "theorem foo : True := trivial\n"
        "lemma bar : True := trivial\n"
        "-- theorem nope\n"
        "private theorem baz : True := trivial\n");
    QCOMPARE(countLeanTheoremDecls(source), 3);
}

QTEST_MAIN(ConsoleProbeTest)
#include "tst_console.moc"
