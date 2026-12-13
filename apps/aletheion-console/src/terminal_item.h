// aletheion-console — Qt Quick terminal surface.
//
// Renders a PtyTerminal grid with QPainter into a HiDPI texture that the Qt
// Quick scene graph composites on the GPU; handles keyboard (incl. CSI-u
// Shift+Return), clipboard, mouse selection, wheel and native single-finger
// touch scrollback drag with kinetic flick, plus two-finger pinch zoom.
#pragma once

#include <QColor>
#include <QElapsedTimer>
#include <QFont>
#include <QPointF>
#include <QPointer>
#include <QQuickPaintedItem>

#include "pty_terminal.h"

class QTimer;

namespace console {

class ThemePalette;

class TerminalItem : public QQuickPaintedItem {
    Q_OBJECT
    Q_PROPERTY(QString command READ command WRITE setCommand NOTIFY commandChanged)
    Q_PROPERTY(QString workingDirectory READ workingDirectory WRITE setWorkingDirectory NOTIFY workingDirectoryChanged)
    Q_PROPERTY(bool autoStart READ autoStart WRITE setAutoStart NOTIFY autoStartChanged)
    Q_PROPERTY(qreal fontSize READ fontSize WRITE setFontSize NOTIFY fontSizeChanged)
    Q_PROPERTY(QString fontFamily READ fontFamily WRITE setFontFamily NOTIFY fontFamilyChanged)
    Q_PROPERTY(qreal backgroundOpacity READ backgroundOpacity WRITE setBackgroundOpacity NOTIFY backgroundOpacityChanged)
    Q_PROPERTY(QObject *colorScheme READ colorScheme WRITE setColorScheme NOTIFY colorSchemeChanged)
    Q_PROPERTY(int columns READ columns NOTIFY gridChanged)
    Q_PROPERTY(int rows READ rows NOTIFY gridChanged)
    Q_PROPERTY(qreal cellWidth READ cellWidth NOTIFY gridChanged)
    Q_PROPERTY(qreal cellHeight READ cellHeight NOTIFY gridChanged)
    Q_PROPERTY(int scrollOffset READ scrollOffset WRITE setScrollOffset NOTIFY scrollChanged)
    Q_PROPERTY(int scrollbackLines READ scrollbackLines NOTIFY scrollChanged)
    Q_PROPERTY(int scrollbackCapacity READ scrollbackCapacity NOTIFY scrollChanged)
    Q_PROPERTY(bool running READ running NOTIFY runningChanged)
    Q_PROPERTY(int exitCode READ exitCode NOTIFY runningChanged)
    Q_PROPERTY(QString title READ title NOTIFY titleChanged)
    Q_PROPERTY(bool hasSelection READ hasSelection NOTIFY selectionChanged)
    Q_PROPERTY(bool altScreen READ altScreen NOTIFY modesChanged)

public:
    static constexpr qreal kDefaultFontSize = 11.5;
    static constexpr qreal kMinFontSize = 7.0;
    static constexpr qreal kMaxFontSize = 32.0;
    static constexpr qreal kZoomStep = 0.5;

    explicit TerminalItem(QQuickItem *parent = nullptr);
    ~TerminalItem() override;

    void paint(QPainter *painter) override;

    QString command() const { return m_command; }
    void setCommand(const QString &cmd);
    QString workingDirectory() const { return m_workDir; }
    void setWorkingDirectory(const QString &dir);
    bool autoStart() const { return m_autoStart; }
    void setAutoStart(bool on);
    qreal fontSize() const { return m_fontSize; }
    void setFontSize(qreal pt);
    QString fontFamily() const { return m_fontFamily; }
    void setFontFamily(const QString &family);
    qreal backgroundOpacity() const { return m_bgOpacity; }
    void setBackgroundOpacity(qreal a);
    QObject *colorScheme() const;
    void setColorScheme(QObject *scheme);

    int columns() const { return m_pty->cols(); }
    int rows() const { return m_pty->rows(); }
    qreal cellWidth() const { return m_cellW; }
    qreal cellHeight() const { return m_cellH; }
    int scrollOffset() const { return m_scrollOffset; }
    void setScrollOffset(int lines);
    int scrollbackLines() const { return m_pty->scrollbackCount(); }
    int scrollbackCapacity() const { return m_pty->scrollbackCapacity(); }
    bool running() const { return m_pty->isRunning(); }
    int exitCode() const { return m_pty->lastExitCode(); }
    QString title() const { return m_pty->title(); }
    bool hasSelection() const { return m_hasSelection; }
    bool altScreen() const { return m_pty->altScreen(); }

    PtyTerminal *engine() const { return m_pty; }

    // Grid that fits a given logical size at the current font (pure; used by tests too).
    QSize gridForSize(const QSizeF &size) const;

