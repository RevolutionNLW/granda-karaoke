#pragma once

#include "maker/KaraokeProject.h"
#include "maker/ReviewFlags.h"
#include "maker/Waveform.h"

#include <QWidget>

#include <memory>

// The Song Maker editor's timeline (see docs/design/v0.2.0-modern-karaoke.md,
// stage D): the music's outline with its beats and bars, the instrumental
// sections, the lyric lines and their words, the count-in dots and where
// the music is playing. Click to go to a moment (a line: to its start);
// drag a line, its start or end, a word's start or a count-in; Shift-drag
// to choose a part to play over and over; scroll, and Ctrl (Cmd) + scroll
// or the zoom buttons to see more or less. Drags only ask for a change
// (signals); the editor makes it (undoably) and the timeline shows it.
class SongTimeline : public QWidget {
    Q_OBJECT

public:
    enum class Lane { Ruler, Sections, Wave, Lines, Words, CountIns };

    explicit SongTimeline(QWidget* parent = nullptr);

    // What is shown (not owned; must outlive the timeline or be cleared).
    void setProject(const maker::KaraokeProject* project);
    void projectChanged();
    void setWaveform(std::shared_ptr<const maker::Waveform> waveform);
    // What to check (stage E): a mark on each flagged line, singing without
    // words shaded.
    void setFlags(const QList<maker::ReviewFlag>& flags);

    // The playhead; `follow`: keep it in view (while playing).
    void setPosition(qint64 ms, bool follow = false);
    qint64 position() const { return m_positionMs; }
    void setLoop(qint64 fromMs, qint64 toMs);
    bool showsLoop() const { return m_loopTo > m_loopFrom; }
    void setSelectedLine(int line);
    int selectedLine() const { return m_selectedLine; }

    double msPerPixel() const { return m_msPerPixel; }
    void setMsPerPixel(double msPerPixel, qint64 keepMs = -1);
    void zoomIn();
    void zoomOut();
    qint64 viewStartMs() const { return m_viewStartMs; }
    qint64 visibleMs() const;
    qint64 durationMs() const;
    void setViewStartMs(qint64 ms);
    // Scrolls just enough to show this moment.
    void showTime(qint64 ms);
    // Fits fromMs..toMs to the width (now, or when the timeline is laid out).
    void showSpan(qint64 fromMs, qint64 toMs);

    qint64 timeAt(double x) const;
    double xAt(qint64 ms) const;
    QRectF laneRect(Lane lane) const;

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

signals:
    void seekRequested(qint64 ms);
    void lineSelected(int line);
    void lineMoved(int line, qint64 startMs);
    void lineStartDragged(int line, qint64 ms);
    void lineEndDragged(int line, qint64 ms);
    void wordStartDragged(int line, int word, qint64 ms);
    // The first dot dragged to a new time (the editor works out how many dots).
    void countInStartDragged(int countIn, qint64 firstDotMs);
    void loopChosen(qint64 fromMs, qint64 toMs);
    // Right click (or Ctrl-click): what is there (-1: nothing).
    void menuRequested(const QPoint& globalPos, qint64 ms, int line, int countIn);
    void viewChanged();

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void changeEvent(QEvent* event) override;

private:
    struct Drag {
        enum class Kind { None, Seek, Loop, Line, LineStart, LineEnd, Word, CountIn };
        Kind kind = Kind::None;
        int index = -1;
        int word = -1;
        double pressX = 0;
        qint64 originMs = 0;  // the time being dragged, when pressed
        qint64 nowMs = 0;     // where it is now
        bool moved = false;
    };
    Drag hit(const QPointF& at) const;
    int lineAt(qint64 ms) const;
    int countInAt(double x) const;
    void clampView();
    // A line's times as shown (moved while it is being dragged).
    std::pair<qint64, qint64> shownLine(int index) const;

    const maker::KaraokeProject* m_project = nullptr;
    std::shared_ptr<const maker::Waveform> m_waveform;
    QList<maker::ReviewFlag> m_flags;
    qint64 m_positionMs = 0;
    qint64 m_loopFrom = 0;
    qint64 m_loopTo = 0;
    int m_selectedLine = -1;
    double m_msPerPixel = 20;
    qint64 m_viewStartMs = 0;
    Drag m_drag;
    // A span fitted to the width (kept on resizing until zoomed or scrolled).
    std::pair<qint64, qint64> m_fitSpan{-1, -1};
};
