#include "hypr_ipc.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>

#include <cerrno>
#include <cstring>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

namespace cockpit {

QString HyprIpc::discoverSocketPath() {
    QString runtimeDir = qEnvironmentVariable("XDG_RUNTIME_DIR");
    if (runtimeDir.isEmpty())
        runtimeDir = QStringLiteral("/run/user/%1").arg(static_cast<qulonglong>(::getuid()));

    const QString sig = qEnvironmentVariable("HYPRLAND_INSTANCE_SIGNATURE");
    if (!sig.isEmpty()) {
        const QString direct = runtimeDir + QStringLiteral("/hypr/") + sig + QStringLiteral("/.socket.sock");
        if (QFileInfo::exists(direct))
            return direct;
    }

    QDir hyprDir(runtimeDir + QStringLiteral("/hypr"));
    if (!hyprDir.exists())
        return {};

    const auto entries = hyprDir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Time);
    for (const auto &info : entries) {
        const QString sock = info.absoluteFilePath() + QStringLiteral("/.socket.sock");
        if (QFileInfo::exists(sock))
            return sock;
    }
    return {};
}

bool HyprIpc::queryRaw(const QString &socketPath, const QByteArray &command, QByteArray *replyOut,
                       QString *errorOut, int timeoutMs) {
    if (socketPath.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Hyprland UNIX socket not found");
        return false;
    }
    const QByteArray pathBytes = socketPath.toUtf8();
    if (static_cast<size_t>(pathBytes.size()) >= sizeof(sockaddr_un::sun_path)) {
        if (errorOut) *errorOut = QStringLiteral("Hyprland socket path exceeds sun_path");
        return false;
    }

    int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        if (errorOut) *errorOut = QStringLiteral("socket() failed: %1").arg(QString::fromLocal8Bit(std::strerror(errno)));
        return false;
    }

    struct timeval tv {};
    tv.tv_sec = timeoutMs / 1000;
    tv.tv_usec = (timeoutMs % 1000) * 1000;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    struct sockaddr_un addr {};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, pathBytes.constData(), static_cast<size_t>(pathBytes.size()) + 1);

    if (::connect(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0) {
        if (errorOut) *errorOut = QStringLiteral("connect(%1) failed: %2").arg(socketPath, QString::fromLocal8Bit(std::strerror(errno)));
        ::close(fd);
        return false;
    }

    const char *ptr = command.constData();
    ssize_t rem = command.size();
    while (rem > 0) {
        ssize_t sent = ::send(fd, ptr, static_cast<size_t>(rem), MSG_NOSIGNAL);
        if (sent <= 0) {
            if (errorOut) *errorOut = QStringLiteral("send() failed");
            ::close(fd);
            return false;
        }
        ptr += sent;
        rem -= sent;
    }

    QByteArray reply;
    char buf[16384];
    while (true) {
        ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        reply.append(buf, static_cast<int>(n));
        if (reply.size() > 2 * 1024 * 1024) break;
    }
    ::close(fd);
    if (replyOut) *replyOut = reply;
    return true;
}

