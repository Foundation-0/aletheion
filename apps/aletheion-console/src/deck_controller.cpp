#include "deck_controller.h"

#include "shm_arena.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <limits>

namespace console {

namespace {

constexpr uint32_t kKeepPolytope = std::numeric_limits<uint32_t>::max();

struct AdeEntry {
    uint32_t index;
    const char *name;
};
// ADE Class-I shells in cockpit-stage's polytopeAtlas() order.
constexpr AdeEntry kAde[] = {{7, "E_8 root shell"}, {2, "A_2 hexagonal"}, {3, "A_3 cuboctahedron"},
                             {4, "D_4 24-cell"},    {5, "A_7 root shell"}, {6, "D_8 root shell"}};

QJsonArray parseArray(const QByteArray &json) {
    const QJsonDocument d = QJsonDocument::fromJson(json);
    return d.isArray() ? d.array() : QJsonArray {};
}

}  // namespace

DeckController::DeckController(QObject *parent) : QObject(parent) {
    m_dryRun = qEnvironmentVariableIntValue("ALETHEION_CONSOLE_DRY_RUN") == 1;
    m_pad.device = QStringLiteral("asus_screenpad");
    m_oled.device = QStringLiteral("intel_backlight");
    for (Backlight *b : {&m_pad, &m_oled}) {
        b->debounce = new QTimer(this);
        b->debounce->setSingleShot(true);
        b->debounce->setInterval(40);  // ≤25 Hz while dragging, trailing value always lands
        connect(b->debounce, &QTimer::timeout, this, [this, b]() { dispatchBrightness(*b); });
    }
    m_arenaPath = QString::fromStdString(cockpit::ShmArenaHandle::defaultArenaPath());
    m_doorbellPath = QString::fromStdString(cockpit::ShmArenaHandle::defaultDoorbellPath());
    refreshBrightness();
}

DeckController::~DeckController() = default;

void DeckController::setArenaPaths(const QString &arenaPath, const QString &doorbellPath) {
    m_arena.reset();
    m_arenaPath = arenaPath;
    m_doorbellPath = doorbellPath;
    m_dryRunArenaAllowed = true;
}

void DeckController::setDebounceMs(int ms) {
    m_pad.debounce->setInterval(std::max(0, ms));
    m_oled.debounce->setInterval(std::max(0, ms));
}

void DeckController::logCommand(const QString &line) {
    m_log.append(line);
    while (m_log.size() > 40) m_log.removeFirst();
    emit commandLogChanged();
}

// ---------------------------------------------------------------------------
// Process runner (argv only, never a shell)
// ---------------------------------------------------------------------------

void DeckController::run(const cmd::Command &c, Finished done) {
    if (!c.valid) {
        logCommand(QStringLiteral("REJECTED: ") + c.error);
        emit notice(c.error, QStringLiteral("error"));
        if (done) done(-1, {});
        return;
    }
    logCommand((m_dryRun ? QStringLiteral("[dry-run] ") : QString()) + c.display());
    if (m_runner) {
        m_runner(c, std::move(done));
        return;
    }
    if (m_dryRun) {
        QTimer::singleShot(0, this, [done]() {
            if (done) done(0, {});
        });
        return;
    }
    auto *proc = new QProcess(this);
    proc->setProgram(c.program);
    proc->setArguments(c.args);
    auto *watchdog = new QTimer(proc);
    watchdog->setSingleShot(true);
    connect(watchdog, &QTimer::timeout, proc, [proc]() { proc->kill(); });
    auto finishedOnce = std::make_shared<bool>(false);
    connect(proc, &QProcess::finished, this, [proc, done, finishedOnce](int code, QProcess::ExitStatus st) {
        if (*finishedOnce) return;
        *finishedOnce = true;
        const QByteArray out = proc->readAllStandardOutput();
        if (done) done(st == QProcess::NormalExit ? code : -1, out);
        proc->deleteLater();
    });
    const QString program = c.program;
    connect(proc, &QProcess::errorOccurred, this, [this, proc, done, finishedOnce, program](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart || *finishedOnce) return;
        *finishedOnce = true;
        emit notice(QStringLiteral("%1 is not installed").arg(program), QStringLiteral("error"));
        if (done) done(-1, {});
        proc->deleteLater();
    });
    proc->start(QIODevice::ReadOnly);
    watchdog->start(8000);
}

