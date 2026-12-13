#include "pty_terminal.h"

#include <QFileInfo>
#include <QProcessEnvironment>
#include <QSocketNotifier>
#include <QTimer>

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <pty.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

namespace console {

// ---------------------------------------------------------------------------
// ScrollbackRing
// ---------------------------------------------------------------------------

ScrollbackRing::ScrollbackRing(int capacity) {
    m_slots.resize(static_cast<size_t>(std::max(1, capacity)));
}

void ScrollbackRing::push(TermLine line) {
    const int cap = capacity();
    if (m_count < cap) {
        m_slots[static_cast<size_t>((m_head + m_count) % cap)] = std::move(line);
        ++m_count;
    } else {
        // Overwrite the oldest slot and advance the head: O(1) eviction.
        m_slots[static_cast<size_t>(m_head)] = std::move(line);
        m_head = (m_head + 1) % cap;
    }
}

bool ScrollbackRing::popNewest(TermLine *out) {
    if (m_count == 0) return false;
    const int idx = (m_head + m_count - 1) % capacity();
    if (out) *out = std::move(m_slots[static_cast<size_t>(idx)]);
    m_slots[static_cast<size_t>(idx)].clear();
    --m_count;
    return true;
}

void ScrollbackRing::clear() {
    for (auto &l : m_slots) {
        l.clear();
        l.shrink_to_fit();
    }
    m_head = 0;
    m_count = 0;
}

void ScrollbackRing::setCapacity(int capacity) {
    capacity = std::max(1, capacity);
    if (capacity == this->capacity()) return;
    std::vector<TermLine> next(static_cast<size_t>(capacity));
    const int keep = std::min(m_count, capacity);
    for (int i = 0; i < keep; ++i) {
        next[static_cast<size_t>(i)] = std::move(m_slots[static_cast<size_t>((m_head + m_count - keep + i) % this->capacity())]);
    }
    m_slots = std::move(next);
    m_head = 0;
    m_count = keep;
}

const TermLine &ScrollbackRing::line(int index) const {
    static const TermLine kEmpty;
    if (index < 0 || index >= m_count) return kEmpty;
    return m_slots[static_cast<size_t>((m_head + index) % capacity())];
}

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

namespace {

constexpr std::array<uint32_t, 16> kFallbackAnsi = {
    0x081527, 0xff6b6b, 0x7dffcf, 0xffd27d, 0x6ea8ff, 0xc98bff, 0x69d2ff, 0xd7ecff,
    0x3c5a7d, 0xff9b9b, 0xa8ffe0, 0xffe3a8, 0x9cc2ff, 0xddb3ff, 0xa2e6ff, 0xeef7ff,
};

VTermModifier toVTermMod(Qt::KeyboardModifiers mods) {
    int m = VTERM_MOD_NONE;
    if (mods & Qt::ShiftModifier) m |= VTERM_MOD_SHIFT;
    if (mods & Qt::AltModifier) m |= VTERM_MOD_ALT;
    if (mods & Qt::ControlModifier) m |= VTERM_MOD_CTRL;
    return static_cast<VTermModifier>(m);
}

uint32_t encodeColor(const VTermColor &c, bool fg) {
    if (fg && VTERM_COLOR_IS_DEFAULT_FG(&c)) return color::kDefault;
    if (!fg && VTERM_COLOR_IS_DEFAULT_BG(&c)) return color::kDefault;
    if (VTERM_COLOR_IS_INDEXED(&c)) return color::indexed(c.indexed.idx);
    return color::rgb(c.rgb.red, c.rgb.green, c.rgb.blue);
}

}  // namespace

PtyTerminal::PtyTerminal(int rows, int cols, QObject *parent)
    : QObject(parent),
      m_rows(std::max(1, rows)),
      m_cols(std::max(1, cols)),
      m_scrollback(kDefaultScrollback) {
    m_vt = vterm_new(m_rows, m_cols);
    vterm_set_utf8(m_vt, 1);
    vterm_output_set_callback(m_vt, &PtyTerminal::cbOutput, this);

    m_state = vterm_obtain_state(m_vt);
    m_screen = vterm_obtain_screen(m_vt);

    static const VTermScreenCallbacks kCallbacks = {
        &PtyTerminal::cbDamage,
        &PtyTerminal::cbMoveRect,
        &PtyTerminal::cbMoveCursor,
        &PtyTerminal::cbSetTermProp,
        &PtyTerminal::cbBell,
        nullptr,  // resize: handled by us
        &PtyTerminal::cbSbPushLine,
        &PtyTerminal::cbSbPopLine,
        &PtyTerminal::cbSbClear,
    };
    vterm_screen_set_callbacks(m_screen, &kCallbacks, this);
    vterm_screen_set_damage_merge(m_screen, VTERM_DAMAGE_SCROLL);
    vterm_screen_enable_altscreen(m_screen, 1);
    vterm_screen_enable_reflow(m_screen, true);
    vterm_screen_reset(m_screen, 1);

    m_ansi = kFallbackAnsi;
    rebuildPalette();

    m_reapTimer = new QTimer(this);
    m_reapTimer->setInterval(40);
    connect(m_reapTimer, &QTimer::timeout, this, [this]() { reapChild(++m_reapAttempts > 50); });
}

PtyTerminal::~PtyTerminal() {
    terminate();
    if (m_vt) vterm_free(m_vt);
}

// ---------------------------------------------------------------------------
// Process lifecycle
// ---------------------------------------------------------------------------

bool PtyTerminal::start(const QString &program, const QStringList &args, const QString &workDir,
                        QString *errorOut) {
    if (m_pid > 0) {
        if (errorOut) *errorOut = QStringLiteral("terminal already running");
        return false;
    }
    if (program.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("empty program");
        return false;
    }

    // Everything the child needs is materialised BEFORE fork(): after fork()
    // only async-signal-safe calls are made (chdir, signal, sigprocmask, execvpe).
    std::vector<std::string> argvStore;
    argvStore.push_back(program.toStdString());
    for (const QString &a : args) argvStore.push_back(a.toStdString());
    std::vector<char *> argv;
    for (auto &s : argvStore) argv.push_back(s.data());
    argv.push_back(nullptr);

    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("TERM"), QStringLiteral("xterm-256color"));
    env.insert(QStringLiteral("COLORTERM"), QStringLiteral("truecolor"));
    env.insert(QStringLiteral("TERM_PROGRAM"), QStringLiteral("aletheion-console"));
    env.insert(QStringLiteral("TERM_PROGRAM_VERSION"), QStringLiteral("1.0.0"));
    env.remove(QStringLiteral("LINES"));
    env.remove(QStringLiteral("COLUMNS"));
    env.remove(QStringLiteral("QT_QPA_PLATFORM"));  // never leak test/offscreen platform into the shell
    std::vector<std::string> envStore;
    for (const QString &kv : env.toStringList()) envStore.push_back(kv.toStdString());
    std::vector<char *> envp;
    for (auto &s : envStore) envp.push_back(s.data());
    envp.push_back(nullptr);

