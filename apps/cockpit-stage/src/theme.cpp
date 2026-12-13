// Live Omarchy theme & Hyprland rounding watcher (direct AF_UNIX socket, zero hyprctl forks).
#include "theme.h"
#include "hypr_ipc.h"

#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <cmath>

Theme::Theme(const QString &directory, QObject *parent)
    : QObject(parent),
      m_directory(directory.isEmpty() ? QDir::homePath() + QStringLiteral("/.local/state/omarchy/current") : directory) {
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(80);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this] { m_debounce.start(); });
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, [this] { m_debounce.start(); });
    connect(&m_debounce, &QTimer::timeout, this, &Theme::reload);
    reload();
}

QString Theme::readTomlColor(const QString &path, const QString &key, const QString &fallback) {
    QFile file(path);
    if (file.open(QIODevice::ReadOnly)) {
        const QRegularExpression re(
            QStringLiteral(R"re(^\s*%1\s*=\s*["'](#[0-9a-fA-F]{6})["'])re").arg(QRegularExpression::escape(key)),
            QRegularExpression::MultilineOption);
        const auto m = re.match(QString::fromUtf8(file.readAll()));
        if (m.hasMatch()) return m.captured(1);
    }
    return fallback;
}

QString Theme::accentForeground() const {
    const QColor c(m_accent);
    auto lin = [](double v) { return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4); };
    const double lum = 0.2126 * lin(c.redF()) + 0.7152 * lin(c.greenF()) + 0.0722 * lin(c.blueF());
    return lum > 0.179 ? QStringLiteral("black") : QStringLiteral("white");
}

static QString deriveDarkTone(const QString &baseHex, int delta, const QString &fallback) {
    QColor c(baseHex);
    if (!c.isValid() || c.lightness() > 80) return fallback;
    return QColor(qBound(0, c.red() + delta, 255),
                  qBound(0, c.green() + delta, 255),
                  qBound(0, c.blue() + delta, 255)).name();
}

void Theme::reload() {
    const auto paths = m_watcher.files() + m_watcher.directories();
    if (!paths.isEmpty()) m_watcher.removePaths(paths);

    QString ancestor = m_directory;
    while (!QFileInfo::exists(ancestor) && ancestor != QStringLiteral("/"))
        ancestor = QFileInfo(ancestor).absolutePath();
    QStringList cands{ancestor, QFileInfo(ancestor).absolutePath(), m_directory,
                      m_directory + QStringLiteral("/theme"),
                      m_directory + QStringLiteral("/theme/colors.toml")};
    cands.removeDuplicates();
    for (const auto &p : cands) {
        if (QFileInfo::exists(p)) m_watcher.addPath(p);
    }

    const QString colorsPath = m_directory + QStringLiteral("/theme/colors.toml");
    const QString accent = readTomlColor(colorsPath, QStringLiteral("accent"), QStringLiteral("#FFD60A"));
    const QString rawBg = readTomlColor(colorsPath, QStringLiteral("background"), QStringLiteral("#0b0d12"));
    const QString bg = deriveDarkTone(rawBg, 0, QStringLiteral("#0b0d12"));
    const QString surf = deriveDarkTone(bg, 10, QStringLiteral("#131620"));
    const QString elev = deriveDarkTone(bg, 22, QStringLiteral("#1b2030"));
    const QString brd = deriveDarkTone(bg, 38, QStringLiteral("#2a3248"));
    const QString rawFg = readTomlColor(colorsPath, QStringLiteral("foreground"), QStringLiteral("#eef1f7"));
    const QColor fgC(rawFg);
    const QString fg = (fgC.isValid() && fgC.lightness() > 140) ? fgC.name() : QStringLiteral("#eef1f7");
    const QString muted = QColor(fg).darker(145).name();
    const int rad = cockpit::HyprIpc::inspectHardware().rounding;

    if (accent != m_accent || bg != m_background || surf != m_surface || elev != m_surfaceElevated ||
        fg != m_foreground || muted != m_muted || brd != m_border || rad != m_radius) {
        m_accent = accent;
        m_background = bg;
        m_surface = surf;
        m_surfaceElevated = elev;
        m_foreground = fg;
        m_muted = muted;
        m_border = brd;
        m_radius = rad;
        emit changed();
    }
}
