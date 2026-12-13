#include "theme_palette.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QRegularExpression>
#include <QTimer>

namespace console {

namespace {

QString readSmall(const QString &path, qint64 cap = 256 * 1024) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QString::fromUtf8(f.read(cap));
}

QColor rgbColor(uint32_t v) { return QColor::fromRgb((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF); }

}  // namespace

bool parseHexRgb(QString s, uint32_t *out) {
    s = s.trimmed();
    if (s.startsWith(QLatin1Char('"')) && s.endsWith(QLatin1Char('"')) && s.size() >= 2) s = s.mid(1, s.size() - 2);
    if (s.startsWith(QLatin1Char('#'))) s.remove(0, 1);
    if (s.size() != 6) return false;
    bool ok = false;
    const uint v = s.toUInt(&ok, 16);
    if (!ok) return false;
    if (out) *out = v & 0xFFFFFF;
    return true;
}

FootColors parseFootIni(const QString &text) {
    FootColors fc;
    QString section;
    bool sawColor = false;
    bool sawDarkSection = false;
    for (QString line : text.split(QLatin1Char('\n'))) {
        line = line.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')) || line.startsWith(QLatin1Char(';'))) continue;
        if (line.startsWith(QLatin1Char('['))) {
            section = line.mid(1, line.indexOf(QLatin1Char(']')) - 1).trimmed();
            if (section == QLatin1String("colors-dark")) sawDarkSection = true;
            continue;
        }
        // Prefer [colors-dark]; fall back to legacy [colors] when no dark section exists.
        if (section != QLatin1String("colors-dark") && !(section == QLatin1String("colors") && !sawDarkSection)) continue;
        const int eq = line.indexOf(QLatin1Char('='));
        if (eq <= 0) continue;
        const QString key = line.left(eq).trimmed();
        const QString val = line.mid(eq + 1).trimmed();
        uint32_t v = 0;
        if (key == QLatin1String("cursor")) {
            const QStringList parts = val.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
            if (parts.size() == 2 && parseHexRgb(parts[1], &v)) fc.cursorBg = v;
            continue;
        }
        if (!parseHexRgb(val, &v)) continue;
        sawColor = true;
        if (key == QLatin1String("foreground")) fc.foreground = v;
        else if (key == QLatin1String("background")) fc.background = v;
        else if (key == QLatin1String("selection-foreground")) fc.selectionFg = v;
        else if (key == QLatin1String("selection-background")) fc.selectionBg = v;
        else if (key.startsWith(QLatin1String("regular")) || key.startsWith(QLatin1String("bright"))) {
            const bool bright = key.startsWith(QLatin1String("bright"));
            bool ok = false;
            const int idx = key.mid(bright ? 6 : 7).toInt(&ok);
            if (ok && idx >= 0 && idx < 8) fc.ansi[static_cast<size_t>(idx + (bright ? 8 : 0))] = v;
        }
    }
    fc.valid = sawColor;
    return fc;
}

QHash<QString, QColor> parseColorsToml(const QString &text) {
    QHash<QString, QColor> out;
    static const QRegularExpression re(QStringLiteral("^\\s*([A-Za-z0-9_]+)\\s*=\\s*\"(#[0-9A-Fa-f]{6})\"\\s*(?:#.*)?$"));
    for (const QString &line : text.split(QLatin1Char('\n'))) {
        const auto m = re.match(line);
        if (m.hasMatch()) out.insert(m.captured(1), QColor(m.captured(2)));
    }
    return out;
}

QString ThemePalette::defaultThemeDir() {
    const QByteArray override = qgetenv("ALETHEION_CONSOLE_THEME_DIR");
    if (!override.isEmpty()) return QString::fromLocal8Bit(override);
    QString state = QString::fromLocal8Bit(qgetenv("XDG_STATE_HOME"));
    if (state.isEmpty()) state = QDir::homePath() + QStringLiteral("/.local/state");
    return state + QStringLiteral("/omarchy/current/theme");
}

ThemePalette::ThemePalette(const QString &themeDir, QObject *parent)
    : QObject(parent), m_dir(themeDir.isEmpty() ? defaultThemeDir() : themeDir) {
    m_watcher = new QFileSystemWatcher(this);
    m_debounce = new QTimer(this);
    m_debounce->setSingleShot(true);
    m_debounce->setInterval(120);  // theme switches rewrite several files; settle first
    connect(m_debounce, &QTimer::timeout, this, &ThemePalette::reload);
    connect(m_watcher, &QFileSystemWatcher::fileChanged, m_debounce, qOverload<>(&QTimer::start));
    connect(m_watcher, &QFileSystemWatcher::directoryChanged, m_debounce, qOverload<>(&QTimer::start));
    reload();
}

void ThemePalette::rewatch() {
    if (!m_watcher->files().isEmpty()) m_watcher->removePaths(m_watcher->files());
    if (!m_watcher->directories().isEmpty()) m_watcher->removePaths(m_watcher->directories());
    QStringList paths;
    const QFileInfo dirInfo(m_dir);
    for (const QString &p : {m_dir + QStringLiteral("/foot.ini"), m_dir + QStringLiteral("/colors.toml"),
                             dirInfo.absolutePath() + QStringLiteral("/theme.generation"),
                             dirInfo.absolutePath() + QStringLiteral("/theme.name")}) {
        if (QFileInfo::exists(p)) paths << p;
    }
    if (QFileInfo(m_dir).isDir()) paths << m_dir;
    if (QFileInfo(dirInfo.absolutePath()).isDir()) paths << dirInfo.absolutePath();
    if (!paths.isEmpty()) m_watcher->addPaths(paths);
}

void ThemePalette::reload() {
    const FootColors foot = parseFootIni(readSmall(m_dir + QStringLiteral("/foot.ini")));
    m_foot = foot.valid ? foot : FootColors {};
    const auto toml = parseColorsToml(readSmall(m_dir + QStringLiteral("/colors.toml")));
    auto pick = [&](const char *key, uint32_t fallback) {
        const QColor c = toml.value(QString::fromLatin1(key));
        return c.isValid() ? c : rgbColor(fallback);
    };

    const auto &a = m_foot.ansi;
    m_bg = rgbColor(m_foot.background);
    m_fg = rgbColor(m_foot.foreground);
    m_surface = pick("lighter_background", 0x0f2240);
    m_surfaceDeep = pick("darker_background", 0x020710);
    m_dimFg = pick("dark_foreground", 0x5b7fa6);
    m_brightFg = pick("bright_foreground", m_foot.ansi[15]);
    m_accent = pick("accent", a[6]);
    m_muted = pick("muted", a[8]);
    m_selection = rgbColor(m_foot.selectionBg);
    m_red = pick("red", a[1]);
    m_green = pick("green", a[2]);
    m_yellow = pick("yellow", a[3]);
    m_orange = pick("orange", 0xffb36b);
    m_magenta = pick("magenta", a[5]);
    m_blue = pick("blue", a[4]);
    m_themeName = readSmall(QFileInfo(m_dir).absolutePath() + QStringLiteral("/theme.name"), 256).trimmed();
    if (m_themeName.isEmpty()) m_themeName = QStringLiteral("default");
    ++m_generation;
    rewatch();
    emit changed();
}

}  // namespace console
