#include "LyricsView.h"

#include "lyrics/LyricsPainter.h"

#include <QMouseEvent>
#include <QPainter>

LyricsView::LyricsView(QWidget* parent)
    : QWidget(parent)
{
    setAttribute(Qt::WA_OpaquePaintEvent);
    setCursor(Qt::BlankCursor);
    setFocusPolicy(Qt::NoFocus);
}

void LyricsView::setFrame(const QImage& frame)
{
    m_frame = frame;
    if (isVisible())
        update();
}

void LyricsView::setModernLyrics(std::shared_ptr<const lyrics::ModernLyrics> lyrics)
{
    // A new song (or none) starts from its beginning: never painted at the
    // previous song's position.
    m_modern = std::move(lyrics);
    m_pages.clear();
    m_positionMs = 0;
    if (isVisible())
        update();
}

void LyricsView::setPosition(qint64 positionMs)
{
    if (positionMs == m_positionMs)
        return;
    m_positionMs = positionMs;
    if (m_modern && isVisible())
        update();
}

void LyricsView::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    if (m_modern) {
        lyrics::paintLyrics(painter, QRectF(rect()), *m_modern, m_positionMs, {}, &m_pages);
        return;
    }
    painter.fillRect(rect(), Qt::black);
    if (m_frame.isNull())
        return;

    // Scale to fit while keeping the CDG aspect ratio. Nearest-neighbour
    // scaling keeps the blocky CDG text sharp.
    const QSize target = m_frame.size().scaled(size(), Qt::KeepAspectRatio);
    const QRect area(QPoint((width() - target.width()) / 2, (height() - target.height()) / 2), target);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
    painter.drawImage(area, m_frame);
}

void LyricsView::mousePressEvent(QMouseEvent* event)
{
    event->accept();
    emit controlsRequested();
}