    const std::string cwd = workDir.toStdString();
    const std::string execFailMsg = "\r\n\x1b[31maletheion-console: cannot exec " + argvStore[0] + "\x1b[0m\r\n";

    struct winsize ws {};
    ws.ws_row = static_cast<unsigned short>(m_rows);
    ws.ws_col = static_cast<unsigned short>(m_cols);

    int master = -1;
    const pid_t pid = ::forkpty(&master, nullptr, nullptr, &ws);
    if (pid < 0) {
        if (errorOut) *errorOut = QStringLiteral("forkpty failed: %1").arg(QString::fromLocal8Bit(std::strerror(errno)));
        return false;
    }

    if (pid == 0) {
        // ---- child ----
        for (int sig : {SIGINT, SIGQUIT, SIGTERM, SIGHUP, SIGPIPE, SIGCHLD, SIGALRM, SIGTSTP, SIGTTIN, SIGTTOU, SIGWINCH})
            ::signal(sig, SIG_DFL);
        sigset_t none;
        sigemptyset(&none);
        ::sigprocmask(SIG_SETMASK, &none, nullptr);
        if (!cwd.empty() && ::chdir(cwd.c_str()) != 0) {
            [[maybe_unused]] int ignored = ::chdir("/");
        }
        ::execvpe(argv[0], argv.data(), envp.data());
        [[maybe_unused]] ssize_t w = ::write(STDOUT_FILENO, execFailMsg.data(), execFailMsg.size());
        ::_exit(127);
    }

    // ---- parent ----
    const int fl = ::fcntl(master, F_GETFL);
    ::fcntl(master, F_SETFL, fl | O_NONBLOCK);
    ::fcntl(master, F_SETFD, FD_CLOEXEC);

