#include "app_setup.h"

#include "deck_controller.h"
#include "status_probe.h"
#include "terminal_item.h"
#include "theme_palette.h"

#include <QQmlContext>
#include <QQmlEngine>
#include <QVariantMap>

#include <algorithm>
#include <cmath>

namespace console {

QString usageText() {
    return QStringLiteral(
        "aletheion-console — native libvterm terminal + touch deck for the ScreenPad Plus (DP-3)\n"
        "\n"
        "Usage: aletheion-console [--cmd \"COMMAND\"] [--font-size PT] [--cwd DIR] [--no-deck] [--dry-run]\n"
        "\n"
        "  --cmd \"COMMAND\"   Run COMMAND in the PTY instead of $SHELL -l\n"
        "  --font-size PT     Terminal font size in points (7..32, default 11.5)\n"
        "  --cwd DIR          Working directory (default $HOME)\n"
        "  --no-deck          Start with the touch deck collapsed (full-width terminal)\n"
        "  --dry-run          Log deck actions instead of executing them\n"
        "\n"
        "Keys: Ctrl+Shift+C/V copy/paste · Ctrl+= / Ctrl+- / Ctrl+0 zoom · Shift+PgUp/PgDn scrollback\n"
        "      Shift+Enter sends CSI-u ESC[13;2u · touch: drag = scrollback, pinch = zoom\n");
}

ParseOutcome parseOptions(const QStringList &args, ConsoleOptions *out, QString *error) {
    ConsoleOptions o;
    auto valueFor = [&](int &i, const QString &name, QString *val) -> bool {
        const QString a = args[i];
        if (a.startsWith(name + QLatin1Char('='))) {
            *val = a.mid(name.size() + 1);
            return true;
        }
        if (i + 1 >= args.size()) {
            if (error) *error = QStringLiteral("%1 needs a value").arg(name);
            return false;
        }
        *val = args[++i];
        return true;
    };
    for (int i = 0; i < args.size(); ++i) {
        const QString a = args[i];
        QString v;
        if (a == QLatin1String("-h") || a == QLatin1String("--help")) return ParseOutcome::Help;
        if (a == QLatin1String("--version")) return ParseOutcome::Version;
        if (a == QLatin1String("--no-deck")) { o.deckOpen = false; continue; }
        if (a == QLatin1String("--dry-run")) { o.dryRun = true; continue; }
        if (a == QLatin1String("--cmd") || a.startsWith(QLatin1String("--cmd="))) {
            if (!valueFor(i, QStringLiteral("--cmd"), &v)) return ParseOutcome::Error;
            o.command = v;
            continue;
        }
        if (a == QLatin1String("--cwd") || a.startsWith(QLatin1String("--cwd="))) {
            if (!valueFor(i, QStringLiteral("--cwd"), &v)) return ParseOutcome::Error;
            o.workingDirectory = v;
            continue;
        }
        if (a == QLatin1String("--font-size") || a.startsWith(QLatin1String("--font-size="))) {
            if (!valueFor(i, QStringLiteral("--font-size"), &v)) return ParseOutcome::Error;
            bool ok = false;
            const double pt = v.toDouble(&ok);
            if (!ok || !std::isfinite(pt)) {
                if (error) *error = QStringLiteral("--font-size expects a number");
                return ParseOutcome::Error;
            }
            o.fontSize = std::clamp(pt, TerminalItem::kMinFontSize, TerminalItem::kMaxFontSize);
            continue;
        }
        if (error) *error = QStringLiteral("unknown option: %1").arg(a);
        return ParseOutcome::Error;
    }
    if (out) *out = o;
    return ParseOutcome::Run;
}

void registerQmlTypes() {
    static bool done = false;
    if (done) return;
    done = true;
    qmlRegisterType<TerminalItem>("Aletheion.Console", 1, 0, "Terminal");
}

void installContext(QQmlEngine &engine, ThemePalette *theme, DeckController *deck, StatusProbe *status,
                    const ConsoleOptions &opts) {
    QVariantMap cfg;
    cfg.insert(QStringLiteral("command"), opts.command);
    cfg.insert(QStringLiteral("workingDirectory"), opts.workingDirectory);
    cfg.insert(QStringLiteral("fontSize"), opts.fontSize);
    cfg.insert(QStringLiteral("deckOpen"), opts.deckOpen);
    cfg.insert(QStringLiteral("autoStart"), opts.autoStart);
    cfg.insert(QStringLiteral("dryRun"), opts.dryRun);
    engine.rootContext()->setContextProperty(QStringLiteral("consoleConfig"), cfg);
    engine.rootContext()->setContextProperty(QStringLiteral("theme"), theme);
    engine.rootContext()->setContextProperty(QStringLiteral("deck"), deck);
    engine.rootContext()->setContextProperty(QStringLiteral("status"), status);
}

}  // namespace console
