// Live Omarchy theme sync: foot.ini supplies the 16 ANSI colours + fg/bg,
// colors.toml supplies UI accents. Watched with QFileSystemWatcher (inotify),
// so `omarchy-theme-set` recolours the console instantly with zero polling.
#pragma once

#include <QColor>
#include <QHash>
#include <QObject>
#include <QString>
#include <QStringList>

#include <array>
#include <cstdint>

class QFileSystemWatcher;
class QTimer;

namespace console {

struct FootColors {
    bool valid = false;
    uint32_t foreground = 0xd7ecff;
    uint32_t background = 0x081527;
    uint32_t selectionFg = 0xeef7ff;
    uint32_t selectionBg = 0x123a5e;
    uint32_t cursorBg = 0xeef7ff;
    std::array<uint32_t, 16> ansi {
        0x081527, 0xff6b6b, 0x7dffcf, 0xffd27d, 0x6ea8ff, 0xc98bff, 0x69d2ff, 0xd7ecff,
        0x3c5a7d, 0xff9b9b, 0xa8ffe0, 0xffe3a8, 0x9cc2ff, 0xddb3ff, 0xa2e6ff, 0xeef7ff,
    };
};

FootColors parseFootIni(const QString &text);
QHash<QString, QColor> parseColorsToml(const QString &text);
bool parseHexRgb(QString s, uint32_t *out);

class ThemePalette : public QObject {
    Q_OBJECT
    Q_PROPERTY(QColor background READ background NOTIFY changed)
    Q_PROPERTY(QColor surface READ surface NOTIFY changed)
    Q_PROPERTY(QColor surfaceDeep READ surfaceDeep NOTIFY changed)
    Q_PROPERTY(QColor foreground READ foreground NOTIFY changed)
    Q_PROPERTY(QColor dimForeground READ dimForeground NOTIFY changed)
    Q_PROPERTY(QColor brightForeground READ brightForeground NOTIFY changed)
    Q_PROPERTY(QColor accent READ accent NOTIFY changed)
    Q_PROPERTY(QColor muted READ muted NOTIFY changed)
    Q_PROPERTY(QColor selection READ selection NOTIFY changed)
    Q_PROPERTY(QColor red READ red NOTIFY changed)
    Q_PROPERTY(QColor green READ green NOTIFY changed)
    Q_PROPERTY(QColor yellow READ yellow NOTIFY changed)
    Q_PROPERTY(QColor orange READ orange NOTIFY changed)
    Q_PROPERTY(QColor magenta READ magenta NOTIFY changed)
    Q_PROPERTY(QColor blue READ blue NOTIFY changed)
    Q_PROPERTY(QString themeName READ themeName NOTIFY changed)
    Q_PROPERTY(int generation READ generation NOTIFY changed)

public:
    explicit ThemePalette(const QString &themeDir = QString(), QObject *parent = nullptr);

    static QString defaultThemeDir();

    const FootColors &foot() const { return m_foot; }
    QColor background() const { return m_bg; }
    QColor surface() const { return m_surface; }
    QColor surfaceDeep() const { return m_surfaceDeep; }
    QColor foreground() const { return m_fg; }
    QColor dimForeground() const { return m_dimFg; }
    QColor brightForeground() const { return m_brightFg; }
    QColor accent() const { return m_accent; }
    QColor muted() const { return m_muted; }
    QColor selection() const { return m_selection; }
    QColor red() const { return m_red; }
    QColor green() const { return m_green; }
    QColor yellow() const { return m_yellow; }
    QColor orange() const { return m_orange; }
    QColor magenta() const { return m_magenta; }
    QColor blue() const { return m_blue; }
    QString themeName() const { return m_themeName; }
    int generation() const { return m_generation; }
    QString themeDir() const { return m_dir; }

public slots:
    void reload();

signals:
    void changed();

private:
    void rewatch();

    QString m_dir;
    QFileSystemWatcher *m_watcher = nullptr;
    QTimer *m_debounce = nullptr;
    FootColors m_foot;
    QColor m_bg, m_surface, m_surfaceDeep, m_fg, m_dimFg, m_brightFg, m_accent, m_muted, m_selection;
    QColor m_red, m_green, m_yellow, m_orange, m_magenta, m_blue;
    QString m_themeName;
    int m_generation = 0;
};

}  // namespace console