DetectedDualScreen HyprIpc::inspectHardware(const QString &socketPath) {
    DetectedDualScreen hw;
    hw.hyprSocketPath = socketPath.isEmpty() ? discoverSocketPath() : socketPath;
    if (hw.hyprSocketPath.isEmpty())
        return hw;

    QByteArray rawMons;
    if (queryRaw(hw.hyprSocketPath, QByteArrayLiteral("j/monitors all"), &rawMons)) {
        const auto doc = QJsonDocument::fromJson(rawMons);
        if (doc.isArray()) {
            for (const auto &v : doc.array()) {
                const auto o = v.toObject();
                const QString name = o.value(QStringLiteral("name")).toString();
                const QString desc = o.value(QStringLiteral("description")).toString();
                const int w = o.value(QStringLiteral("width")).toInt();
                const int h = o.value(QStringLiteral("height")).toInt();
                const bool disabled = o.value(QStringLiteral("disabled")).toBool(false);
                if (name.startsWith(QStringLiteral("eDP"))) {
                    hw.primaryOutput = name;
                    hw.primaryDesc = desc;
                    hw.primaryWidth = w > 0 ? w : 3840;
                    hw.primaryHeight = h > 0 ? h : 2160;
                    hw.primaryActive = !disabled;
                } else if (h == 1100 || h == 550 || desc.contains(QStringLiteral("0x085F"), Qt::CaseInsensitive) ||
                           name == QStringLiteral("DP-3")) {
                    hw.padOutput = name;
                    hw.padDesc = desc;
                    hw.padWidth = w > 0 ? w : 3840;
                    hw.padHeight = h > 0 ? h : 1100;
                    hw.padActive = !disabled;
                }
            }
        }
    }

    QByteArray rawDevs;
    if (queryRaw(hw.hyprSocketPath, QByteArrayLiteral("j/devices"), &rawDevs)) {
        const auto doc = QJsonDocument::fromJson(rawDevs);
        if (doc.isObject()) {
            const auto obj = doc.object();
            for (const auto &t : obj.value(QStringLiteral("touch")).toArray()) {
                const QString nm = t.toObject().value(QStringLiteral("name")).toString();
                if (!nm.isEmpty()) hw.touchDevices.append(nm);
            }
            for (const auto &s : obj.value(QStringLiteral("tablets")).toArray()) {
                const QString nm = s.toObject().value(QStringLiteral("name")).toString();
                if (!nm.isEmpty()) hw.stylusDevices.append(nm);
            }
        }
    }

    QByteArray rawRound;
    if (queryRaw(hw.hyprSocketPath, QByteArrayLiteral("j/getoption decoration:rounding"), &rawRound)) {
        const auto doc = QJsonDocument::fromJson(rawRound);
        if (doc.isObject()) {
            const int r = doc.object().value(QStringLiteral("int")).toInt(0);
            if (r >= 0 && r <= 32) hw.rounding = r;
        }
    }

    return hw;
}

QString HyprIpc::luaFocusWindow(const QString &address) {
    return QStringLiteral("hl.dispatch(hl.dsp.focus({ window = 'address:%1' }))").arg(address);
}

QString HyprIpc::luaMoveActiveToWorkspace(const QString &workspace) {
    return QStringLiteral("hl.dispatch(hl.dsp.window.move({ workspace = '%1', follow = false }))").arg(workspace);
}

QList<HyprClient> HyprIpc::queryClients(const QString &socketPath) {
    QList<HyprClient> out;
    QByteArray raw;
    if (!queryRaw(socketPath, QByteArrayLiteral("j/clients"), &raw)) return out;
    const auto doc = QJsonDocument::fromJson(raw);
    if (!doc.isArray()) return out;
    for (const auto &v : doc.array()) {
        const auto o = v.toObject();
        HyprClient c;
        c.address = o.value(QStringLiteral("address")).toString();
        c.cls = o.value(QStringLiteral("class")).toString();
        c.title = o.value(QStringLiteral("title")).toString();
        c.workspace = o.value(QStringLiteral("workspace")).toObject().value(QStringLiteral("id")).toInt();
        c.monitor = o.value(QStringLiteral("monitor")).toInt(-1);
        c.focusHistoryId = o.value(QStringLiteral("focusHistoryID")).toInt(1 << 20);
        c.pid = static_cast<qint64>(o.value(QStringLiteral("pid")).toDouble());
        static const QRegularExpression addrRe(QStringLiteral("^0x[0-9a-fA-F]+$"));
        if (addrRe.match(c.address).hasMatch()) out.append(c);  // only well-formed addresses reach Lua
    }
    return out;
}

bool HyprIpc::probeLuaDispatch(const QString &socketPath) {
    QByteArray reply;
    if (!queryRaw(socketPath, QByteArrayLiteral("eval local _ = hl.dsp.window.move"), &reply)) return false;
    return reply.trimmed() == "ok";
}

