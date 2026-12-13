// Pure, side-effect-free command construction & validation for every external
// action the deck can trigger. Every command is an argv vector handed straight
// to execve() via QProcess — never a shell string — and every value that comes
// from a touch slider, the voice engine or Hyprland JSON is validated here.
#pragma once

#include <QJsonArray>
#include <QString>
#include <QStringList>
#include <QVariant>

#include <optional>

namespace console::cmd {

struct Command {
    QString program;
    QStringList args;
    bool valid = false;
    QString error;

    QString display() const { return valid ? (QStringList {program} + args).join(QLatin1Char(' ')) : QStringLiteral("<invalid: %1>").arg(error); }
};

inline constexpr int kMinPercent = 1;
inline constexpr int kMaxPercent = 100;

// Accepts ints, finite doubles and strings of the exact form "  42", "42.4", "42%".
// Anything else (NaN, "50; reboot", "$(…)", "1e3", empty) is rejected outright;
// numeric values outside 1..100 are clamped into range.
std::optional<int> clampPercent(const QVariant &value);

QStringList allowedBacklights();  // asus_screenpad (DP-3), intel_backlight (eDP-1)
bool isAllowedBacklight(const QString &device);
Command brightnessSet(const QString &device, const QVariant &percent);

QStringList allowedDisplayVerbs();  // aletheion-display subcommands the deck may run
Command displayAction(const QString &verb);

QStringList allowedVoiceVerbs();  // superwhisper subcommands the deck may run
Command voiceAction(const QString &verb);

// Hyprland 2.0 Lua (hyprctl eval). Window addresses and workspace ids come from
// `hyprctl -j` JSON and are re-validated before being spliced into Lua source.
bool isValidHyprAddress(const QString &address);
bool isValidWorkspaceId(qint64 id);
QString luaMoveWindow(const QString &address, qint64 workspace);
Command hyprEval(const QString &lua);
Command hyprQuery(const QString &what);  // monitors | clients | activewindow

struct WindowRef {
    QString address;
    QString monitor;
    qint64 workspace = 0;
    bool found = false;
};

struct LayoutPlan {
    QString mode;  // "A" or "B"
    QString lua;
    QStringList notes;
    bool valid = false;
};

// Mode A: Stage on the top OLED (eDP-1), console on the ScreenPad (DP-3).
// Mode B: console on top for long-form work, Stage on the touch pad.
LayoutPlan planLayout(const QString &mode, const QJsonArray &monitors, const QJsonArray &clients,
                      const QString &stageClass = QStringLiteral("cockpit-stage"),
                      const QString &consoleClass = QStringLiteral("aletheion-console"),
                      const QString &topOutput = QStringLiteral("eDP-1"),
                      const QString &padOutput = QStringLiteral("DP-3"));
WindowRef findWindow(const QJsonArray &clients, const QJsonArray &monitors, const QString &cls);

// Voice → PTY: strips C0/C1 controls (incl. ESC, so no escape-sequence injection),
// folds newlines to spaces (dictation never auto-executes), caps length.
QString sanitizeVoiceText(const QString &text, int maxChars = 4000);
// Extracts transcript text from `superwhisper status` (.last) / `history list` JSON or plain output.
QString extractTranscript(const QByteArray &output);

}  // namespace console::cmd