// ---------------------------------------------------------------------------
// Brightness
// ---------------------------------------------------------------------------

int DeckController::readBacklightPercent(const QString &device, bool *present) const {
    const QString base = m_backlightRoot + QLatin1Char('/') + device;
    QFile cur(base + QStringLiteral("/actual_brightness"));
    QFile max(base + QStringLiteral("/max_brightness"));
    if (!cur.open(QIODevice::ReadOnly) || !max.open(QIODevice::ReadOnly)) {
        if (present) *present = false;
        return -1;
    }
    bool ok1 = false, ok2 = false;
    const qint64 c = cur.read(32).trimmed().toLongLong(&ok1);
    const qint64 m = max.read(32).trimmed().toLongLong(&ok2);
    if (!ok1 || !ok2 || m <= 0) {
        if (present) *present = false;
        return -1;
    }
    if (present) *present = true;
    return static_cast<int>(std::clamp<qint64>(std::llround(100.0 * static_cast<double>(c) / static_cast<double>(m)), 0, 100));
}

void DeckController::refreshBrightness() {
    for (Backlight *b : {&m_pad, &m_oled}) {
        if (b->inFlight || b->pending >= 0) continue;  // never fight the finger
        bool present = false;
        const int pct = readBacklightPercent(b->device, &present);
        b->present = present;
        if (pct >= 0) b->current = pct;
    }
    emit brightnessChanged();
}

void DeckController::requestBrightness(Backlight &b, const QVariant &percent) {
    const auto pct = cmd::clampPercent(percent);
    if (!pct) {
        logCommand(QStringLiteral("REJECTED: brightness must be a number"));
        emit notice(QStringLiteral("Ignored invalid brightness value"), QStringLiteral("error"));
        return;
    }
    b.pending = *pct;
    b.current = *pct;
    emit brightnessChanged();
    if (!b.debounce->isActive()) b.debounce->start();
}

void DeckController::dispatchBrightness(Backlight &b) {
    if (b.pending < 0 || b.inFlight) return;  // in-flight completion re-dispatches the newest value
    const int value = b.pending;
    b.pending = -1;
    b.inFlight = true;
    b.inFlightValue = value;
    Backlight *bp = &b;
    run(cmd::brightnessSet(b.device, value), [this, bp](int code, const QByteArray &) {
        bp->inFlight = false;
        if (code != 0)
            emit notice(QStringLiteral("brightnessctl failed for %1").arg(bp->device), QStringLiteral("error"));
        if (bp->pending >= 0) dispatchBrightness(*bp);
    });
}

void DeckController::setPadBrightness(const QVariant &percent) { requestBrightness(m_pad, percent); }
void DeckController::setOledBrightness(const QVariant &percent) { requestBrightness(m_oled, percent); }

void DeckController::flushPending() {
    for (Backlight *b : {&m_pad, &m_oled}) {
        b->debounce->stop();
        dispatchBrightness(*b);
    }
}

void DeckController::pinOn() {
    run(cmd::displayAction(QStringLiteral("pin-on")), [this](int code, const QByteArray &) {
        emit notice(code == 0 ? QStringLiteral("Dual screens pinned on") : QStringLiteral("aletheion-display pin-on failed"),
                    code == 0 ? QStringLiteral("ok") : QStringLiteral("error"));
        QTimer::singleShot(600, this, &DeckController::refreshBrightness);
    });
}

void DeckController::sleepPad() {
    run(cmd::displayAction(QStringLiteral("pin-off")), [this](int code, const QByteArray &) {
        if (code != 0) emit notice(QStringLiteral("aletheion-display pin-off failed"), QStringLiteral("error"));
    });
}

// ---------------------------------------------------------------------------
// cockpit-stage remote: direct mmap arena + AF_UNIX doorbell (no fork/exec)
// ---------------------------------------------------------------------------

