#pragma once

#include "cdg/CdgDecoder.h"
#include "lyrics/LyricsPainter.h"
#include "lyrics/ModernLyrics.h"
#include "maker/KaraokeProject.h"

#include <QImage>
#include <QWidget>

// The Song Maker editor's preview of what Frankie will see (see
// docs/design/v0.2.0-modern-karaoke.md, stage D): the modern lyrics or the
// CD+G, made from the project as it is now, at the editor's position. Times
// are song times; the MP3's start-up delay is applied as the player meets
// it, so what is shown is exactly what the exported song will show.
class SongPreview : public QWidget {
    Q_OBJECT

public:
    enum class Mode { Modern, Cdg };

    explicit SongPreview(QWidget* parent = nullptr);

    // Makes the preview again from the project (after every change).
    void setProject(const maker::KaraokeProject& project);
    void clear();
    void setMode(Mode mode);
    Mode mode() const { return m_mode; }
    void setPosition(qint64 songMs);
    qint64 position() const { return m_songMs; }

    // For tests: the picture shown now.
    QImage grabbed();

    QSize sizeHint() const override { return {320, 200}; }
    QSize minimumSizeHint() const override { return {160, 100}; }

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    qint64 playerMs() const;
    void rebuild();

    Mode m_mode = Mode::Modern;
    qint64 m_songMs = 0;
    bool m_hasLyrics = false;
    bool m_stale = false;           // the project changed: checked again when next shown
    bool m_modernStale = false;     // each kind is made only when it is shown
    bool m_cdgStale = false;
    maker::KaraokeProject m_project;  // every line with its time (once checked)
    QString m_why;                  // why there is nothing to show
    lyrics::ModernLyrics m_modern;
    lyrics::PageCache m_pages;
    cdg::CdgDecoder m_cdg;
    QImage m_cdgImage;
    std::uint64_t m_cdgRevision = ~std::uint64_t(0);
};
