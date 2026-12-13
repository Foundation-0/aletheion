#include "system_commands.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>

namespace console::cmd {

std::optional<int> clampPercent(const QVariant &value) {
    double v = 0.0;
    switch (value.typeId()) {
    case QMetaType::Int:
    case QMetaType::UInt:
    case QMetaType::LongLong:
    case QMetaType::ULongLong:
    case QMetaType::Short:
    case QMetaType::UShort:
        v = value.toDouble();
        break;
    case QMetaType::Double:
    case QMetaType::Float:
        v = value.toDouble();
        if (!std::isfinite(v)) return std::nullopt;
        break;
    case QMetaType::QString:
    case QMetaType::QByteArray: {
        static const QRegularExpression re(QStringLiteral("^\\s*(-?\\d{1,6}(?:\\.\\d{1,4})?)\\s*%?\\s*$"));
        const auto m = re.match(value.toString());
        if (!m.hasMatch()) return std::nullopt;
        bool ok = false;
        v = m.captured(1).toDouble(&ok);
        if (!ok) return std::nullopt;
        break;
    }
    default:
        return std::nullopt;
    }
    const long long r = std::llround(v);
    return static_cast<int>(std::clamp<long long>(r, kMinPercent, kMaxPercent));
}

QStringList allowedBacklights() { return {QStringLiteral("asus_screenpad"), QStringLiteral("intel_backlight")}; }

bool isAllowedBacklight(const QString &device) { return allowedBacklights().contains(device); }

Command brightnessSet(const QString &device, const QVariant &percent) {
    Command c;
    if (!isAllowedBacklight(device)) {
        c.error = QStringLiteral("backlight device not allowed");
        return c;
    }
    const auto pct = clampPercent(percent);
    if (!pct) {
        c.error = QStringLiteral("brightness must be a number");
        return c;
    }
    c.program = QStringLiteral("brightnessctl");
    c.args = {QStringLiteral("-q"), QStringLiteral("-d"), device, QStringLiteral("set"), QStringLiteral("%1%").arg(*pct)};
    c.valid = true;
    return c;
}

QStringList allowedDisplayVerbs() {
    return {QStringLiteral("pin-on"), QStringLiteral("pin-off"), QStringLiteral("wake-restore"), QStringLiteral("status")};
}

Command displayAction(const QString &verb) {
    Command c;
    if (!allowedDisplayVerbs().contains(verb)) {
        c.error = QStringLiteral("display verb not allowed");
        return c;
    }
    c.program = QStringLiteral("aletheion-display");
    c.args = {verb};
    c.valid = true;
    return c;
}

QStringList allowedVoiceVerbs() {
    return {QStringLiteral("start"), QStringLiteral("stop"), QStringLiteral("status"), QStringLiteral("history")};
}

Command voiceAction(const QString &verb) {
    Command c;
    if (!allowedVoiceVerbs().contains(verb)) {
        c.error = QStringLiteral("voice verb not allowed");
        return c;
    }
    c.program = QStringLiteral("superwhisper");
    if (verb == QLatin1String("history"))
        c.args = {QStringLiteral("history"), QStringLiteral("list"), QStringLiteral("--limit"), QStringLiteral("1")};
    else
        c.args = {verb};
    c.valid = true;
    return c;
}

bool isValidHyprAddress(const QString &address) {
    static const QRegularExpression re(QStringLiteral("^0x[0-9a-fA-F]{1,16}$"));
    return re.match(address).hasMatch();
}

bool isValidWorkspaceId(qint64 id) { return id >= 1 && id <= 9999; }

QString luaMoveWindow(const QString &address, qint64 workspace) {
    if (!isValidHyprAddress(address) || !isValidWorkspaceId(workspace)) return {};
    return QStringLiteral("hl.dispatch(hl.dsp.window.move({ workspace = \"%1\", follow = false, window = \"address:%2\" }))")
        .arg(workspace)
        .arg(address.toLower());
}

Command hyprEval(const QString &lua) {
    Command c;
    if (lua.trimmed().isEmpty()) {
        c.error = QStringLiteral("empty lua");
        return c;
    }
    c.program = QStringLiteral("hyprctl");
    c.args = {QStringLiteral("eval"), lua};
    c.valid = true;
    return c;
}

Command hyprQuery(const QString &what) {
    Command c;
    static const QStringList kAllowed = {QStringLiteral("monitors"), QStringLiteral("clients"), QStringLiteral("activewindow")};
    if (!kAllowed.contains(what)) {
        c.error = QStringLiteral("hypr query not allowed");
        return c;
    }
    c.program = QStringLiteral("hyprctl");
    c.args = {QStringLiteral("-j"), what};
    c.valid = true;
    return c;
}

static qint64 monitorWorkspace(const QJsonArray &monitors, const QString &name, qint64 *monitorIdOut = nullptr) {
    for (const auto &v : monitors) {
        const QJsonObject m = v.toObject();
        if (m.value(QStringLiteral("name")).toString() == name) {
            if (monitorIdOut) *monitorIdOut = m.value(QStringLiteral("id")).toInteger(-1);
            return m.value(QStringLiteral("activeWorkspace")).toObject().value(QStringLiteral("id")).toInteger(0);
        }
    }
    return 0;
}

WindowRef findWindow(const QJsonArray &clients, const QJsonArray &monitors, const QString &cls) {
    WindowRef w;
    for (const auto &v : clients) {
        const QJsonObject c = v.toObject();
        if (c.value(QStringLiteral("class")).toString() != cls) continue;
        w.address = c.value(QStringLiteral("address")).toString();
        w.workspace = c.value(QStringLiteral("workspace")).toObject().value(QStringLiteral("id")).toInteger(0);
        const qint64 monId = c.value(QStringLiteral("monitor")).toInteger(-1);
        for (const auto &mv : monitors) {
            const QJsonObject m = mv.toObject();
            if (m.value(QStringLiteral("id")).toInteger(-2) == monId) w.monitor = m.value(QStringLiteral("name")).toString();
        }
        w.found = isValidHyprAddress(w.address);
        if (w.found) return w;
    }
    return {};
}

LayoutPlan planLayout(const QString &modeIn, const QJsonArray &monitors, const QJsonArray &clients,
                      const QString &stageClass, const QString &consoleClass, const QString &topOutput,
                      const QString &padOutput) {
    LayoutPlan plan;
    const QString mode = modeIn.trimmed().toUpper();
    if (mode != QLatin1String("A") && mode != QLatin1String("B")) {
        plan.notes << QStringLiteral("unknown mode");
        return plan;
    }
    plan.mode = mode;
    const qint64 topWs = monitorWorkspace(monitors, topOutput);
    const qint64 padWs = monitorWorkspace(monitors, padOutput);
    if (!isValidWorkspaceId(topWs) || !isValidWorkspaceId(padWs)) {
        plan.notes << QStringLiteral("%1/%2 not both active").arg(topOutput, padOutput);
        return plan;
    }
    const WindowRef stage = findWindow(clients, monitors, stageClass);
    const WindowRef cons = findWindow(clients, monitors, consoleClass);
    const qint64 stageTarget = (mode == QLatin1String("A")) ? topWs : padWs;
    const qint64 consoleTarget = (mode == QLatin1String("A")) ? padWs : topWs;

    QStringList lines;
    if (stage.found && stage.workspace != stageTarget) lines << luaMoveWindow(stage.address, stageTarget);
    if (!stage.found) plan.notes << QStringLiteral("stage window not open");
    if (cons.found && cons.workspace != consoleTarget) lines << luaMoveWindow(cons.address, consoleTarget);
    lines.removeAll(QString());
    plan.lua = lines.join(QLatin1Char('\n'));
    plan.valid = true;
    return plan;
}

QString sanitizeVoiceText(const QString &text, int maxChars) {
    QString out;
    out.reserve(std::min<qsizetype>(text.size(), maxChars));
    bool lastSpace = false;
    for (const QChar ch : text) {
        const char16_t u = ch.unicode();
        const bool isNewline = (u == u'\n' || u == u'\r' || u == u'\t' || u == 0x2028 || u == 0x2029 || u == 0x85);
        if (isNewline) {
            if (!lastSpace && !out.isEmpty()) out.append(QLatin1Char(' '));
            lastSpace = true;
            continue;
        }
        if (u < 0x20 || u == 0x7f || (u >= 0x80 && u < 0xa0)) continue;  // C0, DEL, C1 (incl. CSI 0x9b)
        if (u == 0x200b || u == 0xfeff) continue;
        out.append(ch);
        lastSpace = (u == u' ');
        if (out.size() >= maxChars) break;
    }
    return out.trimmed();
}

QString extractTranscript(const QByteArray &output) {
    const QByteArray trimmed = output.trimmed();
    if (trimmed.isEmpty() || trimmed == "null") return {};
    QJsonParseError err {};
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed, &err);
    if (err.error != QJsonParseError::NoError) {
        // JSON string scalars aren't documents in Qt; try wrapping.
        const QJsonDocument wrapped = QJsonDocument::fromJson("[" + trimmed + "]", &err);
        if (err.error == QJsonParseError::NoError && wrapped.isArray()) {
            const QJsonValue v = wrapped.array().first();
            if (v.isString()) return v.toString();
            if (v.isNull()) return {};
        }
        return {};  // never inject unstructured output (errors, banners) into the PTY
    }
    static const char *kKeys[] = {"text", "result", "transcript", "transcription", "content", "output"};
    auto fromObject = [](const QJsonObject &o) -> QString {
        for (const char *k : kKeys) {
            const QJsonValue v = o.value(QLatin1String(k));
            if (v.isString() && !v.toString().trimmed().isEmpty()) return v.toString();
        }
        return {};
    };
    if (doc.isObject()) {
        const QJsonObject o = doc.object();
        const QString direct = fromObject(o);
        if (!direct.isEmpty()) return direct;
        const QJsonArray items = o.value(QStringLiteral("items")).toArray();
        if (!items.isEmpty()) return fromObject(items.first().toObject());
        const QJsonValue last = o.value(QStringLiteral("last"));
        if (last.isString()) return last.toString();
        return fromObject(last.toObject());
    }
    if (doc.isArray() && !doc.array().isEmpty()) return fromObject(doc.array().first().toObject());
    return {};
}

}  // namespace console::cmd