bool DeckController::publishToStage(uint32_t scene, uint32_t polytope, const QString &callout, bool layoutChange,
                                    uint32_t layoutMode) {
    if (m_dryRun && !m_dryRunArenaAllowed) {
        logCommand(QStringLiteral("[dry-run] arena scene=%1 polytope=%2 layout=%3").arg(scene).arg(polytope).arg(layoutMode));
        return true;
    }
    if (!m_arena) m_arena = std::make_unique<cockpit::ShmArenaHandle>();
    if (!m_arena->isOpen()) {
        std::string err;
        if (!m_arena->openOrCreate(m_arenaPath.toStdString(), true, &err)) {
            emit notice(QStringLiteral("Stage arena unavailable: %1").arg(QString::fromStdString(err)), QStringLiteral("error"));
            m_stageOnline = false;
            emit stageChanged();
            return false;
        }
    }
    cockpit::CockpitArena *a = m_arena->arena();
    const uint64_t t0 = cockpit::monotonicNowNs();
    const uint32_t lm = layoutChange ? layoutMode : a->layout_mode;
    const uint32_t poly = (polytope == kKeepPolytope) ? a->polytope_index : polytope;
    const uint64_t gen = m_arena->publishMetadata(scene, lm, a->steklov_n, poly, std::string(), std::string(),
                                                  callout.toStdString(), std::string());
    const uint32_t flags = cockpit::DB_PARAMS | (layoutChange ? cockpit::DB_LAYOUT : 0u);
    std::string dbErr;
    const bool rang = cockpit::ringDoorbell(m_doorbellPath.toStdString(), flags, gen, &dbErr);
    m_stageLatencyUs = static_cast<double>(cockpit::monotonicNowNs() - t0) / 1000.0;
    m_stageOnline = rang;
    logCommand(QStringLiteral("arena gen=%1 scene=%2 polytope=%3 doorbell=%4 %5us")
                   .arg(gen)
                   .arg(scene)
                   .arg(poly)
                   .arg(rang ? QStringLiteral("rang") : QStringLiteral("offline"))
                   .arg(m_stageLatencyUs, 0, 'f', 1));
    emit stageChanged();
    return true;
}

void DeckController::selectScene(int pill) {
    uint32_t scene = 0;
    uint32_t poly = kKeepPolytope;
    QString label;
    switch (pill) {
    case 1:
        if (m_activePill == 1) m_v120Index ^= 1;
        scene = cockpit::SCENE_V120_ADE;
        poly = static_cast<uint32_t>(m_v120Index);
        label = m_v120Index ? QStringLiteral("V_720 two-orbit") : QStringLiteral("V_120 600-cell");
        break;
    case 2:
        m_adeCursor = (m_activePill == 2) ? (m_adeCursor + 1) % static_cast<int>(std::size(kAde)) : std::max(0, m_adeCursor);
        scene = cockpit::SCENE_V120_ADE;
        poly = kAde[m_adeCursor].index;
        label = QStringLiteral("ADE Class I · %1").arg(QLatin1String(kAde[m_adeCursor].name));
        break;
    case 3:
        scene = cockpit::SCENE_STEKLOV_GALOIS;
        label = QStringLiteral("Steklov–Schur Galois descent");
        break;
    case 4:
        scene = cockpit::SCENE_KAHLER_BREGMAN;
        label = QStringLiteral("Kähler–Schur PT-Krein");
        break;
    case 5:
        scene = cockpit::SCENE_DISCOVERY_HUB;
        label = QStringLiteral("Discovery swarm hub");
        break;
    default:
        logCommand(QStringLiteral("REJECTED: scene pill out of range"));
        return;
    }
    m_activePill = pill;
    m_stageScene = static_cast<int>(scene);
    m_stageLabel = label;
    publishToStage(scene, poly, QStringLiteral("console · %1").arg(label), false, 0);
    emit stageChanged();
}

// ---------------------------------------------------------------------------
// Hyprland 2.0 Lua layout
// ---------------------------------------------------------------------------

void DeckController::setLayoutMode(const QString &mode) {
    const QString m = mode.trimmed().toUpper();
    if (m != QLatin1String("A") && m != QLatin1String("B")) {
        logCommand(QStringLiteral("REJECTED: layout mode must be A or B"));
        return;
    }
    applyLayout(m);
}