QList<PilotStep> HyprIpc::buildWindowPilot(const QString &mode, const QString &stageAddress,
                                           const QString &terminalAddress, int primaryWs, int padWs) {
    const QString m = mode.trimmed().toUpper();
    int stageWs = primaryWs, termWs = padWs;             // Mode A: stage-top, CLI on the ScreenPad
    if (m == QStringLiteral("B") || m == QStringLiteral("MODE_B")) { stageWs = padWs; termWs = primaryWs; }
    else if (m == QStringLiteral("SIDE") || m == QStringLiteral("SIDE-BY-SIDE")) { stageWs = primaryWs; termWs = primaryWs; }

    auto focus = [](const QString &addr) {
        PilotStep s;
        s.kind = QStringLiteral("focus");
        s.address = addr;
        s.lua = luaFocusWindow(addr);
        s.legacy = QStringLiteral("dispatch focuswindow address:%1").arg(addr);
        return s;
    };
    auto move = [](const QString &addr, int ws) {
        PilotStep s;
        s.kind = QStringLiteral("move");
        s.address = addr;
        s.workspace = QString::number(ws);
        s.lua = luaMoveActiveToWorkspace(s.workspace);
        s.legacy = QStringLiteral("dispatch movetoworkspacesilent %1,address:%2").arg(ws).arg(addr);
        return s;
    };

    QList<PilotStep> steps;
    // Move whichever window vacates the primary workspace first so the swap never stacks both there.
    const bool stageFirst = (m != QStringLiteral("B") && m != QStringLiteral("MODE_B"));
    if (stageFirst) {
        if (!stageAddress.isEmpty()) steps << focus(stageAddress) << move(stageAddress, stageWs);
        if (!terminalAddress.isEmpty()) steps << focus(terminalAddress) << move(terminalAddress, termWs);
    } else {
        if (!terminalAddress.isEmpty()) steps << focus(terminalAddress) << move(terminalAddress, termWs);
        if (!stageAddress.isEmpty()) steps << focus(stageAddress) << move(stageAddress, stageWs);
    }
    if (!terminalAddress.isEmpty()) steps << focus(terminalAddress);  // CLI conversation keeps focus
    return steps;
}

QStringList HyprIpc::buildModeCommands(const DetectedDualScreen &hw, const QString &mode,
                                       const QString &stageAppClass) {
    const QString m = mode.trimmed().toUpper();
    QStringList cmds;
    // Always preserve primary OLED native EDID (3840x2160@60 scale 2 -> 1920x1080 logical) — never disable eDP-1!
    const QString edpOn = QStringLiteral("keyword monitor %1,3840x2160@60,0x0,2").arg(hw.primaryOutput);
    const QString padOn = QStringLiteral("keyword monitor %1,3840x1100@60,0x1080,2").arg(hw.padOutput);
    const QString padOff = QStringLiteral("keyword monitor %1,disable").arg(hw.padOutput);

    if (m == QStringLiteral("A") || m == QStringLiteral("MODE_A")) {
        // Mode A: Stage-Top (eDP-1 ws 1) + Command-Pad (DP-3 ws 19)
        cmds << edpOn
             << padOn
             << QStringLiteral("dispatch moveworkspacetomonitor 1 %1").arg(hw.primaryOutput)
             << QStringLiteral("dispatch moveworkspacetomonitor 19 %1").arg(hw.padOutput)
             << QStringLiteral("dispatch movetoworkspacesilent 1,class:^(%1)$").arg(stageAppClass)
             << QStringLiteral("dispatch movetoworkspacesilent 19,class:^(aletheia-deck)$");
    } else if (m == QStringLiteral("B") || m == QStringLiteral("MODE_B")) {
        // Mode B: Work-Top (eDP-1 ws 1 unobstructed terminal/Lean) + Compact Touch Stage (DP-3 ws 19)
        cmds << edpOn
             << padOn
             << QStringLiteral("dispatch moveworkspacetomonitor 1 %1").arg(hw.primaryOutput)
             << QStringLiteral("dispatch moveworkspacetomonitor 19 %1").arg(hw.padOutput)
             << QStringLiteral("dispatch movetoworkspacesilent 19,class:^(%1)$").arg(stageAppClass);
    } else {
        // Single OLED mode (thermal/battery safe, honoring aletheion-therm-display-guard)
        cmds << edpOn
             << padOff
             << QStringLiteral("dispatch movetoworkspacesilent 1,class:^(%1)$").arg(stageAppClass);
    }
    return cmds;
}

