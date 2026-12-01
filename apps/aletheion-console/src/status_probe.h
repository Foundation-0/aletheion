// Swarm & Ground0 status strip backend. Ticks every 5 s only while the deck is
// visible; file sources are mtime-gated (no re-parse unless they changed), the
// Lean theorem census runs off the GUI thread at most once a minute, and the
// external-CLI census is a single cheap /proc walk.
#pragma once

#include <QDateTime>
#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QString>

class QTimer;
class QThreadPool;

namespace console {

struct SwarmSummary {
    bool valid = false;
    int workers = 0;
    int working = 0;
    qint64 head = 0;
    int queueOpen = 0;
    QString lastAgent;
    QString lastPreview;
    bool gpuLeaseHeld = false;
    QString gpuHolder;
};

SwarmSummary parseSwarmFeed(const QByteArray &json);
// (total, "harness×n · … · models") from aletheion-worker-radar --json; empty on bad input.
QPair<int, QString> parseRadarFeed(const QByteArray &json);
int countLeanTheoremDecls(const QString &source);
// Returns the external AI CLI a process belongs to ("claude", "qwen", ...) or empty.
QString matchCliTool(const QByteArray &comm, const QByteArray &cmdline);

class StatusProbe : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool active READ active WRITE setActive NOTIFY activeChanged)
    Q_PROPERTY(int theorems READ theorems NOTIFY updated)
    Q_PROPERTY(int leanFiles READ leanFiles NOTIFY updated)
    Q_PROPERTY(int ground0Entries READ ground0Entries NOTIFY updated)
    Q_PROPERTY(int ground0N1 READ ground0N1 NOTIFY updated)
    Q_PROPERTY(int swarmWorking READ swarmWorking NOTIFY updated)
    Q_PROPERTY(int swarmWorkers READ swarmWorkers NOTIFY updated)
    Q_PROPERTY(qint64 swarmHead READ swarmHead NOTIFY updated)
    Q_PROPERTY(QString lastAgent READ lastAgent NOTIFY updated)
    Q_PROPERTY(QString lastPreview READ lastPreview NOTIFY updated)
    Q_PROPERTY(int cliTasks READ cliTasks NOTIFY updated)
    Q_PROPERTY(QString cliBreakdown READ cliBreakdown NOTIFY updated)
    Q_PROPERTY(int radarTasks READ radarTasks NOTIFY updated)
    Q_PROPERTY(QString radarBreakdown READ radarBreakdown NOTIFY updated)
    Q_PROPERTY(bool gpuLeaseHeld READ gpuLeaseHeld NOTIFY updated)
    Q_PROPERTY(QString updatedAt READ updatedAt NOTIFY updated)
    Q_PROPERTY(int ticks READ ticks NOTIFY updated)

public:
    explicit StatusProbe(QObject *parent = nullptr);
    ~StatusProbe() override;

    void setPaths(const QString &expeditionRoot, const QString &swarmFeedPath, const QString &procRoot = QStringLiteral("/proc"));
    void setIntervalMs(int ms);

    bool active() const { return m_active; }
    void setActive(bool on);
    int theorems() const { return m_theorems; }
    int leanFiles() const { return m_leanFiles; }
    int ground0Entries() const { return m_g0Entries; }
    int ground0N1() const { return m_g0N1; }
    int swarmWorking() const { return m_swarm.working; }
    int swarmWorkers() const { return m_swarm.workers; }
    qint64 swarmHead() const { return m_swarm.head; }
    QString lastAgent() const { return m_swarm.lastAgent; }
    QString lastPreview() const { return m_swarm.lastPreview; }
    int cliTasks() const { return m_cliTasks; }
    QString cliBreakdown() const { return m_cliBreakdown; }
    int radarTasks() const { return m_radarTasks; }
    QString radarBreakdown() const { return m_radarBreakdown; }
    bool gpuLeaseHeld() const { return m_swarm.gpuLeaseHeld; }
    QString updatedAt() const { return m_updatedAt; }
    int ticks() const { return m_ticks; }

    Q_INVOKABLE void refresh();
    // Synchronous theorem census (tests); the timer path runs it on the thread pool.
    void scanTheoremsNow();

signals:
    void activeChanged();
    void updated();

private:
    void scanCliTasks();
    void scanRadar();
    void maybeScanTheorems();
    static QPair<int, int> theoremCensus(const QString &root);

    QTimer *m_timer = nullptr;
    QThreadPool *m_pool = nullptr;
    QElapsedTimer m_clock;
    bool m_active = false;
    QString m_root;
    QString m_feedPath;
    QString m_procRoot = QStringLiteral("/proc");

    QDateTime m_feedMtime;
    QDateTime m_g0Mtime;
    SwarmSummary m_swarm;
    int m_g0Entries = 0;
    int m_g0N1 = 0;
    int m_theorems = 0;
    int m_leanFiles = 0;
    qint64 m_lastTheoremScanMs = -1;
    bool m_theoremScanRunning = false;
    int m_cliTasks = 0;
    QString m_cliBreakdown;
    int m_radarTasks = 0;
    QString m_radarBreakdown;
    QString m_updatedAt;
    int m_ticks = 0;
};

}  // namespace console
