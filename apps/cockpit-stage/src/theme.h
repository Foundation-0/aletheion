#pragma once

#include <QFileSystemWatcher>
#include <QObject>
#include <QTimer>

class Theme : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString accent READ accent NOTIFY changed)
    Q_PROPERTY(QString accentForeground READ accentForeground NOTIFY changed)
    Q_PROPERTY(QString background READ background NOTIFY changed)
    Q_PROPERTY(QString surface READ surface NOTIFY changed)
    Q_PROPERTY(QString surfaceElevated READ surfaceElevated NOTIFY changed)
    Q_PROPERTY(QString foreground READ foreground NOTIFY changed)
    Q_PROPERTY(QString muted READ muted NOTIFY changed)
    Q_PROPERTY(QString border READ border NOTIFY changed)
    Q_PROPERTY(int radius READ radius NOTIFY changed)

public:
    explicit Theme(const QString &currentDirectory = {}, QObject *parent = nullptr);

    QString accent() const { return m_accent; }
    QString accentForeground() const;
    QString background() const { return m_background; }
    QString surface() const { return m_surface; }
    QString surfaceElevated() const { return m_surfaceElevated; }
    QString foreground() const { return m_foreground; }
    QString muted() const { return m_muted; }
    QString border() const { return m_border; }
    int radius() const { return m_radius; }

    static QString readTomlColor(const QString &path, const QString &key, const QString &fallback);

signals:
    void changed();

private:
    void reload();

    QString m_directory;
    QString m_accent = QStringLiteral("#FFD60A");
    QString m_background = QStringLiteral("#0b0d12");
    QString m_surface = QStringLiteral("#131620");
    QString m_surfaceElevated = QStringLiteral("#1b2030");
    QString m_foreground = QStringLiteral("#eef1f7");
    QString m_muted = QStringLiteral("#95a0b8");
    QString m_border = QStringLiteral("#2a3248");
    int m_radius = 0;
    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
};
