// aletheion-console — bare-metal PTY + libvterm terminal engine.
//
// One forkpty() child, one non-blocking master fd watched by QSocketNotifier
// (zero polling threads), libvterm as the VT/xterm state machine, and a
// fixed-capacity ring buffer for scrollback. The engine is UI-agnostic: the
// TerminalItem renders it, the tests drive it directly.
#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include <array>
#include <cstdint>
#include <sys/types.h>
#include <vector>

extern "C" {
#include <vterm.h>
}

class QSocketNotifier;
class QTimer;

namespace console {

// Colour encoding used by TermCell: resolved against the live palette at paint
// time, so an Omarchy theme switch recolours both screen and scrollback.
namespace color {
inline constexpr uint32_t kDefault = 0u;
inline constexpr uint32_t kIndexedTag = 0x01000000u;
inline constexpr uint32_t kRgbTag = 0x02000000u;
inline constexpr uint32_t kTagMask = 0xFF000000u;
inline constexpr uint32_t indexed(uint8_t idx) { return kIndexedTag | idx; }
inline constexpr uint32_t rgb(uint8_t r, uint8_t g, uint8_t b) {
    return kRgbTag | (uint32_t(r) << 16) | (uint32_t(g) << 8) | uint32_t(b);
}
}  // namespace color

enum CellAttr : uint8_t {
    AttrBold = 1u << 0,
    AttrItalic = 1u << 1,
    AttrUnderline = 1u << 2,
    AttrStrike = 1u << 3,
    AttrReverse = 1u << 4,
    AttrConceal = 1u << 5,
    AttrBlink = 1u << 6,
    AttrDoubleUnderline = 1u << 7,
};

// 16-byte compact cell. ch == 0 is an empty cell; width 0 marks the trailing
// half of a double-width glyph.
struct TermCell {
    char32_t ch = 0;
    uint32_t fg = color::kDefault;
    uint32_t bg = color::kDefault;
    uint8_t width = 1;
    uint8_t attrs = 0;
    uint16_t reserved = 0;

    bool operator==(const TermCell &o) const = default;
};
static_assert(sizeof(TermCell) == 16, "TermCell must stay 16 bytes");

using TermLine = std::vector<TermCell>;

// Fixed-capacity scrollback ring: O(1) push/pop, oldest line evicted on overflow.
class ScrollbackRing {
public:
    explicit ScrollbackRing(int capacity = 10000);

    void push(TermLine line);
    bool popNewest(TermLine *out);
    void clear();
    void setCapacity(int capacity);

    int size() const { return m_count; }
    int capacity() const { return static_cast<int>(m_slots.size()); }
    // index 0 = oldest retained line, size()-1 = newest.
    const TermLine &line(int index) const;

private:
    std::vector<TermLine> m_slots;
    int m_head = 0;  // slot of the oldest line
    int m_count = 0;
};

class PtyTerminal : public QObject {
    Q_OBJECT

public:
    static constexpr int kDefaultScrollback = 10000;

    explicit PtyTerminal(int rows = 24, int cols = 80, QObject *parent = nullptr);
    ~PtyTerminal() override;

    PtyTerminal(const PtyTerminal &) = delete;
    PtyTerminal &operator=(const PtyTerminal &) = delete;

    // --- process -----------------------------------------------------------
    bool start(const QString &program, const QStringList &args, const QString &workDir,
               QString *errorOut = nullptr);
    void terminate();
    bool isRunning() const { return m_pid > 0; }
    pid_t pid() const { return m_pid; }
    int masterFd() const { return m_master; }
    int lastExitCode() const { return m_lastExitCode; }

    // --- geometry ----------------------------------------------------------
    // Resizes libvterm (reflowing text) and pushes TIOCSWINSZ to the PTY,
    // which makes the kernel deliver SIGWINCH to the foreground job.
    void resize(int rows, int cols, int pixelWidth = 0, int pixelHeight = 0);
    int rows() const { return m_rows; }
    int cols() const { return m_cols; }
    bool queryKernelWinsize(int *rowsOut, int *colsOut) const;

    // --- input (host -> child) ----------------------------------------------
    // Pure encoder: returns the exact bytes a key press produces given the
    // current terminal modes (DECCKM etc.) without writing anything.
    QByteArray encodeKey(int qtKey, Qt::KeyboardModifiers mods, const QString &text);
    void sendKey(int qtKey, Qt::KeyboardModifiers mods, const QString &text);
    void sendText(const QString &text);
    void paste(const QString &text);
    void writeRaw(const QByteArray &bytes);
    void mouseMove(int row, int col, Qt::KeyboardModifiers mods);
    void mouseButton(int button, bool pressed, Qt::KeyboardModifiers mods);
    void focusChanged(bool focused);

