#include "status_probe.h"

#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QThreadPool>
#include <QTimer>

#include <algorithm>
#include <map>

namespace console {

namespace {

QByteArray readBounded(const QString &path, qint64 cap) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return f.read(cap);
}

const QStringList &cliTools() {
    static const QStringList kTools = {
        QStringLiteral("claude"), QStringLiteral("agy"),   QStringLiteral("gemini"), QStringLiteral("codex"),
        QStringLiteral("opencode"), QStringLiteral("qwen"), QStringLiteral("grok"),  QStringLiteral("muse"),
        QStringLiteral("aider"),  QStringLiteral("crush"), QStringLiteral("goose"),  QStringLiteral("cursor-agent"),
        QStringLiteral("amp"),    QStringLiteral("kimi"),  QStringLiteral("droid"),  QStringLiteral("vibe"),
    };
    return kTools;
}

QString baseName(const QByteArray &path) {
    const int slash = path.lastIndexOf('/');
    return QString::fromLocal8Bit(slash >= 0 ? path.mid(slash + 1) : path);
}

}  // namespace

SwarmSummary parseSwarmFeed(const QByteArray &json) {
    SwarmSummary s;
    const QJsonDocument d = QJsonDocument::fromJson(json);
    if (!d.isObject()) return s;
    const QJsonObject o = d.object();
    s.valid = true;
    s.head = o.value(QStringLiteral("head")).toInteger(0);
    const QJsonArray workers = o.value(QStringLiteral("workers")).toArray();
    s.workers = static_cast<int>(workers.size());
    for (const auto &w : workers)
        if (w.toObject().value(QStringLiteral("state")).toString() == QLatin1String("working")) ++s.working;
    for (const auto &q : o.value(QStringLiteral("queue")).toArray()) {
        const QString st = q.toObject().value(QStringLiteral("status")).toString();
        if (!st.startsWith(QLatin1String("COMPLETE"), Qt::CaseInsensitive) && !st.startsWith(QLatin1String("KILLED"), Qt::CaseInsensitive)) ++s.queueOpen;
    }
    const QJsonArray msgs = o.value(QStringLiteral("messages")).toArray();
    if (!msgs.isEmpty()) {
        // Newest message = highest seq (robust to either ordering).
        QJsonObject best;
        qint64 bestSeq = -1;
        for (const auto &m : msgs) {
            const QJsonObject mo = m.toObject();
            const qint64 seq = mo.value(QStringLiteral("seq")).toInteger(-1);
            if (seq > bestSeq) {
                bestSeq = seq;
                best = mo;
            }
        }
        s.lastAgent = best.value(QStringLiteral("agent")).toString().left(48);
        QString preview = best.value(QStringLiteral("preview")).toString();
        preview.replace(QRegularExpression(QStringLiteral("\\s+")), QStringLiteral(" "));
        s.lastPreview = preview.left(160);
    }
    const QJsonObject lease = o.value(QStringLiteral("gpu_lease")).toObject();
    s.gpuLeaseHeld = lease.value(QStringLiteral("held")).toBool(false);
    s.gpuHolder = lease.value(QStringLiteral("holder")).toString();
    return s;
}

QPair<int, QString> parseRadarFeed(const QByteArray &json) {
    const QJsonObject o = QJsonDocument::fromJson(json).object();
    const QJsonObject by = o.value(QStringLiteral("by_harness")).toObject();
    QStringList keys = by.keys();
    std::sort(keys.begin(), keys.end(), [&](const QString &a, const QString &b) {
        const int ca = by.value(a).toInt(), cb = by.value(b).toInt();
        return ca != cb ? ca > cb : a < b;
    });
    QStringList parts;
    for (const QString &k : keys) parts << QStringLiteral("%1×%2").arg(k).arg(by.value(k).toInt());
    QStringList models;
    const QJsonArray workers = o.value(QStringLiteral("workers")).toArray();
    for (const auto &w : workers) {
        const QString m = w.toObject().value(QStringLiteral("model")).toString();
        if (!m.isEmpty() && !models.contains(m)) models << m;
    }
    QString breakdown = parts.join(QStringLiteral(" · "));
    if (!models.isEmpty()) breakdown += QStringLiteral(" · ") + models.join(QStringLiteral(", "));
    return {o.value(QStringLiteral("total")).toInt(0), breakdown};
}

