#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace cockpit {

struct DetectedDualScreen {
    QString primaryOutput = QStringLiteral("eDP-1");
    QString padOutput = QStringLiteral("DP-3");
    QString primaryDesc;
    QString padDesc;
    bool primaryActive = true;
    bool padActive = false;
    int primaryWidth = 3840;
    int primaryHeight = 2160;
    int padWidth = 3840;
    int padHeight = 1100;
    int rounding = 0;
    QStringList touchDevices;
    QStringList stylusDevices;
    QString hyprSocketPath;
};

struct HyprClient {
    QString address;          // "0x55d2..."
    QString cls;
    QString title;
    int workspace = 0;
    int monitor = -1;
    int focusHistoryId = 1 << 20;
    qint64 pid = 0;
};

// One window-piloting step. `lua` is the Hyprland 2.0 eval payload, `legacy` the pre-Lua dispatcher.
struct PilotStep {
    QString kind;             // "focus" | "move"
    QString address;          // window address (or "<class>" placeholder in previews)
    QString workspace;        // move target
    QString lua;
    QString legacy;
};

class HyprIpc {
public:
    static constexpr int kPrimaryWorkspace = 1;   // eDP-1 (stage-top in Mode A)
    static constexpr int kPadWorkspace = 11;      // DP-3 ScreenPad Plus

    // Hyprland 2.0 Lua dispatcher payloads (sent as `eval <lua>` over the request socket).
    static QString luaFocusWindow(const QString &address);
    static QString luaMoveActiveToWorkspace(const QString &workspace);

    static QList<HyprClient> queryClients(const QString &socketPath);
    // True when the compositor exposes hl.dsp.window.move (Hyprland 2.0 Lua dispatch).
    static bool probeLuaDispatch(const QString &socketPath);

    // Pure planner: Mode A / B / SIDE window placement as focus+move steps (terminal focused last).
    static QList<PilotStep> buildWindowPilot(const QString &mode, const QString &stageAddress,
                                             const QString &terminalAddress,
                                             int primaryWs = kPrimaryWorkspace, int padWs = kPadWorkspace);

    // Discovers $XDG_RUNTIME_DIR/hypr/<HYPRLAND_INSTANCE_SIGNATURE>/.socket.sock
    static QString discoverSocketPath();

    // Direct POSIX AF_UNIX SOCK_STREAM query to Hyprland (zero fork/exec).
    static bool queryRaw(const QString &socketPath, const QByteArray &command, QByteArray *replyOut,
                         QString *errorOut = nullptr, int timeoutMs = 400);

    static DetectedDualScreen inspectHardware(const QString &socketPath = {});

    // Legacy monitor-layout commands (used for the "single" OLED mode only).
    // ZERO edits to ~/.config/hypr/*; strictly runtime-reversible!
    static QStringList buildModeCommands(const DetectedDualScreen &hw, const QString &mode,
                                         const QString &stageAppClass = QStringLiteral("cockpit-stage"));

    // Executes Mode A / B / SIDE / FLIP (window piloting) or single (monitor layout) directly over
    // Hyprland's AF_UNIX socket, Lua-first with per-step legacy fallback, or returns a dry-run plan.
    static QJsonObject applyMode(const QString &mode, bool dryRun = true,
                                 const QString &socketPath = {},
                                 const QString &stateFileOverride = {});
};

}  // namespace cockpit