    Q_INVOKABLE bool start();
    Q_INVOKABLE void restart();
    Q_INVOKABLE void zoomIn();
    Q_INVOKABLE void zoomOut();
    Q_INVOKABLE void resetZoom();
    Q_INVOKABLE void copySelection();
    Q_INVOKABLE void pasteClipboard();
    Q_INVOKABLE void pasteText(const QString &text);
    Q_INVOKABLE void sendText(const QString &text);
    Q_INVOKABLE void sendShiftEnter();
    Q_INVOKABLE void clearTerminal();
    Q_INVOKABLE void scrollBy(int lines);
    Q_INVOKABLE void scrollToBottom();
    Q_INVOKABLE void clearSelection();
    Q_INVOKABLE void focusTerminal();
    Q_INVOKABLE QString selectedText() const;
    Q_INVOKABLE void applyPendingResize();

signals:
    void commandChanged();
    void workingDirectoryChanged();
    void autoStartChanged();
    void fontSizeChanged();
    void fontFamilyChanged();
    void backgroundOpacityChanged();
    void colorSchemeChanged();
    void gridChanged();
    void scrollChanged();
    void runningChanged();
    void titleChanged();
    void selectionChanged();
    void modesChanged();
    void bellRang();

protected:
    void componentComplete() override;
    void geometryChange(const QRectF &newGeometry, const QRectF &oldGeometry) override;
    void itemChange(ItemChange change, const ItemChangeData &value) override;
    void keyPressEvent(QKeyEvent *event) override;
    void inputMethodEvent(QInputMethodEvent *event) override;
    QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;
    void focusInEvent(QFocusEvent *event) override;
    void focusOutEvent(QFocusEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void hoverMoveEvent(QHoverEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void touchEvent(QTouchEvent *event) override;

private:
    struct GridPos {
        qint64 line = 0;
        int col = 0;
        bool operator<(const GridPos &o) const { return line != o.line ? line < o.line : col < o.col; }
        bool operator==(const GridPos &o) const = default;
    };

    void updateFontMetrics();
    void scheduleResize();
    void applyPalette();
    void onLinesPushed(int count);
    void onFinished(int code);
    void kick();  // reset cursor blink phase
    qint64 topLine() const { return m_pty->historyBase() - m_scrollOffset; }
    GridPos boundaryAt(const QPointF &p) const;  // nearest cell boundary (selection)
    QPoint cellAt(const QPointF &p) const;        // cell containing point (mouse reporting)
    bool inSelection(qint64 line, int col) const;
    void selectWordAt(const GridPos &p);
    bool forwardMouse(Qt::KeyboardModifiers mods) const;
    int qtButtonToVTerm(Qt::MouseButton b) const;
    void scrollLinesOrKeys(int lines);
    void kineticStep();
    void stopKinetic();

    PtyTerminal *m_pty = nullptr;
    QPointer<ThemePalette> m_theme;

    QString m_command;
    QString m_workDir;
    bool m_autoStart = true;
    bool m_started = false;
    qreal m_fontSize = kDefaultFontSize;
    QString m_fontFamily = QStringLiteral("JetBrainsMono Nerd Font");
    qreal m_bgOpacity = 0.98;

    QFont m_font, m_fontBold, m_fontItalic, m_fontBoldItalic;
    qreal m_cellW = 9.0;
    qreal m_cellH = 18.0;
    qreal m_ascent = 14.0;
    qreal m_padX = 10.0;
    qreal m_padY = 6.0;

    QColor m_selBg = QColor(0x12, 0x3a, 0x5e);
    QColor m_selFg = QColor(0xee, 0xf7, 0xff);
    QColor m_cursorColor = QColor(0xee, 0xf7, 0xff);

    int m_scrollOffset = 0;
    QTimer *m_resizeTimer = nullptr;
    QTimer *m_blinkTimer = nullptr;
    QElapsedTimer m_lastInput;
    bool m_blinkOn = true;
    bool m_focused = false;

    bool m_hasSelection = false;
    bool m_selecting = false;
    GridPos m_selAnchor, m_selStart, m_selEnd;
    bool m_mouseForwarding = false;

    // touch
    int m_touchId = -1;
    QPointF m_touchStart, m_touchLast;
    bool m_touchDragging = false;
    qreal m_touchAccum = 0.0;
    qreal m_velocity = 0.0;  // lines / second, positive = towards history
    QElapsedTimer m_touchClock;
    QTimer *m_kineticTimer = nullptr;
    QElapsedTimer m_kineticClock;
    qreal m_kineticAccum = 0.0;
    bool m_pinching = false;
    qreal m_pinchStartDist = 0.0;
    qreal m_pinchStartFont = kDefaultFontSize;
    qreal m_wheelAccum = 0.0;
};

}  // namespace console