static void updateAletheionManualOverride(const QString &overrideValue, const QString &lastMode,
                                          const QString &stateFileOverride) {
    QString statePath = stateFileOverride;
    if (statePath.isEmpty()) {
        QString xdg = qEnvironmentVariable("XDG_STATE_HOME");
        if (xdg.isEmpty()) xdg = QDir::homePath() + QStringLiteral("/.local/state");
        statePath = xdg + QStringLiteral("/aletheion/display_guard.json");
    }
    QFileInfo fi(statePath);
    if (fi.isSymLink()) return;
    QDir().mkpath(fi.absolutePath());

    QJsonObject obj;
    QFile in(statePath);
    if (in.open(QIODevice::ReadOnly)) {
        const auto doc = QJsonDocument::fromJson(in.read(65536));
        if (doc.isObject()) obj = doc.object();
        in.close();
    }
    obj.insert(QStringLiteral("schema"), QStringLiteral("aletheion-display-guard-state/v1"));
    obj.insert(QStringLiteral("manual_override"), overrideValue);
    obj.insert(QStringLiteral("last_mode"), lastMode);
    obj.insert(QStringLiteral("updated_utc"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate));

    QSaveFile out(statePath);
    if (out.open(QIODevice::WriteOnly)) {
        out.write(QJsonDocument(obj).toJson(QJsonDocument::Indented));
        out.commit();
    }
}

namespace {

int envInt(const char *name, int fallback) {
    bool ok = false;
    const int v = qEnvironmentVariableIntValue(name, &ok);
    return ok && v > 0 ? v : fallback;
}

const HyprClient *pickStage(const QList<HyprClient> &clients) {
    const HyprClient *best = nullptr;
    for (const auto &c : clients) {
        if (c.cls != QStringLiteral("cockpit-stage")) continue;
        if (c.pid == static_cast<qint64>(::getpid())) return &c;  // this very process wins
        if (!best || c.focusHistoryId < best->focusHistoryId) best = &c;
    }
    return best;
}

const HyprClient *pickTerminal(const QList<HyprClient> &clients, int primaryWs, int padWs) {
    QSet<QString> classes = {QStringLiteral("foot"), QStringLiteral("footclient"), QStringLiteral("org.codeberg.dnkl.foot")};
    const QString envCls = qEnvironmentVariable("COCKPIT_TERMINAL_CLASS").trimmed();
    if (!envCls.isEmpty()) classes = {envCls};
    const HyprClient *best = nullptr;
    auto rank = [&](const HyprClient &c) {
        // prefer the CLI that already lives on a cockpit workspace, then the most recently focused
        const int wsRank = (c.workspace == padWs || c.workspace == primaryWs) ? 0 : 1;
        return wsRank * (1 << 21) + std::min(c.focusHistoryId, (1 << 21) - 1);
    };
    for (const auto &c : clients) {
        if (!classes.contains(c.cls)) continue;
        if (!best || rank(c) < rank(*best)) best = &c;
    }
    return best;
}

}  // namespace

