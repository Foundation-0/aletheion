// Touch Command Deck backend: dual hardware brightness, cockpit-stage remote
// (POSIX mmap arena + AF_UNIX doorbell, no subprocess), Hyprland 2.0 Lua layout
// flips, and Superwhisper voice → PTY injection. All external programs run via
// argv-only QProcess (no shell) built by system_commands.
#pragma once

#include <QHash>
#include <QObject>
#include <QString>
#include <QStringList>

#include <functional>
#include <memory>

#include "system_commands.h"

class QTimer;

namespace cockpit {
class ShmArenaHandle;
}

namespace console {

class DeckController : public QObject {
    Q_OBJECT
    Q_PROPERTY(int padBrightness READ padBrightness NOTIFY brightnessChanged)
    Q_PROPERTY(int oledBrightness READ oledBrightness NOTIFY brightnessChanged)
    Q_PROPERTY(bool padBacklightPresent READ padBacklightPresent NOTIFY brightnessChanged)
    Q_PROPERTY(bool oledBacklightPresent READ oledBacklightPresent NOTIFY brightnessChanged)
    Q_PROPERTY(int stageScene READ stageScene NOTIFY stageChanged)
    Q_PROPERTY(int activePill READ activePill NOTIFY stageChanged)
    Q_PROPERTY(QString stageLabel READ stageLabel NOTIFY stageChanged)
    Q_PROPERTY(bool stageOnline READ stageOnline NOTIFY stageChanged)
    Q_PROPERTY(double stageLatencyUs READ stageLatencyUs NOTIFY stageChanged)
    Q_PROPERTY(QString layoutMode READ layoutMode NOTIFY layoutChanged)
    Q_PROPERTY(bool dictating READ dictating NOTIFY voiceChanged)
    Q_PROPERTY(QString voiceStatus READ voiceStatus NOTIFY voiceChanged)
    Q_PROPERTY(QString lastTranscript READ lastTranscript NOTIFY voiceChanged)
    Q_PROPERTY(bool dryRun READ dryRun CONSTANT)
    Q_PROPERTY(QStringList commandLog READ commandLog NOTIFY commandLogChanged)

public:
    // Runner seam: tests inject a recorder; production uses QProcess.
    using Finished = std::function<void(int exitCode, const QByteArray &stdoutData)>;
    using Runner = std::function<void(const cmd::Command &, Finished)>;

    explicit DeckController(QObject *parent = nullptr);
    ~DeckController() override;

    void setRunner(Runner runner) { m_runner = std::move(runner); }
    void setDryRun(bool on) { m_dryRun = on; }
    void setBacklightRoot(const QString &root) { m_backlightRoot = root; }
    void setArenaPaths(const QString &arenaPath, const QString &doorbellPath);
    void setDebounceMs(int ms);

    int padBrightness() const { return m_pad.current; }
    int oledBrightness() const { return m_oled.current; }
    bool padBacklightPresent() const { return m_pad.present; }
    bool oledBacklightPresent() const { return m_oled.present; }
    int stageScene() const { return m_stageScene; }
    int activePill() const { return m_activePill; }
    QString stageLabel() const { return m_stageLabel; }
    bool stageOnline() const { return m_stageOnline; }
    double stageLatencyUs() const { return m_stageLatencyUs; }
    QString layoutMode() const { return m_layoutMode; }
    bool dictating() const { return m_dictating; }
    QString voiceStatus() const { return m_voiceStatus; }
    QString lastTranscript() const { return m_lastTranscript; }
    bool dryRun() const { return m_dryRun; }
    QStringList commandLog() const { return m_log; }

    Q_INVOKABLE void setPadBrightness(const QVariant &percent);
    Q_INVOKABLE void setOledBrightness(const QVariant &percent);
    Q_INVOKABLE void refreshBrightness();
    Q_INVOKABLE void pinOn();
    Q_INVOKABLE void sleepPad();
    Q_INVOKABLE void selectScene(int pill);  // 1..5
    Q_INVOKABLE void setLayoutMode(const QString &mode);
    Q_INVOKABLE void flipLayout();
    Q_INVOKABLE void toggleDictation();
    Q_INVOKABLE void injectVoice();
    Q_INVOKABLE void flushPending();  // fire debounced brightness immediately (tests / app exit)

signals:
    void brightnessChanged();
    void stageChanged();
    void layoutChanged();
    void voiceChanged();
    void commandLogChanged();
    void notice(const QString &text, const QString &kind);
    void voiceText(const QString &text);

private:
    struct Backlight {
        QString device;
        int current = 50;
        int pending = -1;
        int inFlightValue = -1;
        bool inFlight = false;
        bool present = false;
        QTimer *debounce = nullptr;
    };

    void run(const cmd::Command &c, Finished done = {});
    void requestBrightness(Backlight &b, const QVariant &percent);
    void dispatchBrightness(Backlight &b);
    int readBacklightPercent(const QString &device, bool *present) const;
    bool publishToStage(uint32_t scene, uint32_t polytope, const QString &callout, bool layoutChange, uint32_t layoutMode);
    void applyLayout(const QString &mode);
    void logCommand(const QString &line);

    Runner m_runner;
    bool m_dryRun = false;
    QString m_backlightRoot = QStringLiteral("/sys/class/backlight");
    Backlight m_pad;
    Backlight m_oled;

    std::unique_ptr<cockpit::ShmArenaHandle> m_arena;
    QString m_arenaPath;
    QString m_doorbellPath;
    int m_stageScene = 0;
    int m_activePill = 0;
    int m_v120Index = 0;
    int m_adeCursor = -1;
    QString m_stageLabel = QStringLiteral("—");
    bool m_stageOnline = false;
    double m_stageLatencyUs = 0.0;

    QString m_layoutMode = QStringLiteral("A");
    bool m_layoutBusy = false;
    bool m_dryRunArenaAllowed = false;

    bool m_dictating = false;
    QString m_voiceStatus = QStringLiteral("Ready");
    QString m_lastTranscript;

    QStringList m_log;
};

}  // namespace console