    m_master = master;
    m_pid = pid;
    m_lastExitCode = -1;
    m_reapAttempts = 0;
    m_pendingWrite.clear();

    m_readNotifier = new QSocketNotifier(m_master, QSocketNotifier::Read, this);
    connect(m_readNotifier, &QSocketNotifier::activated, this, &PtyTerminal::onReadable);
    m_writeNotifier = new QSocketNotifier(m_master, QSocketNotifier::Write, this);
    m_writeNotifier->setEnabled(false);
    connect(m_writeNotifier, &QSocketNotifier::activated, this, &PtyTerminal::onWritable);
    return true;
}

void PtyTerminal::terminate() {
    if (m_pid > 0) {
        ::kill(m_pid, SIGHUP);
        ::kill(m_pid, SIGCONT);
    }
    closeMaster();
    if (m_pid > 0) {
        // Give the shell a moment to honour SIGHUP, then escalate.
        for (int i = 0; i < 50 && m_pid > 0; ++i) {
            reapChild(false);
            if (m_pid > 0) ::usleep(2000);
        }
        if (m_pid > 0) reapChild(true);
    }
    m_reapTimer->stop();
}

void PtyTerminal::closeMaster() {
    if (m_readNotifier) {
        m_readNotifier->setEnabled(false);
        m_readNotifier->deleteLater();
        m_readNotifier = nullptr;
    }
    if (m_writeNotifier) {
        m_writeNotifier->setEnabled(false);
        m_writeNotifier->deleteLater();
        m_writeNotifier = nullptr;
    }
    if (m_master >= 0) {
        ::close(m_master);
        m_master = -1;
    }
    m_pendingWrite.clear();
}

void PtyTerminal::reapChild(bool force) {
    if (m_pid <= 0) {
        m_reapTimer->stop();
        return;
    }
    if (force) ::kill(m_pid, SIGKILL);
    int status = 0;
    const pid_t r = ::waitpid(m_pid, &status, force ? 0 : WNOHANG);
    if (r == m_pid || (r < 0 && errno == ECHILD)) {
        m_lastExitCode = (r == m_pid && WIFEXITED(status)) ? WEXITSTATUS(status)
                         : (r == m_pid && WIFSIGNALED(status) ? 128 + WTERMSIG(status) : -1);
        m_pid = -1;
        m_reapTimer->stop();
        emit finished(m_lastExitCode);
    }
}

void PtyTerminal::handleChildGone() {
    closeMaster();
    flushDamage();
    reapChild(false);
    if (m_pid > 0) m_reapTimer->start();
}

// ---------------------------------------------------------------------------
// I/O
// ---------------------------------------------------------------------------