int countLeanTheoremDecls(const QString &source) {
    static const QRegularExpression re(
        QStringLiteral("^[ \\t]*(?:@\\[[^\\]]*\\][ \\t]*)?(?:(?:private|protected|noncomputable|nonrec)[ \\t]+)*(?:theorem|lemma)[ \\t]+\\S"),
        QRegularExpression::MultilineOption);
    int n = 0;
    auto it = re.globalMatch(source);
    while (it.hasNext()) {
        it.next();
        ++n;
    }
    return n;
}

QString matchCliTool(const QByteArray &comm, const QByteArray &cmdline) {
    const QList<QByteArray> argv = cmdline.split('\0');
    const QString arg0 = argv.isEmpty() ? QString() : baseName(argv[0]);
    QString c = QString::fromLocal8Bit(comm).trimmed();
    if (c.endsWith(QLatin1String(".exe"))) c.chop(4);
    for (const QString &tool : cliTools()) {
        if (arg0 == tool || c == tool) return tool;
    }
    // Interpreter-hosted CLIs: node/bun/python running a tool's entry script.
    static const QStringList kHosts = {QStringLiteral("node"), QStringLiteral("bun"), QStringLiteral("deno"),
                                       QStringLiteral("python3"), QStringLiteral("python")};
    if (kHosts.contains(arg0) && argv.size() > 1) {
        const QString script = QString::fromLocal8Bit(argv[1]);
        for (const QString &tool : cliTools()) {
            if (script.contains(QStringLiteral("/installs/%1/").arg(tool)) || script.contains(QStringLiteral("/@%1").arg(tool)) ||
                script.endsWith(QLatin1Char('/') + tool))
                return tool;
        }
    }
    return {};
}

// ---------------------------------------------------------------------------

StatusProbe::StatusProbe(QObject *parent) : QObject(parent) {
    m_pool = new QThreadPool(this);
    m_pool->setMaxThreadCount(1);
    m_clock.start();
    m_timer = new QTimer(this);
    m_timer->setInterval(5000);
    m_timer->setTimerType(Qt::VeryCoarseTimer);
    connect(m_timer, &QTimer::timeout, this, &StatusProbe::refresh);

    QString root = qEnvironmentVariable("ALETHEION_EXPEDITION_ROOT");
    if (root.isEmpty()) root = QDir::homePath() + QStringLiteral("/Projects/expedition");
    QString feed = qEnvironmentVariable("ALETHEION_SWARM_FEED");
    if (feed.isEmpty()) {
        QString state = qEnvironmentVariable("XDG_STATE_HOME");
        if (state.isEmpty()) state = QDir::homePath() + QStringLiteral("/.local/state");
        feed = state + QStringLiteral("/aletheia-deck/swarm_feed.json");
    }
    m_root = root;
    m_feedPath = feed;
}

StatusProbe::~StatusProbe() {
    m_timer->stop();
    m_pool->waitForDone();  // the census task posts back to `this`; never outlive it
}

void StatusProbe::setPaths(const QString &expeditionRoot, const QString &swarmFeedPath, const QString &procRoot) {
    m_root = expeditionRoot;
    m_feedPath = swarmFeedPath;
    m_procRoot = procRoot;
    m_feedMtime = {};
    m_g0Mtime = {};
    m_lastTheoremScanMs = -1;
}

void StatusProbe::setIntervalMs(int ms) { m_timer->setInterval(std::max(250, ms)); }

void StatusProbe::setActive(bool on) {
    if (on == m_active) return;
    m_active = on;
    if (m_active) {
        refresh();
        m_timer->start();
    } else {
        m_timer->stop();
    }
    emit activeChanged();
}

void StatusProbe::refresh() {
    // Swarm feed (mtime-gated)
    const QFileInfo feedInfo(m_feedPath);
    if (feedInfo.exists() && feedInfo.lastModified() != m_feedMtime) {
        m_feedMtime = feedInfo.lastModified();
        const SwarmSummary s = parseSwarmFeed(readBounded(m_feedPath, 4 << 20));
        if (s.valid) m_swarm = s;
    }
    // Ground0 provenance catalog (mtime-gated)
    const QString g0Path = m_root + QStringLiteral("/scratch/GROUND0_PROVENANCE_CATALOG.json");
    const QFileInfo g0Info(g0Path);
    if (g0Info.exists() && g0Info.lastModified() != m_g0Mtime) {
        m_g0Mtime = g0Info.lastModified();
        const QJsonObject o = QJsonDocument::fromJson(readBounded(g0Path, 16 << 20)).object();
        m_g0Entries = static_cast<int>(o.value(QStringLiteral("entry_count")).toInteger(0));
        m_g0N1 = static_cast<int>(o.value(QStringLiteral("novelty_counts")).toObject().value(QStringLiteral("N1")).toInteger(0));
    }
    scanCliTasks();
    scanRadar();
    maybeScanTheorems();
    ++m_ticks;
    m_updatedAt = QTime::currentTime().toString(QStringLiteral("HH:mm:ss"));
    emit updated();
}