    static QByteArray shiftReturnSequence() { return QByteArrayLiteral("\x1b[13;2u"); }
    static QString sanitizePaste(const QString &text);

    // --- output (child -> host) ---------------------------------------------
    // Feeds bytes into libvterm exactly as if they had arrived from the PTY.
    void feed(const QByteArray &bytes);

    // --- screen model -------------------------------------------------------
    // Global line numbering: screen row r has global line historyBase() + r,
    // scrollback index i has global line historyBase() - scrollbackCount() + i.
    qint64 historyBase() const { return m_totalPushed; }
    int scrollbackCount() const { return m_scrollback.size(); }
    int scrollbackCapacity() const { return m_scrollback.capacity(); }
    void setScrollbackCapacity(int lines);
    void clearScrollback();
    const ScrollbackRing &scrollback() const { return m_scrollback; }

    TermCell screenCell(int row, int col) const;
    TermCell cellAtGlobal(qint64 globalLine, int col) const;
    QString lineText(qint64 globalLine) const;
    QString screenText() const;
    QString textRange(qint64 startLine, int startCol, qint64 endLine, int endCol) const;

    int cursorRow() const { return m_cursorRow; }
    int cursorCol() const { return m_cursorCol; }
    bool cursorVisible() const { return m_cursorVisible; }
    bool cursorBlink() const { return m_cursorBlink; }
    int cursorShape() const { return m_cursorShape; }
    bool altScreen() const { return m_altScreen; }
    int mouseMode() const { return m_mouseMode; }
    bool reverseVideo() const { return m_reverseVideo; }
    QString title() const { return m_title; }

    // --- palette ------------------------------------------------------------
    void setPalette(const std::array<uint32_t, 16> &ansi, uint32_t defaultFg, uint32_t defaultBg);
    uint32_t resolveColor(uint32_t encoded, bool foreground) const;  // -> 0xRRGGBB
    uint32_t defaultForeground() const { return m_defaultFg; }
    uint32_t defaultBackground() const { return m_defaultBg; }

signals:
    void contentChanged();
    void cursorChanged();
    void linesPushed(int count);
    void scrollbackChanged();
    void titleChanged(const QString &title);
    void modesChanged();
    void bell();
    void finished(int exitCode);

private:
    // libvterm trampolines
    static int cbDamage(VTermRect rect, void *user);
    static int cbMoveRect(VTermRect dest, VTermRect src, void *user);
    static int cbMoveCursor(VTermPos pos, VTermPos oldpos, int visible, void *user);
    static int cbSetTermProp(VTermProp prop, VTermValue *val, void *user);
    static int cbBell(void *user);
    static int cbSbPushLine(int cols, const VTermScreenCell *cells, void *user);
    static int cbSbPopLine(int cols, VTermScreenCell *cells, void *user);
    static int cbSbClear(void *user);
    static void cbOutput(const char *s, size_t len, void *user);

    TermCell fromVTerm(const VTermScreenCell &c) const;
    VTermScreenCell toVTerm(const TermCell &c) const;
    void onReadable();
    void onWritable();
    void writeToPty(const char *data, size_t len);
    void handleChildGone();
    void reapChild(bool force);
    void closeMaster();
    void flushDamage();
    void rebuildPalette();

    VTerm *m_vt = nullptr;
    VTermScreen *m_screen = nullptr;
    VTermState *m_state = nullptr;

    int m_rows;
    int m_cols;
    int m_master = -1;
    pid_t m_pid = -1;
    int m_lastExitCode = -1;
    QSocketNotifier *m_readNotifier = nullptr;
    QSocketNotifier *m_writeNotifier = nullptr;
    QTimer *m_reapTimer = nullptr;
    int m_reapAttempts = 0;
    QByteArray m_pendingWrite;

    bool m_capturing = false;
    QByteArray m_capture;

    ScrollbackRing m_scrollback;
    qint64 m_totalPushed = 0;
    int m_pendingPushed = 0;
    bool m_damaged = false;

    int m_cursorRow = 0;
    int m_cursorCol = 0;
    bool m_cursorVisible = true;
    bool m_cursorBlink = true;
    int m_cursorShape = VTERM_PROP_CURSORSHAPE_BLOCK;
    bool m_altScreen = false;
    int m_mouseMode = VTERM_PROP_MOUSE_NONE;
    bool m_reverseVideo = false;
    bool m_focusReport = false;
    QString m_title;
    QByteArray m_titleAccum;

    std::array<uint32_t, 256> m_palette {};
    std::array<uint32_t, 16> m_ansi {};
    uint32_t m_defaultFg = 0xd7ecff;
    uint32_t m_defaultBg = 0x081527;
};

}  // namespace console
