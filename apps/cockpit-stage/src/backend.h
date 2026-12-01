#pragma once

#include "hypr_ipc.h"
#include "math_engine.h"
#include "shm_arena.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QSocketNotifier>
#include <QString>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>

class CockpitBackend : public QObject {
    Q_OBJECT
    Q_PROPERTY(int activeScene READ activeScene WRITE setActiveScene NOTIFY sceneChanged)
    Q_PROPERTY(int polytopeIndex READ polytopeIndex WRITE setPolytopeIndex NOTIFY sceneChanged)
    Q_PROPERTY(int steklovN READ steklovN WRITE setSteklovN NOTIFY sceneChanged)
    Q_PROPERTY(double kahlerGamma READ kahlerGamma WRITE setKahlerGamma NOTIFY sceneChanged)
    Q_PROPERTY(bool showCoveringWitness READ showCoveringWitness WRITE setShowCoveringWitness NOTIFY sceneChanged)
    Q_PROPERTY(bool showShallowSplit READ showShallowSplit WRITE setShowShallowSplit NOTIFY sceneChanged)
    Q_PROPERTY(QString layoutMode READ layoutMode NOTIFY layoutChanged)
    Q_PROPERTY(QString stageTitle READ stageTitle NOTIFY sceneChanged)
    Q_PROPERTY(QString stageSubtitle READ stageSubtitle NOTIFY sceneChanged)
    Q_PROPERTY(QString calloutText READ calloutText NOTIFY sceneChanged)
    Q_PROPERTY(QString narrationText READ narrationText NOTIFY sceneChanged)
    Q_PROPERTY(QVariantList polytopeList READ polytopeList CONSTANT)
    Q_PROPERTY(QVariantMap currentPolytope READ currentPolytope NOTIFY sceneChanged)
    Q_PROPERTY(QVariantMap currentSteklov READ currentSteklov NOTIFY sceneChanged)
    Q_PROPERTY(QVariantList discoveryTracks READ discoveryTracks NOTIFY discoveryChanged)
    Q_PROPERTY(QVariantList swarmMessages READ swarmMessages NOTIFY discoveryChanged)
    Q_PROPERTY(QVariantList swarmWorkers READ swarmWorkers NOTIFY discoveryChanged)
    Q_PROPERTY(QVariantMap laneCounts READ laneCounts NOTIFY discoveryChanged)
    Q_PROPERTY(int totalTheorems READ totalTheorems NOTIFY discoveryChanged)
    Q_PROPERTY(int certifiedTracks READ certifiedTracks NOTIFY discoveryChanged)
    Q_PROPERTY(int activeAuditTracks READ activeAuditTracks NOTIFY discoveryChanged)
    Q_PROPERTY(QVariantList stageLabels READ stageLabels NOTIFY stageLabelsChanged)
    Q_PROPERTY(int stageLabelVertexCount READ stageLabelVertexCount NOTIFY stageLabelsChanged)
    Q_PROPERTY(QString hyprStatus READ hyprStatus NOTIFY layoutChanged)
    Q_PROPERTY(bool hyprStatusOk READ hyprStatusOk NOTIFY layoutChanged)
    Q_PROPERTY(QString hotQmlSource READ hotQmlSource NOTIFY hotQmlChanged)
    Q_PROPERTY(int hotQmlGeneration READ hotQmlGeneration NOTIFY hotQmlChanged)
    Q_PROPERTY(QString hotQmlError READ hotQmlError NOTIFY hotQmlChanged)
    Q_PROPERTY(QString hardwareSummary READ hardwareSummary NOTIFY telemetryChanged)
    Q_PROPERTY(QString superwhisperSummary READ superwhisperSummary NOTIFY telemetryChanged)
    Q_PROPERTY(QString ipcSummary READ ipcSummary NOTIFY arenaUpdated)
    Q_PROPERTY(double rssMiB READ rssMiB NOTIFY telemetryChanged)
    Q_PROPERTY(int telemetryCount READ telemetryCount NOTIFY telemetryChanged)
    Q_PROPERTY(QString lastPolicyBanner READ lastPolicyBanner NOTIFY policyBannerChanged)

public:
    explicit CockpitBackend(const QString &arenaPath = {},
                            const QString &doorbellPath = {},
                            const QString &expeditionDir = {},
                            const QString &stateHome = {},
                            QObject *parent = nullptr);
    ~CockpitBackend() override;

    cockpit::CockpitArena *arenaPtr() { return m_arena.arena(); }
    const std::string &arenaPath() const { return m_arena.path(); }
    const std::string &doorbellPath() const { return m_doorbell.path(); }

    int activeScene() const { return m_activeScene; }
    Q_INVOKABLE void setActiveScene(int sceneId);

    int polytopeIndex() const { return m_polytopeIndex; }
    Q_INVOKABLE void setPolytopeIndex(int idx);

    int steklovN() const { return m_steklovN; }
    Q_INVOKABLE void setSteklovN(int n);

    double kahlerGamma() const { return m_kahlerGamma; }
    Q_INVOKABLE void setKahlerGamma(double g);

    bool showCoveringWitness() const { return m_showCoveringWitness; }
    Q_INVOKABLE void setShowCoveringWitness(bool v);

    bool showShallowSplit() const { return m_showShallowSplit; }
    Q_INVOKABLE void setShowShallowSplit(bool v);