void StatusProbe::scanCliTasks() {
    struct Proc {
        QString tool;
        qint64 ppid = 0;
    };
    std::map<qint64, Proc> procs;
    QDir proc(m_procRoot);
    const QStringList entries = proc.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &e : entries) {
        bool ok = false;
        const qint64 pid = e.toLongLong(&ok);
        if (!ok) continue;
        const QString base = m_procRoot + QLatin1Char('/') + e;
        const QByteArray comm = readBounded(base + QStringLiteral("/comm"), 64).trimmed();
        const QByteArray cmdline = readBounded(base + QStringLiteral("/cmdline"), 4096);
        const QString tool = matchCliTool(comm, cmdline);
        if (tool.isEmpty()) continue;
        // ppid is field 4 of /proc/<pid>/stat, after the parenthesised comm.
        const QByteArray stat = readBounded(base + QStringLiteral("/stat"), 512);
        const int rp = stat.lastIndexOf(')');
        qint64 ppid = 0;
        if (rp > 0) {
            const QList<QByteArray> f = stat.mid(rp + 2).split(' ');
            if (f.size() > 1) ppid = f[1].toLongLong();
        }
        procs[pid] = {tool, ppid};
    }
    // Count task roots only: a node child of a `qwen` launcher is the same task.
    QHash<QString, int> counts;
    int total = 0;
    for (const auto &[pid, p] : procs) {
        const auto parent = procs.find(p.ppid);
        if (parent != procs.end() && parent->second.tool == p.tool) continue;
        ++counts[p.tool];
        ++total;
    }
    QStringList keys = counts.keys();
    std::sort(keys.begin(), keys.end(), [&](const QString &a, const QString &b) {
        return counts[a] != counts[b] ? counts[a] > counts[b] : a < b;
    });
    QStringList parts;
    for (const QString &k : keys) parts << QStringLiteral("%1 %2").arg(k).arg(counts[k]);
    m_cliTasks = total;
    m_cliBreakdown = parts.join(QStringLiteral(" · "));
}

void StatusProbe::scanRadar() {
    QProcess radar;
    radar.start(QDir::homePath() + QStringLiteral("/.local/bin/aletheion-worker-radar"),
                {QStringLiteral("--json")});
    if (!radar.waitForFinished(1000)) {
        radar.kill();
        return;
    }
    const auto [total, breakdown] = parseRadarFeed(radar.readAllStandardOutput());
    m_radarTasks = total;
    m_radarBreakdown = breakdown;
}

QPair<int, int> StatusProbe::theoremCensus(const QString &root) {
    int theorems = 0, files = 0;
    const QDir dir(root);
    const QStringList tracks = dir.entryList({QStringLiteral("track-*")}, QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &t : tracks) {
        QDirIterator it(root + QLatin1Char('/') + t, {QStringLiteral("*.lean")}, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString path = it.next();
            if (path.contains(QLatin1String("/.lake/"))) continue;
            ++files;
            theorems += countLeanTheoremDecls(QString::fromUtf8(readBounded(path, 8 << 20)));
        }
    }
    return {theorems, files};
}

void StatusProbe::scanTheoremsNow() {
    const auto [thm, files] = theoremCensus(m_root);
    m_theorems = thm;
    m_leanFiles = files;
    emit updated();
}

void StatusProbe::maybeScanTheorems() {
    const qint64 now = m_clock.elapsed();
    if (m_theoremScanRunning || (m_lastTheoremScanMs >= 0 && now - m_lastTheoremScanMs < 60000)) return;
    m_theoremScanRunning = true;
    m_lastTheoremScanMs = now;
    const QString root = m_root;
    m_pool->start([this, root]() {
        const auto census = theoremCensus(root);
        // Queued onto the GUI thread; dropped automatically if `this` is gone.
        QMetaObject::invokeMethod(this, [this, census]() {
            m_theorems = census.first;
            m_leanFiles = census.second;
            m_theoremScanRunning = false;
            emit updated();
        }, Qt::QueuedConnection);
    });
}

}  // namespace console
