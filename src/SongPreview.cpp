#include "SongPreview.h"

#include "lyrics/LyricsPainter.h"
#include "maker/PlaybackLyrics.h"

#include <QPainter>

#include <algorithm>
#include <vector>

SongPreview::SongPreview(QWidget* parent)
    : QWidget(parent)
{
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setAccessibleName(tr("Lyrics preview"));
    m_why = tr("No lyrics yet");
}

void SongPreview::setProject(const maker::KaraokeProject& project)
{
    m_project = project;
    m_stale = true;
    update();
}

void SongPreview::clear()
{
    m_project = {};
    m_hasLyrics = false;
    m_stale = m_modernStale = m_cdgStale = false;
    m_modern = {};
    m_pages.clear();
    m_cdg.clear();
    m_cdgImage = {};
    m_why = tr("No lyrics yet");
    update();
}

void SongPreview::setMode(Mode mode)
{
    if (mode == m_mode)
        return;
    m_mode = mode;
    m_cdgRevision = ~std::uint64_t(0);
    update();
}

void SongPreview::setPosition(qint64 songMs)
{
    if (songMs == m_songMs)
        return;
    m_songMs = songMs;
    update();
}

qint64 SongPreview::playerMs() const
{
    // The player's clock is the MP3's: the song's time plus its start-up delay.
    return m_songMs + maker::kMp3LyricsOffsetMs;
}

void SongPreview::rebuild()
{
    if (m_stale) {
        m_stale = false;
        m_hasLyrics = false;
        if (m_project.lyrics.lines.isEmpty()) {
            m_why = tr("No lyrics yet");
            return;
        }
        QString error;
        if (!maker::completeTimes(m_project.lyrics, &error)) {
            m_why = tr("Every line needs a time before the lyrics can be shown (%1)").arg(error);
            return;
        }
        m_hasLyrics = true;
        m_modernStale = m_cdgStale = true;
    }
    if (!m_hasLyrics)
        return;
    // Only what is shown: the CD+G (the slower) is not made again on every
    // change while the modern lyrics are being looked at.
    if (m_mode == Mode::Modern && m_modernStale) {
        m_modern = maker::modernLyricsFor(m_project, {}, {});
        m_pages.clear();
        m_modernStale = false;
    } else if (m_mode == Mode::Cdg && m_cdgStale) {
        const QByteArray cdg = maker::cdgFor(m_project);
        m_cdg.setData(std::vector<std::uint8_t>(cdg.begin(), cdg.end()));
        m_cdgRevision = ~std::uint64_t(0);
        m_cdgStale = false;
    }
}

void SongPreview::paintEvent(QPaintEvent*)
{
    rebuild();  // nothing to do unless the project or the mode changed
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);
    p.setRenderHint(QPainter::SmoothPixmapTransform, m_mode == Mode::Modern);
    // 16:9, centred, black around it.
    p.fillRect(rect(), Qt::black);
    QRectF area(0, 0, width(), width() * 9.0 / 16);
    if (area.height() > height())
        area = QRectF(0, 0, height() * 16.0 / 9, height());
    area.moveCenter(QRectF(rect()).center());
    if (!m_hasLyrics) {
        p.setPen(QColor(0xc8, 0xc8, 0xc8));
        p.drawText(area.adjusted(12, 12, -12, -12), Qt::AlignCenter | Qt::TextWordWrap, m_why);
        return;
    }
    if (m_mode == Mode::Modern) {
        lyrics::paintLyrics(p, area, m_modern, playerMs(), {}, &m_pages);
        return;
    }
    // CD+G: decoded at the player's time, shown as Frankie's player does
    // (4:3 inside the area, pixels kept square).
    m_cdg.advanceTo(playerMs());
    if (m_cdg.revision() != m_cdgRevision || m_cdgImage.isNull()) {
        if (m_cdgImage.isNull())
            m_cdgImage = QImage(cdg::CdgDecoder::kWidth, cdg::CdgDecoder::kHeight, QImage::Format_RGB32);
        m_cdg.renderArgb32(reinterpret_cast<std::uint32_t*>(m_cdgImage.bits()),
                           static_cast<int>(m_cdgImage.bytesPerLine() / 4));
        m_cdgRevision = m_cdg.revision();
    }
    QRectF picture(0, 0, area.height() * 4.0 / 3, area.height());
    if (picture.width() > area.width())
        picture = QRectF(0, 0, area.width(), area.width() * 3.0 / 4);
    picture.moveCenter(area.center());
    p.drawImage(picture, m_cdgImage);
}

QImage SongPreview::grabbed()
{
    return grab().toImage();
}
