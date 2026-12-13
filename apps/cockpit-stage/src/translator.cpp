#include "translator.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

Translator::Translator(const QString &languageFile, const QString &catalogDirectory, QObject *parent)
    : QTranslator(parent),
      m_languageFile(languageFile.isEmpty() ? QDir::homePath() + QStringLiteral("/.config/omarchy/language") : languageFile),
      m_catalogDirectory(catalogDirectory) {
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(80);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this] { m_debounce.start(); });
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, [this] { m_debounce.start(); });
    connect(&m_debounce, &QTimer::timeout, this, &Translator::reload);
    reload();
}

QString Translator::readLanguage(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return QStringLiteral("en");
    const QString code = QString::fromUtf8(f.readLine()).trimmed();
    static const QRegularExpression valid(QStringLiteral("^[a-z]{2,3}(-[A-Za-z]{2})?$"));
    return valid.match(code).hasMatch() ? code : QStringLiteral("en");
}

QString Translator::translate(const char *, const char *sourceText, const char *, int n) const {
    const QJsonValue val = m_strings.value(QString::fromUtf8(sourceText));
    if (val.isString()) return val.toString();
    if (val.isObject()) {
        const auto obj = val.toObject();
        const QString key = (n == 1) ? QStringLiteral("one") : QStringLiteral("other");
        return obj.value(key).toString(obj.value(QStringLiteral("other")).toString());
    }
    return {};
}

void Translator::reload() {
    const auto paths = m_watcher.files() + m_watcher.directories();
    if (!paths.isEmpty()) m_watcher.removePaths(paths);
    const QString dir = QFileInfo(m_languageFile).absolutePath();
    if (QFileInfo::exists(dir)) m_watcher.addPath(dir);
    if (QFileInfo::exists(m_languageFile)) m_watcher.addPath(m_languageFile);

    const QString lang = readLanguage(m_languageFile);
    if (lang == m_language) return;

    QHash<QString, QJsonValue> strings;
    QStringList codes{QStringLiteral("en"), lang.section('-', 0, 0), lang};
    codes.removeDuplicates();
    for (const auto &code : codes) {
        QFile cat(m_catalogDirectory + QStringLiteral("/") + code + QStringLiteral(".json"));
        if (!cat.open(QIODevice::ReadOnly)) continue;
        const auto obj = QJsonDocument::fromJson(cat.readAll()).object();
        for (auto it = obj.begin(); it != obj.end(); ++it) {
            if ((it.value().isString() && !it.value().toString().isEmpty()) || it.value().isObject())
                strings.insert(it.key(), it.value());
        }
    }
    m_language = lang;
    m_strings = strings;
    QLocale loc(lang);
    QLocale::setDefault(loc);
    QGuiApplication::setLayoutDirection(loc.textDirection());
    emit changed();
}
