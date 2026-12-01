#include "terminal_item.h"

#include "theme_palette.h"

#include <QClipboard>
#include <QDir>
#include <QFileInfo>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QPainter>
#include <QPainterPath>
#include <QProcess>
#include <QQuickWindow>
#include <QTimer>
#include <QTouchEvent>

#include <algorithm>
#include <cmath>

namespace console {

namespace {

// ---------------------------------------------------------------------------
// Procedural box-drawing: pixel-exact joins regardless of font line gap.
// weights: up, right, down, left (0 none, 1 light, 2 heavy)
// ---------------------------------------------------------------------------
struct BoxSpec {
    char32_t ch;
    uint8_t up, right, down, left;
};

constexpr BoxSpec kBox[] = {
    {0x2500, 0, 1, 0, 1}, {0x2501, 0, 2, 0, 2}, {0x2502, 1, 0, 1, 0}, {0x2503, 2, 0, 2, 0},
    {0x250C, 0, 1, 1, 0}, {0x250F, 0, 2, 2, 0}, {0x2510, 0, 0, 1, 1}, {0x2513, 0, 0, 2, 2},
    {0x2514, 1, 1, 0, 0}, {0x2517, 2, 2, 0, 0}, {0x2518, 1, 0, 0, 1}, {0x251B, 2, 0, 0, 2},
    {0x251C, 1, 1, 1, 0}, {0x2523, 2, 2, 2, 0}, {0x2524, 1, 0, 1, 1}, {0x252B, 2, 0, 2, 2},
    {0x252C, 0, 1, 1, 1}, {0x2533, 0, 2, 2, 2}, {0x2534, 1, 1, 0, 1}, {0x253B, 2, 2, 0, 2},
    {0x253C, 1, 1, 1, 1}, {0x254B, 2, 2, 2, 2}, {0x2574, 0, 0, 0, 1}, {0x2575, 1, 0, 0, 0},
    {0x2576, 0, 1, 0, 0}, {0x2577, 0, 0, 1, 0},
};

const BoxSpec *findBox(char32_t ch) {
    for (const auto &b : kBox)
        if (b.ch == ch) return &b;
    return nullptr;
}

bool isProcedural(char32_t ch) {
    return findBox(ch) != nullptr || (ch >= 0x256D && ch <= 0x2570) || (ch >= 0x2580 && ch <= 0x2593);
}

// Glyphs that must be drawn one per cell to stay on the grid (Nerd Font icons,
// emoji, CJK, symbols with non-cell advances).
bool needsSoloDraw(char32_t ch) {
    return ch >= 0x2190 || (ch >= 0x0300 && ch < 0x0370);
}

inline qreal snap(qreal v, qreal dpr) { return std::round(v * dpr) / dpr; }

QColor rgbOf(uint32_t v) { return QColor::fromRgb((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF); }

bool isWordChar(char32_t ch) {
    if (ch == 0) return false;
    const char32_t cp = ch;
    const QString s = QString::fromUcs4(&cp, 1);
    if (!s.isEmpty() && s.at(0).isLetterOrNumber()) return true;
    return QStringLiteral("_-./~:@%+=#?&").contains(s);
}

}  // namespace

// ---------------------------------------------------------------------------

TerminalItem::TerminalItem(QQuickItem *parent) : QQuickPaintedItem(parent) {
    m_pty = new PtyTerminal(24, 80, this);
    setFlag(ItemAcceptsInputMethod, true);
    setFlag(ItemIsFocusScope, false);
    setActiveFocusOnTab(true);
    setAcceptedMouseButtons(Qt::AllButtons);
    setAcceptTouchEvents(true);
    setOpaquePainting(false);
    setFillColor(Qt::transparent);
    setAntialiasing(true);

    m_resizeTimer = new QTimer(this);
    m_resizeTimer->setSingleShot(true);
    m_resizeTimer->setInterval(35);  // coalesce animation frames into one TIOCSWINSZ
    connect(m_resizeTimer, &QTimer::timeout, this, &TerminalItem::applyPendingResize);

    m_blinkTimer = new QTimer(this);
    m_blinkTimer->setInterval(530);
    connect(m_blinkTimer, &QTimer::timeout, this, [this]() {
        // Blink while active; settle to a solid cursor after 15 s idle (OLED/battery friendly).
        if (!m_focused || !m_pty->cursorBlink() || m_lastInput.elapsed() > 15000) {
            m_blinkTimer->stop();
            m_blinkOn = true;
        } else {
            m_blinkOn = !m_blinkOn;
        }
        update();
    });

    m_kineticTimer = new QTimer(this);
    m_kineticTimer->setInterval(16);
    m_kineticTimer->setTimerType(Qt::PreciseTimer);
    connect(m_kineticTimer, &QTimer::timeout, this, &TerminalItem::kineticStep);

    m_lastInput.start();

    connect(m_pty, &PtyTerminal::contentChanged, this, [this]() { update(); });
    connect(m_pty, &PtyTerminal::cursorChanged, this, [this]() { update(); });
    connect(m_pty, &PtyTerminal::linesPushed, this, &TerminalItem::onLinesPushed);
    connect(m_pty, &PtyTerminal::scrollbackChanged, this, [this]() {
        m_scrollOffset = std::clamp(m_scrollOffset, 0, m_pty->scrollbackCount());
        emit scrollChanged();
    });
    connect(m_pty, &PtyTerminal::titleChanged, this, &TerminalItem::titleChanged);
    connect(m_pty, &PtyTerminal::modesChanged, this, [this]() {
        setAcceptHoverEvents(m_pty->mouseMode() == VTERM_PROP_MOUSE_MOVE);
        emit modesChanged();
    });
    connect(m_pty, &PtyTerminal::bell, this, &TerminalItem::bellRang);
    connect(m_pty, &PtyTerminal::finished, this, &TerminalItem::onFinished);

    updateFontMetrics();
}

TerminalItem::~TerminalItem() = default;

// ---------------------------------------------------------------------------
// Properties
// ---------------------------------------------------------------------------

void TerminalItem::setCommand(const QString &cmd) {
    if (cmd == m_command) return;
    m_command = cmd;
    emit commandChanged();
}

void TerminalItem::setWorkingDirectory(const QString &dir) {
    if (dir == m_workDir) return;
    m_workDir = dir;
    emit workingDirectoryChanged();
}

void TerminalItem::setAutoStart(bool on) {
    if (on == m_autoStart) return;
    m_autoStart = on;
    emit autoStartChanged();
}

void TerminalItem::setFontSize(qreal pt) {
    if (!std::isfinite(pt)) return;
    pt = std::clamp(std::round(pt * 2.0) / 2.0, kMinFontSize, kMaxFontSize);
    if (qFuzzyCompare(pt, m_fontSize)) return;
    m_fontSize = pt;
    updateFontMetrics();
    emit fontSizeChanged();
    scheduleResize();
    update();
}

void TerminalItem::setFontFamily(const QString &family) {
    if (family.isEmpty() || family == m_fontFamily) return;
    m_fontFamily = family;
    updateFontMetrics();
    emit fontFamilyChanged();
    scheduleResize();
    update();
}

void TerminalItem::setBackgroundOpacity(qreal a) {
    a = std::clamp(a, 0.0, 1.0);
    if (qFuzzyCompare(a, m_bgOpacity)) return;
    m_bgOpacity = a;
    emit backgroundOpacityChanged();
    update();
}

QObject *TerminalItem::colorScheme() const { return m_theme.data(); }

void TerminalItem::setColorScheme(QObject *scheme) {
    auto *pal = qobject_cast<ThemePalette *>(scheme);
    if (pal == m_theme.data()) return;
    if (m_theme) disconnect(m_theme.data(), nullptr, this, nullptr);
    m_theme = pal;
    if (m_theme) connect(m_theme.data(), &ThemePalette::changed, this, &TerminalItem::applyPalette);
    applyPalette();
    emit colorSchemeChanged();
}

void TerminalItem::applyPalette() {
    if (!m_theme) return;
    const FootColors &f = m_theme->foot();
    m_pty->setPalette(f.ansi, f.foreground, f.background);
    m_selBg = rgbOf(f.selectionBg);
    m_selFg = rgbOf(f.selectionFg);
    m_cursorColor = rgbOf(f.cursorBg);
    update();
}

void TerminalItem::setScrollOffset(int lines) {
    lines = std::clamp(lines, 0, m_pty->altScreen() ? 0 : m_pty->scrollbackCount());
    if (lines == m_scrollOffset) return;
    m_scrollOffset = lines;
    emit scrollChanged();
    update();
}

// ---------------------------------------------------------------------------
// Metrics & geometry
// ---------------------------------------------------------------------------

void TerminalItem::updateFontMetrics() {
    m_font = QFont(m_fontFamily);
    m_font.setPointSizeF(m_fontSize);
    m_font.setStyleHint(QFont::Monospace, QFont::PreferAntialias);
    m_font.setFixedPitch(true);
    m_font.setKerning(false);
    m_font.setHintingPreference(QFont::PreferVerticalHinting);  // crisp baselines, unhinted advances
    m_fontBold = m_font;
    m_fontBold.setWeight(QFont::Bold);
    m_fontItalic = m_font;
    m_fontItalic.setItalic(true);
    m_fontBoldItalic = m_fontBold;
    m_fontBoldItalic.setItalic(true);

    const qreal dpr = window() ? window()->effectiveDevicePixelRatio() : qApp->devicePixelRatio();
    const QFontMetricsF fm(m_font);
    m_cellW = std::max<qreal>(1.0, fm.horizontalAdvance(QLatin1Char('M')));
    m_cellH = std::max<qreal>(1.0, std::ceil(fm.height() * dpr) / dpr);
    m_ascent = snap(fm.ascent() + (m_cellH - fm.height()) / 2.0, dpr);
    emit gridChanged();
}

QSize TerminalItem::gridForSize(const QSizeF &size) const {
    const int cols = std::max(2, static_cast<int>(std::floor((size.width() - 2.0 * m_padX) / m_cellW)));
    const int rows = std::max(2, static_cast<int>(std::floor((size.height() - 2.0 * m_padY) / m_cellH)));
    return {cols, rows};
}

void TerminalItem::scheduleResize() { m_resizeTimer->start(); }

void TerminalItem::applyPendingResize() {
    m_resizeTimer->stop();
    if (width() <= 0 || height() <= 0) return;
    const QSize g = gridForSize(size());
    const qreal dpr = window() ? window()->effectiveDevicePixelRatio() : 1.0;
    m_pty->resize(g.height(), g.width(), static_cast<int>(g.width() * m_cellW * dpr),
                  static_cast<int>(g.height() * m_cellH * dpr));
    m_scrollOffset = std::clamp(m_scrollOffset, 0, m_pty->scrollbackCount());
    emit gridChanged();
    emit scrollChanged();
    update();
}

void TerminalItem::geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry) {
    QQuickPaintedItem::geometryChange(newGeometry, oldGeometry);
    if (newGeometry.size() != oldGeometry.size()) scheduleResize();
}

void TerminalItem::itemChange(ItemChange change, const ItemChangeData &value) {
    QQuickPaintedItem::itemChange(change, value);
    if (change == ItemSceneChange || change == ItemDevicePixelRatioHasChanged) {
        updateFontMetrics();
        scheduleResize();
    }
}

void TerminalItem::componentComplete() {
    QQuickPaintedItem::componentComplete();
    if (m_autoStart) QTimer::singleShot(0, this, [this]() { start(); });
}

// ---------------------------------------------------------------------------
// Process control
// ---------------------------------------------------------------------------

bool TerminalItem::start() {
    if (m_pty->isRunning()) return true;
    QString program;
    QStringList args;
    if (m_command.trimmed().isEmpty()) {
        program = qEnvironmentVariable("SHELL");
        if (program.isEmpty() || !QFileInfo(program).isExecutable())
            program = QFileInfo(QStringLiteral("/bin/bash")).isExecutable() ? QStringLiteral("/bin/bash") : QStringLiteral("/bin/sh");
        args << QStringLiteral("-l");
    } else {
        args = QProcess::splitCommand(m_command);
        if (args.isEmpty()) return false;
        program = args.takeFirst();
    }
    const QString wd = m_workDir.isEmpty() ? QDir::homePath() : m_workDir;
    if (width() > 0 && height() > 0) {
        const QSize g = gridForSize(size());
        m_pty->resize(g.height(), g.width());
    }
    QString err;
    const bool ok = m_pty->start(program, args, wd, &err);
    if (!ok) m_pty->feed(QByteArrayLiteral("\r\n\x1b[31m") + err.toUtf8() + QByteArrayLiteral("\x1b[0m\r\n"));
    m_started = true;
    emit runningChanged();
    emit gridChanged();
    return ok;
}

void TerminalItem::restart() {
    if (m_pty->isRunning()) m_pty->terminate();
    m_pty->feed(QByteArrayLiteral("\x1b[0m\r\n"));
    scrollToBottom();
    start();
}

void TerminalItem::onFinished(int code) {
    m_pty->feed(QByteArrayLiteral("\r\n\x1b[0;90m[process exited") +
                (code >= 0 ? QByteArrayLiteral(" with code ") + QByteArray::number(code) : QByteArray()) +
                QByteArrayLiteral(" \xe2\x80\x94 press Enter to restart]\x1b[0m\r\n"));
    emit runningChanged();
}

void TerminalItem::onLinesPushed(int count) {
    if (m_scrollOffset > 0) m_scrollOffset = std::clamp(m_scrollOffset + count, 0, m_pty->scrollbackCount());
    emit scrollChanged();
}

// ---------------------------------------------------------------------------
// Actions
// ---------------------------------------------------------------------------

void TerminalItem::zoomIn() { setFontSize(m_fontSize + kZoomStep); }
void TerminalItem::zoomOut() { setFontSize(m_fontSize - kZoomStep); }
void TerminalItem::resetZoom() { setFontSize(kDefaultFontSize); }

void TerminalItem::copySelection() {
    if (!m_hasSelection) return;
    QGuiApplication::clipboard()->setText(selectedText(), QClipboard::Clipboard);
}

void TerminalItem::pasteClipboard() { pasteText(QGuiApplication::clipboard()->text(QClipboard::Clipboard)); }

void TerminalItem::pasteText(const QString &text) {
    if (text.isEmpty()) return;
    m_pty->paste(text);
    scrollToBottom();
    kick();
}

void TerminalItem::sendText(const QString &text) {
    m_pty->sendText(text);
    scrollToBottom();
    kick();
}

void TerminalItem::sendShiftEnter() {
    m_pty->writeRaw(PtyTerminal::shiftReturnSequence());
    scrollToBottom();
    kick();
}

void TerminalItem::clearTerminal() {
    clearSelection();
    m_pty->clearScrollback();
    scrollToBottom();
    if (m_pty->isRunning() && !m_pty->altScreen()) m_pty->writeRaw(QByteArrayLiteral("\x0c"));  // Ctrl+L: shell redraws
    update();
}

void TerminalItem::scrollBy(int lines) { setScrollOffset(m_scrollOffset + lines); }
void TerminalItem::scrollToBottom() { setScrollOffset(0); }

void TerminalItem::clearSelection() {
    if (!m_hasSelection && !m_selecting) return;
    m_hasSelection = false;
    m_selecting = false;
    emit selectionChanged();
    update();
}

void TerminalItem::focusTerminal() { forceActiveFocus(Qt::OtherFocusReason); }

QString TerminalItem::selectedText() const {
    if (!m_hasSelection) return {};
    return m_pty->textRange(m_selStart.line, m_selStart.col, m_selEnd.line, m_selEnd.col);
}

void TerminalItem::kick() {
    m_lastInput.restart();
    m_blinkOn = true;
    if (m_focused) m_blinkTimer->start();
    update();
}

// ---------------------------------------------------------------------------
// Painting
// ---------------------------------------------------------------------------

void TerminalItem::paint(QPainter *p) {
    const qreal dpr = window() ? window()->effectiveDevicePixelRatio() : 1.0;
    const QRectF bounds = boundingRect();
    const uint32_t defBg = m_pty->defaultBackground();
    QColor bg = rgbOf(defBg);
    bg.setAlphaF(static_cast<float>(m_bgOpacity));
    p->setCompositionMode(QPainter::CompositionMode_Source);
    p->fillRect(bounds, bg);
    p->setCompositionMode(QPainter::CompositionMode_SourceOver);
    p->setRenderHint(QPainter::TextAntialiasing, true);
    p->setRenderHint(QPainter::Antialiasing, false);

    const int rows = m_pty->rows();
    const int cols = m_pty->cols();
    const qint64 top = topLine();
    const bool screenReverse = m_pty->reverseVideo();
    const qreal lightW = std::max(1.0 / dpr, snap(m_cellW * 0.095, dpr));
    const qreal heavyW = std::max(2.0 / dpr, snap(lightW * 2.0, dpr));
    const qreal ulThick = std::max(1.0 / dpr, snap(m_cellH * 0.055, dpr));

    struct Resolved {
        TermCell cell;
        QRgb fg;
        QRgb bg;
        bool paintBg;
    };
    std::vector<Resolved> line(static_cast<size_t>(cols));

    auto cellX = [&](int c) { return snap(m_padX + c * m_cellW, dpr); };

    auto drawProcedural = [&](char32_t ch, const QRectF &r, const QColor &fg) {
        const qreal cx = snap(r.center().x(), dpr);
        const qreal cy = snap(r.center().y(), dpr);
        if (const BoxSpec *b = findBox(ch)) {
            auto seg = [&](int w, bool horizontal, bool positive) {
                if (!w) return;
                const qreal t = (w == 2) ? heavyW : lightW;
                if (horizontal) {
                    const qreal x0 = positive ? cx - t / 2 : r.left();
                    const qreal x1 = positive ? r.right() : cx + t / 2;
                    p->fillRect(QRectF(x0, cy - t / 2, x1 - x0, t), fg);
                } else {
                    const qreal y0 = positive ? cy - t / 2 : r.top();
                    const qreal y1 = positive ? r.bottom() : cy + t / 2;
                    p->fillRect(QRectF(cx - t / 2, y0, t, y1 - y0), fg);
                }
            };
            seg(b->left, true, false);
            seg(b->right, true, true);
            seg(b->up, false, false);
            seg(b->down, false, true);
            return;
        }
        if (ch >= 0x256D && ch <= 0x2570) {  // ╭ ╮ ╯ ╰ rounded corners
            QPainterPath path;
            const QPointF c(cx, cy);
            const QPointF left(r.left(), cy), right(r.right(), cy), up(cx, r.top()), down(cx, r.bottom());
            switch (ch) {
            case 0x256D: path.moveTo(down); path.quadTo(c, right); break;
            case 0x256E: path.moveTo(down); path.quadTo(c, left); break;
            case 0x256F: path.moveTo(up); path.quadTo(c, left); break;
            default: path.moveTo(up); path.quadTo(c, right); break;
            }
            p->save();
            p->setRenderHint(QPainter::Antialiasing, true);
            QPen pen(fg, lightW);
            pen.setCapStyle(Qt::FlatCap);
            p->setPen(pen);
            p->setBrush(Qt::NoBrush);
            p->drawPath(path);
            p->restore();
            return;
        }
        // Block elements U+2580..U+2593
        const qreal w = r.width(), h = r.height();
        auto fillFrac = [&](qreal x0, qreal y0, qreal x1, qreal y1, qreal alpha = 1.0) {
            QColor c = fg;
            c.setAlphaF(static_cast<float>(c.alphaF() * alpha));
            p->fillRect(QRectF(snap(r.left() + x0 * w, dpr), snap(r.top() + y0 * h, dpr),
                               snap((x1 - x0) * w, dpr), snap((y1 - y0) * h, dpr)), c);
        };
        if (ch == 0x2580) fillFrac(0, 0, 1, 0.5);
        else if (ch >= 0x2581 && ch <= 0x2588) fillFrac(0, 1.0 - (ch - 0x2580) / 8.0, 1, 1);
        else if (ch >= 0x2589 && ch <= 0x258F) fillFrac(0, 0, (0x2590 - ch) / 8.0, 1);
        else if (ch == 0x2590) fillFrac(0.5, 0, 1, 1);
        else if (ch >= 0x2591 && ch <= 0x2593) fillFrac(0, 0, 1, 1, (ch - 0x2590) * 0.25);
    };

    for (int r = 0; r < rows; ++r) {
        const qint64 g = top + r;
        const qreal y = snap(m_padY + r * m_cellH, dpr);
        const qreal yNext = snap(m_padY + (r + 1) * m_cellH, dpr);

        for (int c = 0; c < cols; ++c) {
            Resolved &rc = line[static_cast<size_t>(c)];
            rc.cell = m_pty->cellAtGlobal(g, c);
            uint32_t fg = m_pty->resolveColor(rc.cell.fg, true);
            uint32_t bgc = m_pty->resolveColor(rc.cell.bg, false);
            bool paintBg = rc.cell.bg != color::kDefault;
            bool rev = (rc.cell.attrs & AttrReverse) != 0;
            if (screenReverse) rev = !rev;
            if (rev) {
                std::swap(fg, bgc);
                paintBg = true;
            }
            QRgb fgq = 0xFF000000u | fg;
            QRgb bgq = 0xFF000000u | bgc;
            if (inSelection(g, c)) {
                fgq = m_selFg.rgb();
                bgq = m_selBg.rgb();
                paintBg = true;
            }
            if (rc.cell.attrs & AttrConceal) fgq = bgq;
            rc.fg = fgq;
            rc.bg = bgq;
            rc.paintBg = paintBg;
        }

        // Pass 1: background runs
        for (int c = 0; c < cols;) {
            const Resolved &rc = line[static_cast<size_t>(c)];
            if (!rc.paintBg) { ++c; continue; }
            int e = c + 1;
            while (e < cols && line[static_cast<size_t>(e)].paintBg && line[static_cast<size_t>(e)].bg == rc.bg) ++e;
            p->fillRect(QRectF(cellX(c), y, cellX(e) - cellX(c), yNext - y), QColor::fromRgb(rc.bg));
            c = e;
        }

        // Pass 2: glyph runs
        QString run;
        int runStart = 0;
        QRgb runFg = 0;
        uint8_t runAttrs = 0;
        auto flush = [&](int endCol) {
            if (run.isEmpty()) return;
            const bool bold = runAttrs & AttrBold, italic = runAttrs & AttrItalic;
            p->setFont(bold ? (italic ? m_fontBoldItalic : m_fontBold) : (italic ? m_fontItalic : m_font));
            p->setPen(QColor::fromRgb(runFg));
            p->drawText(QPointF(cellX(runStart), y + m_ascent), run);
            if (runAttrs & (AttrUnderline | AttrDoubleUnderline)) {
                const qreal uy = snap(y + m_ascent + ulThick * 1.5, dpr);
                p->fillRect(QRectF(cellX(runStart), uy, cellX(endCol) - cellX(runStart), ulThick), QColor::fromRgb(runFg));
                if (runAttrs & AttrDoubleUnderline)
                    p->fillRect(QRectF(cellX(runStart), uy + ulThick * 2, cellX(endCol) - cellX(runStart), ulThick), QColor::fromRgb(runFg));
            }
            if (runAttrs & AttrStrike) {
                const qreal sy = snap(y + m_ascent * 0.62, dpr);
                p->fillRect(QRectF(cellX(runStart), sy, cellX(endCol) - cellX(runStart), ulThick), QColor::fromRgb(runFg));
            }
            run.clear();
        };

        for (int c = 0; c < cols; ++c) {
            const Resolved &rc = line[static_cast<size_t>(c)];
            const char32_t ch = rc.cell.ch;
            const uint8_t attrs = rc.cell.attrs & (AttrBold | AttrItalic | AttrUnderline | AttrDoubleUnderline | AttrStrike);
            if (ch == 0 || ch == U' ') {
                if (!run.isEmpty() && rc.fg == runFg && attrs == runAttrs) run.append(QLatin1Char(' '));
                else {
                    flush(c);
                    if (attrs & (AttrUnderline | AttrDoubleUnderline | AttrStrike)) {  // underline spans blanks
                        runStart = c; runFg = rc.fg; runAttrs = attrs; run.append(QLatin1Char(' '));
                    }
                }
                continue;
            }
            const int span = rc.cell.width == 2 ? 2 : 1;
            if (isProcedural(ch)) {
                flush(c);
                drawProcedural(ch, QRectF(cellX(c), y, cellX(c + span) - cellX(c), yNext - y), QColor::fromRgb(rc.fg));
                c += span - 1;
                continue;
            }
            if (span == 2 || needsSoloDraw(ch)) {
                flush(c);
                runStart = c; runFg = rc.fg; runAttrs = attrs;
                run = QString::fromUcs4(&ch, 1);
                flush(c + span);
                c += span - 1;
                continue;
            }
            if (run.isEmpty() || rc.fg != runFg || attrs != runAttrs) {
                flush(c);
                runStart = c;
                runFg = rc.fg;
                runAttrs = attrs;
            }
            run.append(QString::fromUcs4(&ch, 1));
        }
        flush(cols);
    }

    // Cursor
    const qint64 cursorLine = m_pty->historyBase() + m_pty->cursorRow();
    const int vr = static_cast<int>(cursorLine - top);
    if (m_pty->cursorVisible() && vr >= 0 && vr < rows && m_pty->cursorCol() < cols) {
        const int cc = m_pty->cursorCol();
        const TermCell under = m_pty->cellAtGlobal(cursorLine, cc);
        const int span = under.width == 2 ? 2 : 1;
        const QRectF cr(cellX(cc), snap(m_padY + vr * m_cellH, dpr), cellX(cc + span) - cellX(cc),
                        snap(m_padY + (vr + 1) * m_cellH, dpr) - snap(m_padY + vr * m_cellH, dpr));
        if (!m_focused) {
            p->setPen(QPen(m_cursorColor, 1.0 / dpr * 2));
            p->setBrush(Qt::NoBrush);
            p->drawRect(cr.adjusted(1.0 / dpr, 1.0 / dpr, -1.0 / dpr, -1.0 / dpr));
        } else if (m_blinkOn) {
            const int shape = m_pty->cursorShape();
            if (shape == VTERM_PROP_CURSORSHAPE_UNDERLINE) {
                p->fillRect(QRectF(cr.left(), cr.bottom() - ulThick * 2, cr.width(), ulThick * 2), m_cursorColor);
            } else if (shape == VTERM_PROP_CURSORSHAPE_BAR_LEFT) {
                p->fillRect(QRectF(cr.left(), cr.top(), std::max(2.0 / dpr, lightW * 1.5), cr.height()), m_cursorColor);
            } else {
                p->fillRect(cr, m_cursorColor);
                if (under.ch != 0 && under.ch != U' ') {
                    const char32_t ch = under.ch;
                    QColor txt = rgbOf(m_pty->resolveColor(under.bg, false));
                    if (isProcedural(ch)) drawProcedural(ch, cr, txt);
                    else {
                        p->setFont((under.attrs & AttrBold) ? m_fontBold : m_font);
                        p->setPen(txt);
                        p->drawText(QPointF(cr.left(), cr.top() + m_ascent), QString::fromUcs4(&ch, 1));
                    }
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Keyboard & IME
// ---------------------------------------------------------------------------

void TerminalItem::keyPressEvent(QKeyEvent *e) {
    const int key = e->key();
    const Qt::KeyboardModifiers mods = e->modifiers() & (Qt::ShiftModifier | Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier);
    const bool ctrl = mods & Qt::ControlModifier;
    const bool shift = mods & Qt::ShiftModifier;

    if (key == Qt::Key_Shift || key == Qt::Key_Control || key == Qt::Key_Alt || key == Qt::Key_Meta ||
        key == Qt::Key_Super_L || key == Qt::Key_Super_R || key == Qt::Key_AltGr || key == Qt::Key_CapsLock) {
        e->ignore();
        return;
    }
    if (mods & Qt::MetaModifier) {  // Super combos belong to Hyprland
        e->ignore();
        return;
    }
    e->accept();

    // Console-level shortcuts first.
    if (ctrl && shift && key == Qt::Key_C) { copySelection(); return; }
    if (ctrl && shift && key == Qt::Key_V) { pasteClipboard(); return; }
    if (shift && !ctrl && key == Qt::Key_Insert) { pasteClipboard(); return; }
    if (ctrl && (key == Qt::Key_Equal || key == Qt::Key_Plus)) { zoomIn(); return; }
    if (ctrl && (key == Qt::Key_Minus || key == Qt::Key_Underscore) && !shift) { zoomOut(); return; }
    if (ctrl && key == Qt::Key_0) { resetZoom(); return; }
    if (shift && !ctrl && !m_pty->altScreen()) {
        if (key == Qt::Key_PageUp) { scrollBy(std::max(1, m_pty->rows() - 2)); return; }
        if (key == Qt::Key_PageDown) { scrollBy(-std::max(1, m_pty->rows() - 2)); return; }
        if (key == Qt::Key_Home) { setScrollOffset(m_pty->scrollbackCount()); return; }
        if (key == Qt::Key_End) { scrollToBottom(); return; }
    }

    if (!m_pty->isRunning()) {
        if (key == Qt::Key_Return || key == Qt::Key_Enter) restart();
        return;
    }

    if (m_hasSelection) clearSelection();
    stopKinetic();
    m_pty->sendKey(key, mods, e->text());
    scrollToBottom();
    kick();
}

void TerminalItem::inputMethodEvent(QInputMethodEvent *e) {
    if (!e->commitString().isEmpty() && m_pty->isRunning()) {
        m_pty->sendText(e->commitString());
        scrollToBottom();
        kick();
    }
    e->accept();
}

QVariant TerminalItem::inputMethodQuery(Qt::InputMethodQuery query) const {
    switch (query) {
    case Qt::ImEnabled: return true;
    case Qt::ImHints: return static_cast<int>(Qt::ImhNoPredictiveText | Qt::ImhNoAutoUppercase | Qt::ImhPreferLatin);
    case Qt::ImCursorRectangle: {
        const int vr = static_cast<int>(m_pty->historyBase() + m_pty->cursorRow() - topLine());
        return QRectF(m_padX + m_pty->cursorCol() * m_cellW, m_padY + vr * m_cellH, m_cellW, m_cellH);
    }
    case Qt::ImFont: return m_font;
    default: return QQuickPaintedItem::inputMethodQuery(query);
    }
}

void TerminalItem::focusInEvent(QFocusEvent *e) {
    QQuickPaintedItem::focusInEvent(e);
    m_focused = true;
    m_pty->focusChanged(true);
    kick();
}

void TerminalItem::focusOutEvent(QFocusEvent *e) {
    QQuickPaintedItem::focusOutEvent(e);
    m_focused = false;
    m_blinkTimer->stop();
    m_blinkOn = true;
    m_pty->focusChanged(false);
    update();
}

// ---------------------------------------------------------------------------
// Mouse
// ---------------------------------------------------------------------------

TerminalItem::GridPos TerminalItem::boundaryAt(const QPointF &p) const {
    const int cols = m_pty->cols(), rows = m_pty->rows();
    const int col = std::clamp(static_cast<int>(std::lround((p.x() - m_padX) / m_cellW)), 0, cols);
    const int row = std::clamp(static_cast<int>(std::floor((p.y() - m_padY) / m_cellH)), 0, rows - 1);
    return {topLine() + row, col};
}

QPoint TerminalItem::cellAt(const QPointF &p) const {
    const int col = std::clamp(static_cast<int>(std::floor((p.x() - m_padX) / m_cellW)), 0, m_pty->cols() - 1);
    const int row = std::clamp(static_cast<int>(std::floor((p.y() - m_padY) / m_cellH)), 0, m_pty->rows() - 1);
    return {col, row};
}

bool TerminalItem::inSelection(qint64 line, int col) const {
    if (!m_hasSelection) return false;
    const GridPos p {line, col};
    return !(p < m_selStart) && p < m_selEnd;
}

void TerminalItem::selectWordAt(const GridPos &pos) {
    const int cols = m_pty->cols();
    const int c = std::clamp(pos.col, 0, cols - 1);
    if (!isWordChar(m_pty->cellAtGlobal(pos.line, c).ch)) return;
    int s = c, e = c + 1;
    while (s > 0 && isWordChar(m_pty->cellAtGlobal(pos.line, s - 1).ch)) --s;
    while (e < cols && isWordChar(m_pty->cellAtGlobal(pos.line, e).ch)) ++e;
    m_selStart = {pos.line, s};
    m_selEnd = {pos.line, e};
    m_hasSelection = true;
    emit selectionChanged();
    if (QGuiApplication::clipboard()->supportsSelection())
        QGuiApplication::clipboard()->setText(selectedText(), QClipboard::Selection);
    update();
}

bool TerminalItem::forwardMouse(Qt::KeyboardModifiers mods) const {
    return m_pty->isRunning() && m_pty->mouseMode() != VTERM_PROP_MOUSE_NONE && !(mods & Qt::ShiftModifier);
}

int TerminalItem::qtButtonToVTerm(Qt::MouseButton b) const {
    switch (b) {
    case Qt::LeftButton: return 1;
    case Qt::MiddleButton: return 2;
    case Qt::RightButton: return 3;
    default: return 0;
    }
}

void TerminalItem::mousePressEvent(QMouseEvent *e) {
    forceActiveFocus(Qt::MouseFocusReason);
    stopKinetic();
    e->accept();
    const auto mods = e->modifiers();
    if (forwardMouse(mods)) {
        const int btn = qtButtonToVTerm(e->button());
        if (btn) {
            const QPoint c = cellAt(e->position());
            m_pty->mouseMove(c.y(), c.x(), mods);
            m_pty->mouseButton(btn, true, mods);
            m_mouseForwarding = true;
        }
        return;
    }
    if (e->button() == Qt::MiddleButton) {
        const QString sel = QGuiApplication::clipboard()->text(QClipboard::Selection);
        pasteText(sel.isEmpty() ? selectedText() : sel);
        return;
    }
    if (e->button() != Qt::LeftButton) return;
    if (m_hasSelection) {
        m_hasSelection = false;
        emit selectionChanged();
        update();
    }
    m_selAnchor = boundaryAt(e->position());
    m_selStart = m_selEnd = m_selAnchor;
    m_selecting = true;
}

void TerminalItem::mouseMoveEvent(QMouseEvent *e) {
    e->accept();
    if (m_mouseForwarding) {
        if (m_pty->mouseMode() >= VTERM_PROP_MOUSE_DRAG) {
            const QPoint c = cellAt(e->position());
            m_pty->mouseMove(c.y(), c.x(), e->modifiers());
        }
        return;
    }
    if (!m_selecting) return;
    if (e->position().y() < 0) scrollBy(1);
    else if (e->position().y() > height()) scrollBy(-1);
    const GridPos p = boundaryAt(e->position());
    m_selStart = std::min(m_selAnchor, p);
    m_selEnd = std::max(m_selAnchor, p);
    const bool has = !(m_selStart == m_selEnd);
    if (has != m_hasSelection) {
        m_hasSelection = has;
        emit selectionChanged();
    }
    update();
}

void TerminalItem::mouseReleaseEvent(QMouseEvent *e) {
    e->accept();
    if (m_mouseForwarding) {
        const int btn = qtButtonToVTerm(e->button());
        if (btn) m_pty->mouseButton(btn, false, e->modifiers());
        m_mouseForwarding = false;
        return;
    }
    if (m_selecting) {
        m_selecting = false;
        if (m_hasSelection && QGuiApplication::clipboard()->supportsSelection())
            QGuiApplication::clipboard()->setText(selectedText(), QClipboard::Selection);
    }
}

void TerminalItem::mouseDoubleClickEvent(QMouseEvent *e) {
    e->accept();
    if (forwardMouse(e->modifiers())) {
        mousePressEvent(e);
        return;
    }
    if (e->button() != Qt::LeftButton) return;
    m_selecting = false;
    const QPoint c = cellAt(e->position());
    selectWordAt({topLine() + c.y(), c.x()});
}

void TerminalItem::hoverMoveEvent(QHoverEvent *e) {
    if (m_pty->mouseMode() == VTERM_PROP_MOUSE_MOVE) {
        const QPoint c = cellAt(e->position());
        m_pty->mouseMove(c.y(), c.x(), e->modifiers());
    }
    e->accept();
}

void TerminalItem::scrollLinesOrKeys(int lines) {
    if (lines == 0) return;
    if (m_pty->altScreen()) {
        // Full-screen TUIs: deliver as wheel buttons if they listen, else arrow keys
        // (alternate-scroll), so a finger drag scrolls less/vim/agy naturally.
        const int n = std::min(std::abs(lines), 12);
        for (int i = 0; i < n; ++i) {
            if (m_pty->mouseMode() != VTERM_PROP_MOUSE_NONE) {
                m_pty->mouseButton(lines > 0 ? 4 : 5, true, Qt::NoModifier);
            } else {
                m_pty->sendKey(lines > 0 ? Qt::Key_Up : Qt::Key_Down, Qt::NoModifier, QString());
            }
        }
        return;
    }
    scrollBy(lines);
}

void TerminalItem::wheelEvent(QWheelEvent *e) {
    e->accept();
    stopKinetic();
    if (!e->pixelDelta().isNull()) m_wheelAccum += e->pixelDelta().y() / m_cellH;
    else m_wheelAccum += e->angleDelta().y() / 120.0 * 3.0;
    const int n = static_cast<int>(m_wheelAccum);
    m_wheelAccum -= n;
    scrollLinesOrKeys(n);
}

// ---------------------------------------------------------------------------
// Touch: single-finger scrollback drag + kinetic flick, two-finger pinch zoom
// ---------------------------------------------------------------------------

void TerminalItem::touchEvent(QTouchEvent *e) {
    const auto &pts = e->points();
    e->accept();

    if (e->type() == QEvent::TouchCancel) {
        m_touchId = -1;
        m_pinching = false;
        m_touchDragging = false;
        return;
    }

    if (pts.size() >= 2 && e->type() != QEvent::TouchEnd) {
        const qreal dist = QLineF(pts[0].position(), pts[1].position()).length();
        if (!m_pinching) {
            m_pinching = true;
            m_touchDragging = false;
            stopKinetic();
            m_pinchStartDist = std::max<qreal>(1.0, dist);
            m_pinchStartFont = m_fontSize;
        } else if (m_pinchStartDist > 24.0) {
            setFontSize(m_pinchStartFont * dist / m_pinchStartDist);
        }
        return;
    }

    if (e->type() == QEvent::TouchBegin) {
        stopKinetic();
        const auto &pt = pts.first();
        m_touchId = pt.id();
        m_touchStart = m_touchLast = pt.position();
        m_touchDragging = false;
        m_touchAccum = 0.0;
        m_velocity = 0.0;
        m_touchClock.start();
        return;
    }

    const QEventPoint *pt = nullptr;
    for (const auto &p : pts)
        if (p.id() == m_touchId) pt = &p;

    if (e->type() == QEvent::TouchUpdate) {
        if (m_pinching || !pt) return;
        const QPointF pos = pt->position();
        if (!m_touchDragging && QLineF(pos, m_touchStart).length() > 10.0) {
            m_touchDragging = true;
            m_touchLast = pos;
            m_touchClock.restart();
            return;
        }
        if (m_touchDragging) {
            const qreal dy = pos.y() - m_touchLast.y();
            m_touchLast = pos;
            m_touchAccum += dy / m_cellH;
            const int lines = static_cast<int>(m_touchAccum);
            m_touchAccum -= lines;
            scrollLinesOrKeys(lines);
            const qreal dt = std::max<qint64>(1, m_touchClock.restart()) / 1000.0;
            const qreal inst = (dy / m_cellH) / dt;
            m_velocity = 0.65 * inst + 0.35 * m_velocity;
        }
        return;
    }

    if (e->type() == QEvent::TouchEnd) {
        if (m_pinching) {
            m_pinching = false;
            m_touchId = -1;
            return;
        }
        if (!m_touchDragging) {
            // Tap: focus the terminal; TUIs with mouse reporting receive a click.
            forceActiveFocus(Qt::MouseFocusReason);
            if (m_pty->mouseMode() != VTERM_PROP_MOUSE_NONE && pt) {
                const QPoint c = cellAt(pt->position());
                m_pty->mouseMove(c.y(), c.x(), Qt::NoModifier);
                m_pty->mouseButton(1, true, Qt::NoModifier);
                m_pty->mouseButton(1, false, Qt::NoModifier);
            }
        } else if (std::abs(m_velocity) > 6.0 && m_touchClock.elapsed() < 80) {
            m_kineticAccum = 0.0;
            m_kineticClock.start();
            m_kineticTimer->start();
        }
        m_touchDragging = false;
        m_touchId = -1;
    }
}

void TerminalItem::kineticStep() {
    const qreal dt = std::max<qint64>(1, m_kineticClock.restart()) / 1000.0;
    m_kineticAccum += m_velocity * dt;
    const int lines = static_cast<int>(m_kineticAccum);
    m_kineticAccum -= lines;
    const int before = m_scrollOffset;
    scrollLinesOrKeys(lines);
    m_velocity *= std::exp(-3.2 * dt);  // ~1 s exponential glide
    const bool pinned = !m_pty->altScreen() && lines != 0 && before == m_scrollOffset;
    if (std::abs(m_velocity) < 2.0 || pinned) stopKinetic();
}

void TerminalItem::stopKinetic() {
    m_kineticTimer->stop();
    m_velocity = 0.0;
}

}  // namespace console
