#pragma once

#include "lyrics/LyricsPainter.h"
#include "lyrics/ModernLyrics.h"

#include <QImage>
#include <QWidget>

#include <memory>

// Child page displaying CDG lyrics; page selection never affects playback.
class LyricsView : public QWidget {
    Q_OBJECT

public:
    explicit LyricsView(QWidget* parent = nullptr);

    void setFrame(const QImage& frame);
    const QImage& frame() const { return m_frame; }
    // Modern lyrics, painted at the window's own resolution from the audio
    // position (the same clock as the CD+G); null: the CD+G frame is shown.
    void setModernLyrics(std::shared_ptr<const lyrics::ModernLyrics> lyrics);
    void setPosition(qint64 positionMs);
    bool showsModernLyrics() const { return m_modern != nullptr; }
    qint64 positionMs() const { return m_positionMs; }

signals:
    void controlsRequested();

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;

private:
    QImage m_frame;
    std::shared_ptr<const lyrics::ModernLyrics> m_modern;
    qint64 m_positionMs = 0;
    lyrics::PageCache m_pages;
};