    QString layoutMode() const { return m_layoutMode; }
    QString stageTitle() const { return m_stageTitle; }
    QString stageSubtitle() const { return m_stageSubtitle; }
    QString calloutText() const { return m_calloutText; }
    QString narrationText() const { return m_narrationText; }

    QVariantList polytopeList() const;
    QVariantMap currentPolytope() const;
    QVariantMap currentSteklov() const;

    QVariantList discoveryTracks() const { return m_discoveryTracks; }
    QVariantList swarmMessages() const { return m_swarmMessages; }
    QVariantList swarmWorkers() const { return m_swarmWorkers; }
    QVariantMap laneCounts() const { return m_laneCounts; }
    int totalTheorems() const { return m_totalTheorems; }
    int certifiedTracks() const { return m_certifiedTracks; }
    int activeAuditTracks() const { return m_activeAuditTracks; }
    QVariantList stageLabels() const { return m_stageLabels; }
    int stageLabelVertexCount() const { return m_stageLabelVertexCount; }
    QString hyprStatus() const { return m_hyprStatus; }
    bool hyprStatusOk() const { return m_hyprStatusOk; }

    QString hotQmlSource() const { return m_hotQmlSource; }
    int hotQmlGeneration() const { return m_hotQmlGen; }
    QString hotQmlError() const { return m_hotQmlError; }

    QString hardwareSummary() const { return m_hardwareSummary; }
    QString superwhisperSummary() const { return m_superwhisperSummary; }
    QString ipcSummary() const { return m_ipcSummary; }
    double rssMiB() const { return m_rssMiB; }
    int telemetryCount() const { return m_telemetryCount; }
    QString lastPolicyBanner() const { return m_lastPolicyBanner; }

    // Fail-closed QML fragment validator (allows QtQuick / Controls / Material / Layouts only).
    static bool validateQmlFragment(const QString &source, QString *errorOut);

    // Fail-closed multi-agent slice assignment guard (untrusted denylist; proof-only peers barred from ML/RL/inference).
    static bool checkSlicePolicy(const QString &assignee, const QString &sliceTag, QString *reasonOut);

    static double readSelfRssMiB();

    Q_INVOKABLE void refreshLiveReceipts();
    // mode: "A" | "B" | "SIDE" | "FLIP" | "single". applyLive=true pilots windows via Hyprland 2.0 Lua.
    Q_INVOKABLE void switchLayoutMode(const QString &mode, bool applyLive = false);
    Q_INVOKABLE QVariantMap assignSlice(const QString &sliceId, const QString &kind,
                                        const QString &assignee, const QString &note);
    Q_INVOKABLE void applyHotQmlSample(int sampleId);
    Q_INVOKABLE void clearHotQml();
    Q_INVOKABLE void triggerSuperwhisperToggle();
    Q_INVOKABLE void readSuperwhisperAndDispatch();
    Q_INVOKABLE QVariantMap runVoiceCommand(const QString &transcript);
    Q_INVOKABLE void recordTouchTelemetry(int kind, float f0, float f1, float f2, float f3,
                                          const QString &label, const QString &detail);

    // Headless status report for `cockpit-stage status --json`.
    QJsonObject buildStatusJson() const;

signals:
    void sceneChanged();
    void layoutChanged();
    void discoveryChanged();
    void hotQmlChanged();
    void telemetryChanged();
    void arenaUpdated();
    void policyBannerChanged();
    void stageLabelsChanged();

private slots:
    void onDoorbellActivated();
    void refreshSystemTelemetry();

private:
    void rebuildActiveGeometry();
    QString m_discoverySignature;
    void pullFromArenaAfterDoorbell(uint32_t flags);
    void flushTelemetryToRingLog();
    void playTactileFeedback(const QString &spokenSummary);

    QString m_expeditionDir;
    QString m_stateHome;
    cockpit::ShmArenaHandle m_arena;
    cockpit::DoorbellServer m_doorbell;
    QSocketNotifier *m_doorbellNotifier = nullptr;
    QTimer m_receiptTimer;
    QTimer m_sysTimer;

    int m_activeScene = cockpit::SCENE_V120_ADE;
    int m_polytopeIndex = 0;
    int m_steklovN = 12;
    double m_kahlerGamma = 0.65;
    bool m_showCoveringWitness = true;
    bool m_showShallowSplit = true;

    QString m_layoutMode = QStringLiteral("A");
    QString m_stageTitle;
    QString m_stageSubtitle;
    QString m_calloutText;
    QString m_narrationText;

    QVariantList m_discoveryTracks;
    QVariantList m_swarmMessages;
    QVariantList m_swarmWorkers;
    QVariantMap m_laneCounts;
    int m_totalTheorems = 0;
    int m_certifiedTracks = 0;
    int m_activeAuditTracks = 0;
    QVariantList m_stageLabels;
    int m_stageLabelVertexCount = 0;
    QString m_hyprStatus;
    bool m_hyprStatusOk = true;

    QString m_hotQmlSource;
    int m_hotQmlGen = 0;
    uint64_t m_lastArenaQmlGen = 0;
    QString m_hotQmlError;

    cockpit::DetectedDualScreen m_hw;
    QString m_hardwareSummary;
    QString m_superwhisperSummary;
    QString m_ipcSummary;
    double m_rssMiB = 0.0;
    int m_telemetryCount = 0;
    QString m_lastPolicyBanner;
};