void PtyTerminal::onReadable() {
    if (m_master < 0) return;
    char buf[65536];
    size_t budget = 4u << 20;  // yield to the event loop after 4 MiB so frames keep flowing
    while (budget > 0) {
        const ssize_t n = ::read(m_master, buf, sizeof(buf));
        if (n > 0) {
            vterm_input_write(m_vt, buf, static_cast<size_t>(n));
            budget -= std::min(budget, static_cast<size_t>(n));
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
        // n == 0 or EIO: every slave fd is closed -> the child is gone.
        flushDamage();
        handleChildGone();
        return;
    }
    flushDamage();
}

void PtyTerminal::onWritable() {
    if (m_master < 0 || m_pendingWrite.isEmpty()) {
        if (m_writeNotifier) m_writeNotifier->setEnabled(false);
        return;
    }
    const ssize_t n = ::write(m_master, m_pendingWrite.constData(), static_cast<size_t>(m_pendingWrite.size()));
    if (n > 0) m_pendingWrite.remove(0, static_cast<qsizetype>(n));
    if (m_pendingWrite.isEmpty() && m_writeNotifier) m_writeNotifier->setEnabled(false);
}

void PtyTerminal::writeToPty(const char *data, size_t len) {
    if (m_master < 0 || len == 0) return;
    if (!m_pendingWrite.isEmpty()) {
        m_pendingWrite.append(data, static_cast<qsizetype>(len));
        return;
    }
    size_t off = 0;
    while (off < len) {
        const ssize_t n = ::write(m_master, data + off, len - off);
        if (n > 0) {
            off += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        break;  // EAGAIN (kernel buffer full) or error: queue the rest
    }
    if (off < len) {
        m_pendingWrite.append(data + off, static_cast<qsizetype>(len - off));
        if (m_writeNotifier) m_writeNotifier->setEnabled(true);
    }
}

void PtyTerminal::writeRaw(const QByteArray &bytes) {
    if (m_capturing) {
        m_capture.append(bytes);
        return;
    }
    writeToPty(bytes.constData(), static_cast<size_t>(bytes.size()));
}

void PtyTerminal::feed(const QByteArray &bytes) {
    vterm_input_write(m_vt, bytes.constData(), static_cast<size_t>(bytes.size()));
    flushDamage();
}

void PtyTerminal::flushDamage() {
    vterm_screen_flush_damage(m_screen);
    if (m_pendingPushed != 0) {  // negative after reflow pops lines back onto the screen
        const int n = m_pendingPushed;
        m_pendingPushed = 0;
        emit linesPushed(n);
        emit scrollbackChanged();
    }
    if (m_damaged) {
        m_damaged = false;
        emit contentChanged();
    }
}

// ---------------------------------------------------------------------------
// Keyboard / mouse encoding
// ---------------------------------------------------------------------------

QByteArray PtyTerminal::encodeKey(int qtKey, Qt::KeyboardModifiers mods, const QString &text) {
    m_capturing = true;
    m_capture.clear();

    const bool shift = mods & Qt::ShiftModifier;
    const bool ctrl = mods & Qt::ControlModifier;
    const bool alt = mods & Qt::AltModifier;
    const VTermModifier vmod = toVTermMod(mods & (Qt::ShiftModifier | Qt::ControlModifier | Qt::AltModifier));

    auto key = [&](VTermKey k, VTermModifier m) { vterm_keyboard_key(m_vt, k, m); };

    switch (qtKey) {
    case Qt::Key_Return:
    case Qt::Key_Enter:
        if (shift || ctrl) {
            // CSI-u (fixterms / kitty) so TUIs like agy can tell Shift+Enter from Enter.
            const int modParam = 1 + (shift ? 1 : 0) + (alt ? 2 : 0) + (ctrl ? 4 : 0);
            m_capture.append(QByteArrayLiteral("\x1b[13;") + QByteArray::number(modParam) + 'u');
        } else {
            key(VTERM_KEY_ENTER, alt ? VTERM_MOD_ALT : VTERM_MOD_NONE);
        }
        break;
    case Qt::Key_Tab: key(VTERM_KEY_TAB, vmod); break;
    case Qt::Key_Backtab: key(VTERM_KEY_TAB, static_cast<VTermModifier>(vmod | VTERM_MOD_SHIFT)); break;
    case Qt::Key_Backspace:
        if (ctrl) m_capture.append(alt ? QByteArrayLiteral("\x1b\x08") : QByteArrayLiteral("\x08"));
        else key(VTERM_KEY_BACKSPACE, vmod);
        break;
    case Qt::Key_Escape: key(VTERM_KEY_ESCAPE, vmod); break;
    case Qt::Key_Up: key(VTERM_KEY_UP, vmod); break;
    case Qt::Key_Down: key(VTERM_KEY_DOWN, vmod); break;
    case Qt::Key_Left: key(VTERM_KEY_LEFT, vmod); break;
    case Qt::Key_Right: key(VTERM_KEY_RIGHT, vmod); break;
    case Qt::Key_Insert: key(VTERM_KEY_INS, vmod); break;
    case Qt::Key_Delete: key(VTERM_KEY_DEL, vmod); break;
    case Qt::Key_Home: key(VTERM_KEY_HOME, vmod); break;
    case Qt::Key_End: key(VTERM_KEY_END, vmod); break;
    case Qt::Key_PageUp: key(VTERM_KEY_PAGEUP, vmod); break;
    case Qt::Key_PageDown: key(VTERM_KEY_PAGEDOWN, vmod); break;
    default:
        if (qtKey >= Qt::Key_F1 && qtKey <= Qt::Key_F35) {
            key(static_cast<VTermKey>(VTERM_KEY_FUNCTION(1 + (qtKey - Qt::Key_F1))), vmod);
            break;
        }
        if (ctrl && qtKey >= Qt::Key_Space && qtKey <= Qt::Key_AsciiTilde) {
            // Ctrl+A..Z, Ctrl+Space (NUL), Ctrl+[ \ ] ^ _ ... from the physical key, not the
            // already-transformed control text Qt hands us.
            uint32_t ch = static_cast<uint32_t>(qtKey);
            if (ch >= 'A' && ch <= 'Z') ch = ch - 'A' + 'a';
            vterm_keyboard_unichar(m_vt, ch, static_cast<VTermModifier>(VTERM_MOD_CTRL | (alt ? VTERM_MOD_ALT : 0)));
            break;
        }
        if (!text.isEmpty()) {
            const VTermModifier tmod = alt ? VTERM_MOD_ALT : VTERM_MOD_NONE;  // shift already applied to text
            for (char32_t cp : text.toUcs4()) {
                if (cp < 0x20 || cp == 0x7f) {
                    m_capture.append(static_cast<char>(cp));  // raw control text (rare: IME/compose)
                } else {
                    vterm_keyboard_unichar(m_vt, static_cast<uint32_t>(cp), tmod);
                }
            }
        }
        break;
    }

    m_capturing = false;
    QByteArray out;
    out.swap(m_capture);
    return out;
}

void PtyTerminal::sendKey(int qtKey, Qt::KeyboardModifiers mods, const QString &text) {
    const QByteArray bytes = encodeKey(qtKey, mods, text);
    writeRaw(bytes);
}

void PtyTerminal::sendText(const QString &text) {
    if (text.isEmpty()) return;
    writeRaw(text.toUtf8());
}

QString PtyTerminal::sanitizePaste(const QString &text) {
    QString s = text;
    s.replace(QStringLiteral("\r\n"), QStringLiteral("\r"));
    s.replace(QLatin1Char('\n'), QLatin1Char('\r'));
    // Strip embedded bracketed-paste terminators: a pasted "ESC[201~" must never
    // escape the paste bracket and smuggle keystrokes into the shell.
    s.remove(QStringLiteral("\x1b[201~"));
    s.remove(QStringLiteral("\x1b[200~"));
    return s;
}

void PtyTerminal::paste(const QString &text) {
    if (text.isEmpty()) return;
    const QString clean = sanitizePaste(text);
    m_capturing = true;
    m_capture.clear();
    vterm_keyboard_start_paste(m_vt);  // emits ESC[200~ only when the app enabled ?2004
    m_capture.append(clean.toUtf8());
    vterm_keyboard_end_paste(m_vt);
    m_capturing = false;
    QByteArray out;
    out.swap(m_capture);
    writeRaw(out);
}

void PtyTerminal::mouseMove(int row, int col, Qt::KeyboardModifiers mods) {
    vterm_mouse_move(m_vt, row, col, toVTermMod(mods));
}

void PtyTerminal::mouseButton(int button, bool pressed, Qt::KeyboardModifiers mods) {
    vterm_mouse_button(m_vt, button, pressed, toVTermMod(mods));
}

void PtyTerminal::focusChanged(bool focused) {
    if (focused) vterm_state_focus_in(m_state);
    else vterm_state_focus_out(m_state);
}

// ---------------------------------------------------------------------------
// Geometry
// ---------------------------------------------------------------------------

void PtyTerminal::resize(int rows, int cols, int pixelWidth, int pixelHeight) {
    rows = std::clamp(rows, 1, 1000);
    cols = std::clamp(cols, 1, 2000);
    const bool changed = rows != m_rows || cols != m_cols;
    if (changed) {
        m_rows = rows;
        m_cols = cols;
        vterm_set_size(m_vt, rows, cols);
        flushDamage();
    }
    if (m_master >= 0) {
        struct winsize ws {};
        ws.ws_row = static_cast<unsigned short>(rows);
        ws.ws_col = static_cast<unsigned short>(cols);
        ws.ws_xpixel = static_cast<unsigned short>(std::clamp(pixelWidth, 0, 65535));
        ws.ws_ypixel = static_cast<unsigned short>(std::clamp(pixelHeight, 0, 65535));
        ::ioctl(m_master, TIOCSWINSZ, &ws);  // kernel raises SIGWINCH on the foreground job
    }
    if (changed) {
        m_damaged = true;
        flushDamage();
    }
}

bool PtyTerminal::queryKernelWinsize(int *rowsOut, int *colsOut) const {
    if (m_master < 0) return false;
    struct winsize ws {};
    if (::ioctl(m_master, TIOCGWINSZ, &ws) != 0) return false;
    if (rowsOut) *rowsOut = ws.ws_row;
    if (colsOut) *colsOut = ws.ws_col;
    return true;
}

// ---------------------------------------------------------------------------
// Screen model
// ---------------------------------------------------------------------------

TermCell PtyTerminal::fromVTerm(const VTermScreenCell &c) const {
    TermCell t;
    if (c.chars[0] == static_cast<uint32_t>(-1)) {  // right half of a double-width glyph
        t.ch = 0;
        t.width = 0;
    } else {
        t.ch = static_cast<char32_t>(c.chars[0]);
        t.width = static_cast<uint8_t>(std::clamp<int>(c.width, 0, 2));
    }
    t.fg = encodeColor(c.fg, true);
    t.bg = encodeColor(c.bg, false);
    uint8_t a = 0;
    if (c.attrs.bold) a |= AttrBold;
    if (c.attrs.italic) a |= AttrItalic;
    if (c.attrs.underline == VTERM_UNDERLINE_DOUBLE) a |= AttrDoubleUnderline;
    else if (c.attrs.underline) a |= AttrUnderline;
    if (c.attrs.strike) a |= AttrStrike;
    if (c.attrs.reverse) a |= AttrReverse;
    if (c.attrs.conceal) a |= AttrConceal;
    if (c.attrs.blink) a |= AttrBlink;
    t.attrs = a;
    return t;
}

VTermScreenCell PtyTerminal::toVTerm(const TermCell &t) const {
    VTermScreenCell c;
    std::memset(&c, 0, sizeof(c));
    c.chars[0] = static_cast<uint32_t>(t.ch);
    c.width = static_cast<char>(t.width);
    VTermColor dfg, dbg;
    vterm_state_get_default_colors(m_state, &dfg, &dbg);
    auto decode = [](uint32_t enc, const VTermColor &def, VTermColor *out) {
        const uint32_t tag = enc & color::kTagMask;
        if (tag == color::kIndexedTag) vterm_color_indexed(out, static_cast<uint8_t>(enc & 0xFF));
        else if (tag == color::kRgbTag)
            vterm_color_rgb(out, static_cast<uint8_t>((enc >> 16) & 0xFF), static_cast<uint8_t>((enc >> 8) & 0xFF),
                            static_cast<uint8_t>(enc & 0xFF));
        else *out = def;
    };
    decode(t.fg, dfg, &c.fg);
    decode(t.bg, dbg, &c.bg);
    c.attrs.bold = (t.attrs & AttrBold) ? 1 : 0;
    c.attrs.italic = (t.attrs & AttrItalic) ? 1 : 0;
    c.attrs.underline = (t.attrs & AttrDoubleUnderline) ? VTERM_UNDERLINE_DOUBLE
                        : ((t.attrs & AttrUnderline) ? VTERM_UNDERLINE_SINGLE : VTERM_UNDERLINE_OFF);
    c.attrs.strike = (t.attrs & AttrStrike) ? 1 : 0;
    c.attrs.reverse = (t.attrs & AttrReverse) ? 1 : 0;
    c.attrs.conceal = (t.attrs & AttrConceal) ? 1 : 0;
    c.attrs.blink = (t.attrs & AttrBlink) ? 1 : 0;
    return c;
}

TermCell PtyTerminal::screenCell(int row, int col) const {
    if (row < 0 || row >= m_rows || col < 0 || col >= m_cols) return {};
    VTermScreenCell c;
    if (!vterm_screen_get_cell(m_screen, VTermPos {row, col}, &c)) return {};
    return fromVTerm(c);
}

TermCell PtyTerminal::cellAtGlobal(qint64 globalLine, int col) const {
    if (globalLine >= m_totalPushed) return screenCell(static_cast<int>(globalLine - m_totalPushed), col);
    const qint64 idx = globalLine - (m_totalPushed - m_scrollback.size());
    if (idx < 0) return {};
    const TermLine &line = m_scrollback.line(static_cast<int>(idx));
    if (col < 0 || col >= static_cast<int>(line.size())) return {};
    return line[static_cast<size_t>(col)];
}

QString PtyTerminal::lineText(qint64 globalLine) const {
    return textRange(globalLine, 0, globalLine, m_cols);
}

QString PtyTerminal::textRange(qint64 startLine, int startCol, qint64 endLine, int endCol) const {
    QString out;
    for (qint64 line = startLine; line <= endLine; ++line) {
        const int c0 = (line == startLine) ? std::max(0, startCol) : 0;
        int c1 = (line == endLine) ? std::min(endCol, m_cols) : m_cols;
        if (line < m_totalPushed) {
            const qint64 idx = line - (m_totalPushed - m_scrollback.size());
            const int len = idx >= 0 ? static_cast<int>(m_scrollback.line(static_cast<int>(idx)).size()) : 0;
            c1 = std::min(c1, std::max(len, c0));
        }
        QString row;
        for (int c = c0; c < c1; ++c) {
            const TermCell cell = cellAtGlobal(line, c);
            if (cell.width == 0 && cell.ch == 0 && c > 0 && cellAtGlobal(line, c - 1).width == 2) continue;
            if (cell.ch == 0) row.append(QLatin1Char(' '));
            else {
                const char32_t cp = cell.ch;
                row.append(QString::fromUcs4(&cp, 1));
            }
        }
        // Trim trailing blanks per line (what users expect when copying).
        while (row.endsWith(QLatin1Char(' '))) row.chop(1);
        out.append(row);
        if (line != endLine) out.append(QLatin1Char('\n'));
    }
    return out;
}

QString PtyTerminal::screenText() const {
    return textRange(m_totalPushed, 0, m_totalPushed + m_rows - 1, m_cols);
}

void PtyTerminal::setScrollbackCapacity(int lines) {
    m_scrollback.setCapacity(std::clamp(lines, 100, 1000000));
    emit scrollbackChanged();
}

void PtyTerminal::clearScrollback() {
    m_scrollback.clear();
    emit scrollbackChanged();
    emit contentChanged();
}

// ---------------------------------------------------------------------------
// Palette
// ---------------------------------------------------------------------------

void PtyTerminal::setPalette(const std::array<uint32_t, 16> &ansi, uint32_t defaultFg, uint32_t defaultBg) {
    m_ansi = ansi;
    m_defaultFg = defaultFg & 0xFFFFFF;
    m_defaultBg = defaultBg & 0xFFFFFF;
    rebuildPalette();
    emit contentChanged();
}

void PtyTerminal::rebuildPalette() {
    for (int i = 0; i < 16; ++i) m_palette[static_cast<size_t>(i)] = m_ansi[static_cast<size_t>(i)] & 0xFFFFFF;
    // xterm 6x6x6 cube + 24-step greyscale ramp.
    static constexpr uint8_t kLevels[6] = {0, 95, 135, 175, 215, 255};
    for (int i = 0; i < 216; ++i) {
        const uint32_t r = kLevels[(i / 36) % 6], g = kLevels[(i / 6) % 6], b = kLevels[i % 6];
        m_palette[static_cast<size_t>(16 + i)] = (r << 16) | (g << 8) | b;
    }
    for (int i = 0; i < 24; ++i) {
        const uint32_t v = static_cast<uint32_t>(8 + i * 10);
        m_palette[static_cast<size_t>(232 + i)] = (v << 16) | (v << 8) | v;
    }

    // Tell libvterm too, so OSC 4/10/11 colour queries answer with the live theme.
    VTermColor fg, bg;
    vterm_color_rgb(&fg, (m_defaultFg >> 16) & 0xFF, (m_defaultFg >> 8) & 0xFF, m_defaultFg & 0xFF);
    vterm_color_rgb(&bg, (m_defaultBg >> 16) & 0xFF, (m_defaultBg >> 8) & 0xFF, m_defaultBg & 0xFF);
    vterm_state_set_default_colors(m_state, &fg, &bg);
    for (int i = 0; i < 16; ++i) {
        VTermColor c;
        const uint32_t v = m_palette[static_cast<size_t>(i)];
        vterm_color_rgb(&c, (v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
        vterm_state_set_palette_color(m_state, i, &c);
    }
}

uint32_t PtyTerminal::resolveColor(uint32_t encoded, bool foreground) const {
    const uint32_t tag = encoded & color::kTagMask;
    if (tag == color::kIndexedTag) return m_palette[encoded & 0xFF];
    if (tag == color::kRgbTag) return encoded & 0xFFFFFF;
    return foreground ? m_defaultFg : m_defaultBg;
}

// ---------------------------------------------------------------------------
// libvterm callbacks
// ---------------------------------------------------------------------------

int PtyTerminal::cbDamage(VTermRect, void *user) {
    static_cast<PtyTerminal *>(user)->m_damaged = true;
    return 1;
}

int PtyTerminal::cbMoveRect(VTermRect, VTermRect, void *user) {
    static_cast<PtyTerminal *>(user)->m_damaged = true;
    return 1;
}

int PtyTerminal::cbMoveCursor(VTermPos pos, VTermPos, int visible, void *user) {
    auto *self = static_cast<PtyTerminal *>(user);
    self->m_cursorRow = pos.row;
    self->m_cursorCol = pos.col;
    self->m_cursorVisible = visible != 0;
    self->m_damaged = true;
    emit self->cursorChanged();
    return 1;
}

int PtyTerminal::cbSetTermProp(VTermProp prop, VTermValue *val, void *user) {
    auto *self = static_cast<PtyTerminal *>(user);
    switch (prop) {
    case VTERM_PROP_CURSORVISIBLE: self->m_cursorVisible = val->boolean != 0; break;
    case VTERM_PROP_CURSORBLINK: self->m_cursorBlink = val->boolean != 0; break;
    case VTERM_PROP_CURSORSHAPE: self->m_cursorShape = val->number; break;
    case VTERM_PROP_ALTSCREEN: self->m_altScreen = val->boolean != 0; break;
    case VTERM_PROP_MOUSE: self->m_mouseMode = val->number; break;
    case VTERM_PROP_REVERSE: self->m_reverseVideo = val->boolean != 0; break;
    case VTERM_PROP_FOCUSREPORT: self->m_focusReport = val->boolean != 0; break;
    case VTERM_PROP_TITLE: {
        if (val->string.initial) self->m_titleAccum.clear();
        if (self->m_titleAccum.size() < 4096)
            self->m_titleAccum.append(val->string.str, static_cast<qsizetype>(val->string.len));
        if (val->string.final) {
            self->m_title = QString::fromUtf8(self->m_titleAccum).left(256);
            emit self->titleChanged(self->m_title);
        }
        return 1;
    }
    default: return 1;
    }
    self->m_damaged = true;
    emit self->modesChanged();
    return 1;
}

int PtyTerminal::cbBell(void *user) {
    emit static_cast<PtyTerminal *>(user)->bell();
    return 1;
}

int PtyTerminal::cbSbPushLine(int cols, const VTermScreenCell *cells, void *user) {
    auto *self = static_cast<PtyTerminal *>(user);
    // Trim trailing blank default-coloured cells: most lines are short, so the
    // 10k-line ring stays a few MiB instead of rows*cols*16 bytes.
    int used = cols;
    while (used > 0) {
        const VTermScreenCell &c = cells[used - 1];
        if (c.chars[0] != 0 || !VTERM_COLOR_IS_DEFAULT_BG(&c.bg) || c.attrs.reverse) break;
        --used;
    }
    TermLine line;
    line.reserve(static_cast<size_t>(used));
    for (int i = 0; i < used; ++i) line.push_back(self->fromVTerm(cells[i]));
    self->m_scrollback.push(std::move(line));
    ++self->m_totalPushed;
    ++self->m_pendingPushed;
    return 1;
}

int PtyTerminal::cbSbPopLine(int cols, VTermScreenCell *cells, void *user) {
    auto *self = static_cast<PtyTerminal *>(user);
    TermLine line;
    if (!self->m_scrollback.popNewest(&line)) return 0;
    --self->m_totalPushed;
    --self->m_pendingPushed;
    const TermCell blank;
    for (int i = 0; i < cols; ++i)
        cells[i] = self->toVTerm(i < static_cast<int>(line.size()) ? line[static_cast<size_t>(i)] : blank);
    return 1;
}

int PtyTerminal::cbSbClear(void *user) {
    auto *self = static_cast<PtyTerminal *>(user);
    self->m_scrollback.clear();  // CSI 3 J
    self->m_damaged = true;
    emit self->scrollbackChanged();
    return 1;
}

void PtyTerminal::cbOutput(const char *s, size_t len, void *user) {
    auto *self = static_cast<PtyTerminal *>(user);
    if (self->m_capturing) {
        self->m_capture.append(s, static_cast<qsizetype>(len));
        return;
    }
    self->writeToPty(s, len);
}

}  // namespace console