void DeckController::flipLayout() { applyLayout(m_layoutMode == QLatin1String("A") ? QStringLiteral("B") : QStringLiteral("A")); }

void DeckController::applyLayout(const QString &mode) {
    if (m_layoutBusy) return;
    m_layoutBusy = true;
    run(cmd::hyprQuery(QStringLiteral("monitors")), [this, mode](int code, const QByteArray &monJson) {
        if (code != 0) {
            m_layoutBusy = false;
            emit notice(QStringLiteral("Hyprland not reachable"), QStringLiteral("error"));
            return;
        }
        run(cmd::hyprQuery(QStringLiteral("clients")), [this, mode, monJson](int code2, const QByteArray &cliJson) {
            m_layoutBusy = false;
            const cmd::LayoutPlan plan = cmd::planLayout(mode, parseArray(monJson), code2 == 0 ? parseArray(cliJson) : QJsonArray {});
            if (!plan.valid && !m_dryRun) {
                emit notice(QStringLiteral("Layout %1: %2").arg(mode, plan.notes.join(QStringLiteral("; "))), QStringLiteral("error"));
                return;
            }
            if (!plan.lua.isEmpty()) run(cmd::hyprEval(plan.lua));
            if (!plan.notes.isEmpty()) emit notice(plan.notes.join(QStringLiteral("; ")), QStringLiteral("info"));
            m_layoutMode = mode;
            emit layoutChanged();
            publishToStage(static_cast<uint32_t>(m_stageScene), kKeepPolytope, QStringLiteral("console · Mode %1").arg(mode), true,
                           mode == QLatin1String("B") ? cockpit::LAYOUT_MODE_B : cockpit::LAYOUT_MODE_A);
        });
    });
}

// ---------------------------------------------------------------------------
// Superwhisper voice
// ---------------------------------------------------------------------------

void DeckController::toggleDictation() {
    run(cmd::voiceAction(QStringLiteral("status")), [this](int code, const QByteArray &out) {
        bool recording = m_dictating;
        if (code == 0) {
            const QJsonDocument d = QJsonDocument::fromJson(out);
            if (d.isObject()) recording = d.object().value(QStringLiteral("phase")).toString() == QLatin1String("recording");
        }
        run(cmd::voiceAction(recording ? QStringLiteral("stop") : QStringLiteral("start")), [this, recording](int c, const QByteArray &) {
            if (c != 0) {
                m_voiceStatus = QStringLiteral("Superwhisper unavailable");
                emit voiceChanged();
                return;
            }
            m_dictating = !recording;
            m_voiceStatus = m_dictating ? QStringLiteral("Listening…") : QStringLiteral("Transcribing…");
            emit voiceChanged();
            if (!m_dictating) {
                QTimer::singleShot(1600, this, [this]() {
                    if (!m_dictating) {
                        m_voiceStatus = QStringLiteral("Ready · tap Inject");
                        emit voiceChanged();
                    }
                });
            }
        });
    });
}

void DeckController::injectVoice() {
    auto deliver = [this](const QString &raw) {
        const QString text = cmd::sanitizeVoiceText(raw);
        if (text.isEmpty()) {
            m_voiceStatus = QStringLiteral("No transcript yet");
            emit voiceChanged();
            emit notice(QStringLiteral("No Superwhisper transcript to inject yet"), QStringLiteral("info"));
            return;
        }
        m_lastTranscript = text;
        m_voiceStatus = QStringLiteral("Injected %1 chars").arg(text.size());
        emit voiceChanged();
        emit voiceText(text);
    };
    run(cmd::voiceAction(QStringLiteral("status")), [this, deliver](int code, const QByteArray &out) {
        const QString fromStatus = code == 0 ? cmd::extractTranscript(out) : QString();
        if (!fromStatus.trimmed().isEmpty()) {
            deliver(fromStatus);
            return;
        }
        run(cmd::voiceAction(QStringLiteral("history")), [this, deliver](int c2, const QByteArray &out2) {
            const QString t = c2 == 0 ? cmd::extractTranscript(out2) : QString();
            deliver(t.trimmed().isEmpty() ? m_lastTranscript : t);
        });
    });
}

}  // namespace console
