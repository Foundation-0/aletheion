// aletheion-console — native Wayland libvterm terminal + touch command deck for
// the ASUS ZenBook Pro Duo ScreenPad Plus (DP-3), paired with cockpit-stage on eDP-1.
// Zero Electron, zero browser, zero WebSocket.

#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QSurfaceFormat>

#include <cstdio>

#include "app_setup.h"
#include "deck_controller.h"
#include "status_probe.h"
#include "theme_palette.h"

int main(int argc, char *argv[]) {
    QStringList rawArgs;
    for (int i = 1; i < argc; ++i) rawArgs << QString::fromLocal8Bit(argv[i]);

    console::ConsoleOptions opts;
    QString err;
    switch (console::parseOptions(rawArgs, &opts, &err)) {
    case console::ParseOutcome::Help:
        std::fputs(console::usageText().toLocal8Bit().constData(), stdout);
        return 0;
    case console::ParseOutcome::Version:
        std::puts("aletheion-console 1.0.0");
        return 0;
    case console::ParseOutcome::Error:
        std::fprintf(stderr, "aletheion-console: %s\n\n%s", err.toLocal8Bit().constData(), console::usageText().toLocal8Bit().constData());
        return 2;
    case console::ParseOutcome::Run:
        break;
    }

    // Alpha-capable surface so the matte obsidian 0.98 background composites over the wallpaper.
    QSurfaceFormat fmt = QSurfaceFormat::defaultFormat();
    fmt.setAlphaBufferSize(8);
    fmt.setSwapInterval(1);
    QSurfaceFormat::setDefaultFormat(fmt);

    QGuiApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("aletheion-console"));
    app.setApplicationVersion(QStringLiteral("1.0.0"));
    app.setDesktopFileName(QStringLiteral("aletheion-console"));  // Wayland app_id / Hyprland class

    console::ThemePalette theme;
    console::DeckController deck;
    if (opts.dryRun) deck.setDryRun(true);
    console::StatusProbe status;

    console::registerQmlTypes();
    QQmlApplicationEngine engine;
    console::installContext(engine, &theme, &deck, &status, opts);
    QObject::connect(&app, &QGuiApplication::aboutToQuit, &deck, &console::DeckController::flushPending);
    engine.load(QUrl(QStringLiteral("qrc:/Main.qml")));
    if (engine.rootObjects().isEmpty()) return 1;
    return app.exec();
}
