// Shared app wiring so the binary and the QML test harness load Main.qml with
// exactly the same types, context objects and options.
#pragma once

#include <QString>
#include <QStringList>

#include <optional>

class QQmlEngine;

namespace console {

class ThemePalette;
class DeckController;
class StatusProbe;

struct ConsoleOptions {
    QString command;          // empty -> $SHELL -l
    QString workingDirectory; // empty -> $HOME
    double fontSize = 11.5;
    bool deckOpen = true;
    bool dryRun = false;
    bool autoStart = true;
};

enum class ParseOutcome { Run, Help, Version, Error };

ParseOutcome parseOptions(const QStringList &args, ConsoleOptions *out, QString *error);
QString usageText();

void registerQmlTypes();
void installContext(QQmlEngine &engine, ThemePalette *theme, DeckController *deck, StatusProbe *status,
                    const ConsoleOptions &opts);

}  // namespace console