QJsonObject HyprIpc::applyMode(const QString &mode, bool dryRun,
                               const QString &socketPath,
                               const QString &stateFileOverride) {
    const DetectedDualScreen hw = inspectHardware(socketPath);
    const QString requested = mode.trimmed().toUpper();
    const int primaryWs = envInt("COCKPIT_PRIMARY_WS", kPrimaryWorkspace);
    const int padWs = envInt("COCKPIT_PAD_WS", kPadWorkspace);

    QJsonObject report;
    report.insert(QStringLiteral("dry_run"), dryRun);
    report.insert(QStringLiteral("requested_mode"), requested);
    report.insert(QStringLiteral("primary_output"), hw.primaryOutput);
    report.insert(QStringLiteral("pad_output"), hw.padOutput);
    report.insert(QStringLiteral("primary_workspace"), primaryWs);
    report.insert(QStringLiteral("pad_workspace"), padWs);
    report.insert(QStringLiteral("hypr_socket"), hw.hyprSocketPath);
    report.insert(QStringLiteral("config_hypr_mutated"), false);

    QJsonArray results;
    bool allOk = true;

    if (requested == QStringLiteral("SINGLE")) {
        // Monitor-layout path (legacy keyword commands), kept for the thermal single-OLED guard.
        for (const QString &cmd : buildModeCommands(hw, requested)) {
            QJsonObject item;
            item.insert(QStringLiteral("cmd"), cmd);
            item.insert(QStringLiteral("via"), QStringLiteral("legacy"));
            if (dryRun) {
                item.insert(QStringLiteral("dry_run"), true);
                item.insert(QStringLiteral("ok"), true);
            } else {
                QByteArray reply;
                QString err;
                const bool sent = queryRaw(hw.hyprSocketPath, cmd.toUtf8(), &reply, &err);
                const bool ok = sent && !reply.trimmed().startsWith("error") && !reply.trimmed().startsWith("unknown");
                item.insert(QStringLiteral("ok"), ok);
                item.insert(QStringLiteral("reply"), QString::fromUtf8(reply).trimmed().left(240));
                if (!err.isEmpty()) item.insert(QStringLiteral("error"), err);
                allOk = allOk && ok;
            }
            results.append(item);
        }
        report.insert(QStringLiteral("mode"), QStringLiteral("SINGLE"));
        report.insert(QStringLiteral("api"), QStringLiteral("legacy"));
        report.insert(QStringLiteral("commands"), results);
        report.insert(QStringLiteral("ok"), allOk);
        if (!dryRun && allOk) updateAletheionManualOverride(QStringLiteral("pin-off"), QStringLiteral("single"), stateFileOverride);
        return report;
    }

    const QList<HyprClient> clients = hw.hyprSocketPath.isEmpty() ? QList<HyprClient>{} : queryClients(hw.hyprSocketPath);
    const HyprClient *stage = pickStage(clients);
    const HyprClient *term = pickTerminal(clients, primaryWs, padWs);

    // Live Flip resolves against where the stage window actually is right now.
    QString resolved = requested;
    if (resolved == QStringLiteral("MODE_A")) resolved = QStringLiteral("A");
    if (resolved == QStringLiteral("MODE_B")) resolved = QStringLiteral("B");
    if (resolved == QStringLiteral("SIDE-BY-SIDE")) resolved = QStringLiteral("SIDE");
    if (resolved == QStringLiteral("FLIP")) {
        const bool stageOnTop = stage && stage->workspace == primaryWs && (!term || term->workspace != primaryWs);
        resolved = stageOnTop ? QStringLiteral("B") : QStringLiteral("A");
    }
    if (resolved != QStringLiteral("B") && resolved != QStringLiteral("SIDE")) resolved = QStringLiteral("A");
    report.insert(QStringLiteral("mode"), resolved);

    auto describe = [](const HyprClient *c) {
        QJsonObject o;
        o.insert(QStringLiteral("found"), c != nullptr);
        if (c) {
            o.insert(QStringLiteral("address"), c->address);
            o.insert(QStringLiteral("class"), c->cls);
            o.insert(QStringLiteral("workspace"), c->workspace);
        }
        return o;
    };
    report.insert(QStringLiteral("stage_window"), describe(stage));
    report.insert(QStringLiteral("terminal_window"), describe(term));

    // Previews still show the full plan even when a window is not mapped yet.
    const QString stageAddr = stage ? stage->address : (dryRun ? QStringLiteral("<cockpit-stage>") : QString());
    const QString termAddr = term ? term->address : (dryRun ? QStringLiteral("<foot>") : QString());
    QList<PilotStep> steps = buildWindowPilot(resolved, stageAddr, termAddr, primaryWs, padWs);

    if (!dryRun) {
        // Idempotence: drop moves for windows already in place (and the focus that only served them).
        auto currentWs = [&](const QString &addr) {
            if (stage && stage->address == addr) return stage->workspace;
            if (term && term->address == addr) return term->workspace;
            return -1;
        };
        QList<PilotStep> filtered;
        for (int i = 0; i < steps.size(); ++i) {
            const PilotStep &st = steps[i];
            if (st.kind == QStringLiteral("focus") && i + 1 < steps.size() && steps[i + 1].kind == QStringLiteral("move") &&
                currentWs(steps[i + 1].address) == steps[i + 1].workspace.toInt()) {
                ++i;  // skip focus + redundant move
                continue;
            }
            filtered.append(st);
        }
        steps = filtered;
    }

    const bool lua = !dryRun && !hw.hyprSocketPath.isEmpty() && probeLuaDispatch(hw.hyprSocketPath);
    report.insert(QStringLiteral("api"), dryRun ? QStringLiteral("lua (planned)") : (lua ? QStringLiteral("lua") : QStringLiteral("legacy")));

    QStringList notes;
    if (!stage) notes << QStringLiteral("cockpit-stage window not mapped");
    if (!term) notes << QStringLiteral("terminal (foot) window not found");

    for (const PilotStep &st : steps) {
        QJsonObject item;
        item.insert(QStringLiteral("step"), st.kind);
        item.insert(QStringLiteral("cmd"), QStringLiteral("eval ") + st.lua);
        item.insert(QStringLiteral("legacy"), st.legacy);
        if (dryRun) {
            item.insert(QStringLiteral("dry_run"), true);
            item.insert(QStringLiteral("ok"), true);
            results.append(item);
            continue;
        }
        QByteArray reply;
        QString err;
        bool ok = false;
        QString via = QStringLiteral("lua");
        if (lua) {
            ok = queryRaw(hw.hyprSocketPath, (QStringLiteral("eval ") + st.lua).toUtf8(), &reply, &err) &&
                 reply.trimmed() == "ok";
        }
        if (!ok) {  // graceful per-step fallback to the pre-Lua dispatcher
            QByteArray legacyReply;
            QString legacyErr;
            const bool sent = queryRaw(hw.hyprSocketPath, st.legacy.toUtf8(), &legacyReply, &legacyErr);
            const bool legacyOk = sent && legacyReply.trimmed() == "ok";
            if (legacyOk || !lua) {
                ok = legacyOk;
                reply = legacyReply;
                err = legacyErr;
                via = QStringLiteral("legacy");
            }
        }
        item.insert(QStringLiteral("via"), via);
        item.insert(QStringLiteral("ok"), ok);
        item.insert(QStringLiteral("reply"), QString::fromUtf8(reply).trimmed().left(240));
        if (!err.isEmpty()) item.insert(QStringLiteral("error"), err);
        allOk = allOk && ok;
        results.append(item);
    }
    if (!dryRun && (!stage || !term)) allOk = false;
    if (!notes.isEmpty()) report.insert(QStringLiteral("notes"), QJsonArray::fromStringList(notes));
    report.insert(QStringLiteral("commands"), results);
    report.insert(QStringLiteral("ok"), allOk);
    report.insert(QStringLiteral("already_in_place"), !dryRun && steps.size() <= 1 && stage && term);

    if (!dryRun && allOk) {
        updateAletheionManualOverride(QStringLiteral("pin-on"), QStringLiteral("dual"), stateFileOverride);
    }
    return report;
}

}  // namespace cockpit
