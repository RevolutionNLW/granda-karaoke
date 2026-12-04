#include "SongTimeline.h"

#include <QContextMenuEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>

using maker::KaraokeProject;

namespace {

constexpr double kMinMsPerPixel = 1;
constexpr double kMaxMsPerPixel = 600;
constexpr double kEdgeGrabPx = 6;
constexpr double kDragStartPx = 3;

QString clockText(qint64 ms, bool tenths)
{
    const qint64 s = ms / 1000;
    QString text = QStringLiteral("%1:%2").arg(s / 60).arg(s % 60, 2, 10, QLatin1Char('0'));
    if (tenths)
        text += QStringLiteral(".%1").arg((ms % 1000) / 100);
    return text;
}

} // namespace

SongTimeline::SongTimeline(QWidget* parent)
    : QWidget(parent)
{
    setMouseTracking(true);
    setFocusPolicy(Qt::ClickFocus);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setAccessibleName(tr("Song timeline"));
    setToolTip(tr("Click to go to a moment. Drag a line, its edges, a word or the count-in dots to move "
                  "them. Shift-drag to choose a part to play again and again. Ctrl-scroll to zoom."));
}

void SongTimeline::setProject(const KaraokeProject* project)
{
    m_project = project;
    m_drag = {};
    if (m_project && m_selectedLine >= int(m_project->lyrics.lines.size()))
        m_selectedLine = -1;
    clampView();
    update();
}

void SongTimeline::projectChanged()
{
    if (m_project && m_selectedLine >= int(m_project->lyrics.lines.size()))
        m_selectedLine = int(m_project->lyrics.lines.size()) - 1;
    clampView();
    update();
}

void SongTimeline::setWaveform(std::shared_ptr<const maker::Waveform> waveform)
{
    m_waveform = std::move(waveform);
    clampView();
    update();
}

void SongTimeline::setPosition(qint64 ms, bool follow)
{
    if (ms == m_positionMs)
        return;
    m_positionMs = ms;
    if (follow && m_drag.kind == Drag::Kind::None) {
        const qint64 visible = visibleMs();
        if (ms < m_viewStartMs || ms > m_viewStartMs + visible * 9 / 10)
            setViewStartMs(ms - visible / 10);
    }
    update();
}

void SongTimeline::setLoop(qint64 fromMs, qint64 toMs)
{
    m_loopFrom = fromMs;
    m_loopTo = toMs;
    update();
}

void SongTimeline::setFlags(const QList<maker::ReviewFlag>& flags)
{
    m_flags = flags;
    update();
}

void SongTimeline::setSelectedLine(int line)
{
    if (line == m_selectedLine)
        return;
    m_selectedLine = line;
    if (m_project && line >= 0 && line < int(m_project->lyrics.lines.size())) {
        const auto& l = m_project->lyrics.lines[line];
        if (l.startMs >= 0) {
            showTime(l.startMs);
            if (l.endMs > l.startMs)
                showTime(l.endMs);
            showTime(l.startMs);
        }
    }
    update();
}

qint64 SongTimeline::durationMs() const
{
    qint64 d = 0;
    if (m_project)
        d = m_project->lyrics.durationMs;
    if (m_waveform)
        d = std::max(d, m_waveform->durationMs());
    return std::max<qint64>(d, 1000);
}

qint64 SongTimeline::visibleMs() const
{
    return qint64(std::max(1, width()) * m_msPerPixel);
}

void SongTimeline::setMsPerPixel(double msPerPixel, qint64 keepMs)
{
    const double most = std::max(kMinMsPerPixel * 4, std::min(kMaxMsPerPixel, double(durationMs()) / std::max(1, width())));
    msPerPixel = std::clamp(msPerPixel, kMinMsPerPixel, std::max(kMinMsPerPixel, most));
    if (keepMs < 0)
        keepMs = m_viewStartMs + visibleMs() / 2;
    const double keepX = xAt(keepMs);
    m_msPerPixel = msPerPixel;
    m_viewStartMs = keepMs - qint64(keepX * m_msPerPixel);
    clampView();
    update();
    emit viewChanged();
}

void SongTimeline::zoomIn()
{
    m_fitSpan = {-1, -1};
    const bool playheadShown = m_positionMs >= m_viewStartMs && m_positionMs <= m_viewStartMs + visibleMs();
    setMsPerPixel(m_msPerPixel / 1.6, playheadShown ? m_positionMs : -1);
}

void SongTimeline::zoomOut()
{
    m_fitSpan = {-1, -1};
    const bool playheadShown = m_positionMs >= m_viewStartMs && m_positionMs <= m_viewStartMs + visibleMs();
    setMsPerPixel(m_msPerPixel * 1.6, playheadShown ? m_positionMs : -1);
}

void SongTimeline::setViewStartMs(qint64 ms)
{
    const qint64 before = m_viewStartMs;
    m_viewStartMs = ms;
    clampView();
    if (m_viewStartMs != before) {
        update();
        emit viewChanged();
    }
}

void SongTimeline::showTime(qint64 ms)
{
    const qint64 visible = visibleMs();
    const qint64 margin = visible / 20;
    if (ms < m_viewStartMs + margin)
        setViewStartMs(ms - margin);
    else if (ms > m_viewStartMs + visible - margin)
        setViewStartMs(ms - visible + margin);
}

void SongTimeline::showSpan(qint64 fromMs, qint64 toMs)
{
    if (toMs <= fromMs)
        return;
    m_fitSpan = {fromMs, toMs};
    if (width() < 50)
        return;  // when laid out
    m_msPerPixel = std::clamp(double(toMs - fromMs) / width(), kMinMsPerPixel, kMaxMsPerPixel);
    m_viewStartMs = fromMs;
    clampView();
    update();
    emit viewChanged();
}

void SongTimeline::clampView()
{
    const qint64 most = std::max<qint64>(0, durationMs() - visibleMs() / 2);
    m_viewStartMs = std::clamp<qint64>(m_viewStartMs, -visibleMs() / 20, most);
}

qint64 SongTimeline::timeAt(double x) const
{
    return m_viewStartMs + qint64(std::llround(x * m_msPerPixel));
}

double SongTimeline::xAt(qint64 ms) const
{
    return double(ms - m_viewStartMs) / m_msPerPixel;
}

QRectF SongTimeline::laneRect(Lane lane) const
{
    const int h = fontMetrics().height();
    const double heights[] = {double(h + 4), double(h), double(h * 2), double(h + 8), double(h + 4), double(h)};
    double y = 0;
    const int index = int(lane);
    for (int i = 0; i < index; ++i)
        y += heights[i];
    return QRectF(0, y, width(), heights[index]);
}

QSize SongTimeline::sizeHint() const
{
    const QRectF last = laneRect(Lane::CountIns);
    return QSize(600, int(std::ceil(last.bottom())) + 1);
}

QSize SongTimeline::minimumSizeHint() const
{
    return QSize(200, sizeHint().height());
}

std::pair<qint64, qint64> SongTimeline::shownLine(int index) const
{
    const auto& line = m_project->lyrics.lines[index];
    qint64 start = line.startMs;
    qint64 end = line.endMs;
    if (m_drag.moved && m_drag.index == index) {
        switch (m_drag.kind) {
        case Drag::Kind::Line:
            end += m_drag.nowMs - start;
            start = m_drag.nowMs;
            break;
        case Drag::Kind::LineStart:
            start = std::min(m_drag.nowMs, end - 1);
            break;
        case Drag::Kind::LineEnd:
            end = std::max(m_drag.nowMs, start + 1);
            break;
        default:
            break;
        }
    }
    return {start, end};
}

void SongTimeline::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, false);
    const QPalette pal = palette();
    const QColor base = pal.color(QPalette::Base);
    const QColor text = pal.color(QPalette::Text);
    const QColor mid = pal.color(QPalette::Mid);
    const QColor accent = pal.color(QPalette::Highlight);
    p.fillRect(rect(), base);

    const qint64 viewEnd = m_viewStartMs + visibleMs();
    const QRectF ruler = laneRect(Lane::Ruler);
    const QRectF sections = laneRect(Lane::Sections);
    const QRectF wave = laneRect(Lane::Wave);
    const QRectF lines = laneRect(Lane::Lines);
    const QRectF words = laneRect(Lane::Words);
    const QRectF countIns = laneRect(Lane::CountIns);

    // Beyond the end of the song.
    const double endX = xAt(durationMs());
    if (endX < width())
        p.fillRect(QRectF(endX, 0, width() - endX, height()), pal.color(QPalette::AlternateBase));

    // The part played over and over.
    if (m_loopTo > m_loopFrom) {
        QColor loop = accent;
        loop.setAlpha(40);
        p.fillRect(QRectF(xAt(m_loopFrom), ruler.bottom(), xAt(m_loopTo) - xAt(m_loopFrom), height()), loop);
    }

    // The beat grid (bars stronger).
    if (m_project && m_project->timing.hasGrid()) {
        const auto& timing = m_project->timing;
        const double first = std::floor(timing.beatAt(std::max<qint64>(0, m_viewStartMs)));
        const double last = std::ceil(timing.beatAt(viewEnd));
        const double beatPx = (timing.msAt(first + 1) - timing.msAt(first)) / m_msPerPixel;
        QColor beatColour = mid;
        beatColour.setAlpha(70);
        QColor barColour = mid;
        barColour.setAlpha(170);
        if (last - first < 4000) {
            for (double b = first; b <= last; b += 1) {
                const int beat = int(b);
                const bool bar = timing.isDownbeat(beat);
                if (!bar && beatPx < 5)
                    continue;
                const qint64 ms = timing.msAt(b);
                if (ms < 0 || ms > durationMs())
                    continue;
                const double x = std::round(xAt(ms)) + 0.5;
                p.setPen(bar ? barColour : beatColour);
                p.drawLine(QPointF(x, ruler.bottom()), QPointF(x, countIns.bottom()));
            }
        }
    }

    // The ruler.
    p.setPen(text);
    {
        static const qint64 steps[] = {100, 250, 500, 1000, 2000, 5000, 10000, 15000, 30000, 60000, 120000};
        const int labelPx = fontMetrics().horizontalAdvance(QStringLiteral("00:00.0")) + 16;
        qint64 step = steps[std::size(steps) - 1];
        for (qint64 s : steps) {
            if (s / m_msPerPixel >= labelPx) {
                step = s;
                break;
            }
        }
        const bool tenths = step < 1000;
        for (qint64 t = std::max<qint64>(0, m_viewStartMs / step * step); t <= viewEnd; t += step) {
            const double x = std::round(xAt(t)) + 0.5;
            p.drawLine(QPointF(x, ruler.bottom() - 4), QPointF(x, ruler.bottom()));
            p.drawText(QRectF(x + 3, ruler.top(), labelPx, ruler.height() - 2), Qt::AlignLeft | Qt::AlignVCenter,
                       clockText(t, tenths));
        }
        p.setPen(mid);
        p.drawLine(QPointF(0, ruler.bottom() - 0.5), QPointF(width(), ruler.bottom() - 0.5));
    }

    // Sections.
    if (m_project) {
        for (const auto& section : m_project->sections) {
            if (section.endMs < m_viewStartMs || section.startMs > viewEnd)
                continue;
            const QRectF r(xAt(section.startMs), sections.top() + 1, xAt(section.endMs) - xAt(section.startMs),
                           sections.height() - 2);
            QColor fill = section.kind == QLatin1String("instrumental") ? QColor(120, 160, 220) : QColor(200, 160, 90);
            fill.setAlpha(110);
            p.fillRect(r, fill);
            p.setPen(text);
            p.drawText(r.adjusted(4, 0, -2, 0), Qt::AlignLeft | Qt::AlignVCenter,
                       fontMetrics().elidedText(section.label, Qt::ElideRight, int(std::max(0.0, r.width() - 6))));
        }
    }

    // The music's outline.
    if (m_waveform && !m_waveform->peaks.empty()) {
        QColor fill = text;
        fill.setAlpha(110);
        p.setPen(fill);
        const double centre = wave.center().y();
        const double half = wave.height() / 2 - 2;
        for (int x = 0; x < width(); ++x) {
            const qint64 a = timeAt(x);
            const qint64 b = timeAt(x + 1);
            if (b < 0 || a > m_waveform->durationMs())
                continue;
            const double peak = m_waveform->peakBetween(a, b) * half;
            if (peak >= 0.5)
                p.drawLine(QPointF(x + 0.5, centre - peak), QPointF(x + 0.5, centre + peak));
        }
    }

    // Lines and words.
    if (m_project) {
        const auto& all = m_project->lyrics.lines;
        const QFontMetrics fm = fontMetrics();
        for (int i = 0; i < all.size(); ++i) {
            const auto& line = all[i];
            if (line.startMs < 0 || line.endMs <= line.startMs)
                continue;
            const auto [start, end] = shownLine(i);
            if (end < m_viewStartMs || start > viewEnd)
                continue;
            const QRectF r(xAt(start), lines.top() + 3, std::max(2.0, xAt(end) - xAt(start)), lines.height() - 6);
            const bool selected = i == m_selectedLine;
            QColor fill = selected ? accent : pal.color(QPalette::Button);
            p.fillRect(r, fill);
            p.setPen(selected ? accent.darker(140) : mid);
            p.drawRect(r.adjusted(0, 0, -1, -1));
            if (line.manual) {
                p.fillRect(QRectF(r.left(), r.top(), 3, r.height()), QColor(230, 150, 30));
            }
            p.setPen(selected ? pal.color(QPalette::HighlightedText) : pal.color(QPalette::ButtonText));
            p.drawText(r.adjusted(5, 0, -3, 0), Qt::AlignLeft | Qt::AlignVCenter,
                       fm.elidedText(line.text(), Qt::ElideRight, int(std::max(0.0, r.width() - 8))));

            // Words: a mark where each begins, the word when there is room.
            const qint64 shift = start - line.startMs;
            const bool stretched = m_drag.moved && m_drag.index == i && m_drag.kind != Drag::Kind::Line;
            for (int w = 0; w < line.words.size(); ++w) {
                const auto& word = line.words[w];
                if (word.startMs < 0)
                    continue;
                qint64 ws = stretched ? word.startMs : word.startMs + shift;
                if (m_drag.moved && m_drag.kind == Drag::Kind::Word && m_drag.index == i && m_drag.word == w)
                    ws = m_drag.nowMs;
                const double x = std::round(xAt(ws)) + 0.5;
                if (x < -200 || x > width() + 2)
                    continue;
                p.setPen(selected ? accent.darker(130) : text);
                p.drawLine(QPointF(x, words.top() + 2), QPointF(x, words.bottom() - 2));
                qint64 next = (w + 1 < line.words.size() && line.words[w + 1].startMs >= 0)
                                  ? line.words[w + 1].startMs + (stretched ? 0 : shift)
                                  : end;
                const double room = xAt(next) - x - 4;
                if (room > 12)
                    p.drawText(QRectF(x + 3, words.top(), room, words.height()), Qt::AlignLeft | Qt::AlignVCenter,
                               fm.elidedText(word.text, Qt::ElideRight, int(room)));
            }
        }

        // What to check: singing with no words shaded, a warning mark at
        // the start of each flagged line.
        const QColor warn(240, 185, 30);
        for (const auto& flag : std::as_const(m_flags)) {
            if (flag.kind == maker::FlagKind::MissingWords && flag.toMs > flag.fromMs) {
                if (flag.toMs < m_viewStartMs || flag.fromMs > viewEnd)
                    continue;
                const QRectF r(xAt(flag.fromMs), lines.top() + 3, std::max(2.0, xAt(flag.toMs) - xAt(flag.fromMs)),
                               lines.height() - 6);
                QColor shade = warn;
                shade.setAlpha(70);
                p.fillRect(r, QBrush(shade, Qt::BDiagPattern));
                p.fillRect(r, QColor(warn.red(), warn.green(), warn.blue(), 35));
                continue;
            }
            if (flag.line < 0 || flag.line >= all.size())
                continue;
            const auto& line = all[flag.line];
            if (line.startMs < 0 || line.endMs <= line.startMs)
                continue;
            const qint64 at = shownLine(flag.line).first;
            if (at < m_viewStartMs - 1000 || at > viewEnd)
                continue;
            const double x = xAt(at) + 4;
            const double size = std::min(9.0, lines.height() / 3);
            const QPolygonF triangle({QPointF(x, lines.top() + 2 + size), QPointF(x + size, lines.top() + 2 + size),
                                      QPointF(x + size / 2, lines.top() + 2)});
            p.setRenderHint(QPainter::Antialiasing, true);
            p.setPen(QPen(warn.darker(180), 1));
            p.setBrush(warn);
            p.drawPolygon(triangle);
            p.setRenderHint(QPainter::Antialiasing, false);
            p.setBrush(Qt::NoBrush);
        }

        // Count-in dots.
        for (int c = 0; c < m_project->countIns.size(); ++c) {
            const auto& countIn = m_project->countIns[c];
            maker::CountIn shown = countIn;
            shown.enabled = true;
            const auto dots = maker::countInDotTimes(shown, m_project->timing);
            if (dots.isEmpty())
                continue;
            QColor dot = countIn.enabled ? QColor(220, 60, 60) : mid;
            p.setRenderHint(QPainter::Antialiasing, true);
            p.setPen(Qt::NoPen);
            p.setBrush(dot);
            const double r = std::min(5.0, countIns.height() / 2 - 2);
            for (qint64 t : dots) {
                const double x = xAt(t);
                if (x < -10 || x > width() + 10)
                    continue;
                if (countIn.enabled)
                    p.drawEllipse(QPointF(x, countIns.center().y()), r, r);
                else {
                    p.setBrush(Qt::NoBrush);
                    p.setPen(dot);
                    p.drawEllipse(QPointF(x, countIns.center().y()), r, r);
                    p.setPen(Qt::NoPen);
                }
            }
            p.setBrush(Qt::NoBrush);
            p.setRenderHint(QPainter::Antialiasing, false);
        }
    }

    // A guide where a drag would put things.
    if (m_drag.moved && m_drag.kind != Drag::Kind::Seek && m_drag.kind != Drag::Kind::Loop) {
        QPen guide(accent, 1, Qt::DashLine);
        p.setPen(guide);
        const double x = std::round(xAt(m_drag.nowMs)) + 0.5;
        p.drawLine(QPointF(x, ruler.bottom()), QPointF(x, height()));
        p.setPen(text);
        p.drawText(QRectF(x + 4, ruler.top(), 120, ruler.height()), Qt::AlignLeft | Qt::AlignVCenter,
                   clockText(std::max<qint64>(0, m_drag.nowMs), true));
    }
    if (m_drag.moved && m_drag.kind == Drag::Kind::Loop) {
        QColor loop = accent;
        loop.setAlpha(60);
        const qint64 a = std::min(m_drag.originMs, m_drag.nowMs);
        const qint64 b = std::max(m_drag.originMs, m_drag.nowMs);
        p.fillRect(QRectF(xAt(a), ruler.bottom(), xAt(b) - xAt(a), height()), loop);
    }

    // Where the music is.
    {
        const double x = std::round(xAt(m_positionMs)) + 0.5;
        p.setPen(QPen(QColor(220, 40, 40), 2));
        p.drawLine(QPointF(x, 0), QPointF(x, height()));
    }
    p.setPen(mid);
    p.drawRect(rect().adjusted(0, 0, -1, -1));
}

int SongTimeline::lineAt(qint64 ms) const
{
    if (!m_project)
        return -1;
    const auto& all = m_project->lyrics.lines;
    for (int i = 0; i < all.size(); ++i) {
        if (all[i].startMs >= 0 && all[i].startMs <= ms && ms < all[i].endMs)
            return i;
    }
    return -1;
}

int SongTimeline::countInAt(double x) const
{
    if (!m_project)
        return -1;
    for (int c = 0; c < m_project->countIns.size(); ++c) {
        maker::CountIn shown = m_project->countIns[c];
        shown.enabled = true;
        const auto dots = maker::countInDotTimes(shown, m_project->timing);
        if (dots.isEmpty())
            continue;
        if (x >= xAt(dots.first()) - 8 && x <= xAt(dots.last()) + 8)
            return c;
    }
    return -1;
}

SongTimeline::Drag SongTimeline::hit(const QPointF& at) const
{
    Drag d;
    d.pressX = at.x();
    d.kind = Drag::Kind::Seek;
    d.originMs = d.nowMs = timeAt(at.x());
    if (!m_project)
        return d;
    const auto& all = m_project->lyrics.lines;
    if (laneRect(Lane::Lines).contains(at)) {
        // Edges first (the nearest), then the body.
        double best = kEdgeGrabPx + 1;
        for (int i = 0; i < all.size(); ++i) {
            const auto& line = all[i];
            if (line.startMs < 0 || line.endMs <= line.startMs)
                continue;
            const double sx = xAt(line.startMs);
            const double ex = xAt(line.endMs);
            if (std::abs(at.x() - sx) < best && ex - sx > 2 * kEdgeGrabPx) {
                best = std::abs(at.x() - sx);
                d.kind = Drag::Kind::LineStart;
                d.index = i;
                d.originMs = line.startMs;
            }
            if (std::abs(at.x() - ex) < best) {
                best = std::abs(at.x() - ex);
                d.kind = Drag::Kind::LineEnd;
                d.index = i;
                d.originMs = line.endMs;
            }
        }
        if (d.index < 0) {
            const int i = lineAt(timeAt(at.x()));
            if (i >= 0) {
                d.kind = Drag::Kind::Line;
                d.index = i;
                d.originMs = all[i].startMs;
            }
        }
    } else if (laneRect(Lane::Words).contains(at)) {
        double best = kEdgeGrabPx;
        for (int i = 0; i < all.size(); ++i) {
            const auto& line = all[i];
            if (line.startMs < 0)
                continue;
            for (int w = 0; w < line.words.size(); ++w) {
                if (line.words[w].startMs < 0)
                    continue;
                const double distance = std::abs(at.x() - xAt(line.words[w].startMs));
                if (distance < best) {
                    best = distance;
                    d.kind = Drag::Kind::Word;
                    d.index = i;
                    d.word = w;
                    d.originMs = line.words[w].startMs;
                }
            }
        }
    } else if (laneRect(Lane::CountIns).contains(at)) {
        const int c = countInAt(at.x());
        if (c >= 0) {
            maker::CountIn shown = m_project->countIns[c];
            shown.enabled = true;
            const auto dots = maker::countInDotTimes(shown, m_project->timing);
            d.kind = Drag::Kind::CountIn;
            d.index = c;
            d.originMs = dots.first();
        }
    }
    d.nowMs = d.originMs;
    return d;
}

void SongTimeline::mousePressEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(event);
        return;
    }
    if (event->modifiers() & Qt::ShiftModifier) {
        m_drag = {};
        m_drag.kind = Drag::Kind::Loop;
        m_drag.pressX = event->position().x();
        m_drag.originMs = m_drag.nowMs = std::max<qint64>(0, timeAt(event->position().x()));
        return;
    }
    m_drag = hit(event->position());
    if (m_drag.kind == Drag::Kind::Seek)
        emit seekRequested(std::clamp<qint64>(m_drag.originMs, 0, durationMs()));
    if (m_drag.index >= 0 && m_drag.kind != Drag::Kind::CountIn && m_drag.index != m_selectedLine) {
        m_selectedLine = m_drag.index;
        emit lineSelected(m_drag.index);
    }
    update();
}

void SongTimeline::mouseMoveEvent(QMouseEvent* event)
{
    const double x = event->position().x();
    if (m_drag.kind == Drag::Kind::None) {
        const Drag over = hit(event->position());
        switch (over.kind) {
        case Drag::Kind::LineStart:
        case Drag::Kind::LineEnd:
        case Drag::Kind::Word:
            setCursor(Qt::SizeHorCursor);
            break;
        case Drag::Kind::Line:
        case Drag::Kind::CountIn:
            setCursor(Qt::OpenHandCursor);
            break;
        default:
            unsetCursor();
        }
        return;
    }
    if (!m_drag.moved && std::abs(x - m_drag.pressX) < kDragStartPx)
        return;
    m_drag.moved = true;
    if (m_drag.kind == Drag::Kind::Seek || m_drag.kind == Drag::Kind::Loop)
        m_drag.nowMs = std::clamp<qint64>(timeAt(x), 0, durationMs());
    else
        m_drag.nowMs = std::max<qint64>(0, m_drag.originMs + qint64(std::llround((x - m_drag.pressX) * m_msPerPixel)));
    if (m_drag.kind == Drag::Kind::Seek)
        emit seekRequested(m_drag.nowMs);
    if (x < 0 || x > width())
        showTime(timeAt(x));
    update();
}

void SongTimeline::mouseReleaseEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton || m_drag.kind == Drag::Kind::None) {
        QWidget::mouseReleaseEvent(event);
        return;
    }
    const Drag d = m_drag;
    m_drag = {};
    update();
    if (!d.moved) {
        // A click on a line, an edge or a word goes there.
        if (d.kind != Drag::Kind::Seek && d.kind != Drag::Kind::Loop)
            emit seekRequested(std::clamp<qint64>(d.originMs, 0, durationMs()));
        return;
    }
    switch (d.kind) {
    case Drag::Kind::Loop:
        emit loopChosen(std::min(d.originMs, d.nowMs), std::max(d.originMs, d.nowMs));
        break;
    case Drag::Kind::Line:
        emit lineMoved(d.index, d.nowMs);
        break;
    case Drag::Kind::LineStart:
        emit lineStartDragged(d.index, d.nowMs);
        break;
    case Drag::Kind::LineEnd:
        emit lineEndDragged(d.index, d.nowMs);
        break;
    case Drag::Kind::Word:
        emit wordStartDragged(d.index, d.word, d.nowMs);
        break;
    case Drag::Kind::CountIn:
        emit countInStartDragged(d.index, d.nowMs);
        break;
    default:
        break;
    }
}

void SongTimeline::wheelEvent(QWheelEvent* event)
{
    const QPoint pixels = event->pixelDelta();
    const QPoint degrees = event->angleDelta();
    if (event->modifiers() & Qt::ControlModifier) {
        const int steps = degrees.y() != 0 ? degrees.y() : pixels.y();
        if (steps == 0)
            return;
        const double factor = std::pow(1.0015, -steps);
        m_fitSpan = {-1, -1};
        setMsPerPixel(m_msPerPixel * factor, timeAt(event->position().x()));
        event->accept();
        return;
    }
    double dx = 0;
    if (!pixels.isNull())
        dx = std::abs(pixels.x()) > std::abs(pixels.y()) ? -pixels.x() : -pixels.y();
    else
        dx = (std::abs(degrees.x()) > std::abs(degrees.y()) ? -degrees.x() : -degrees.y()) / 120.0 * 60;
    if (dx == 0)
        return;
    m_fitSpan = {-1, -1};
    setViewStartMs(m_viewStartMs + qint64(dx * m_msPerPixel));
    event->accept();
}

void SongTimeline::resizeEvent(QResizeEvent* event)
{
    QWidget::resizeEvent(event);
    if (m_fitSpan.first >= 0 && width() >= 50)
        showSpan(m_fitSpan.first, m_fitSpan.second);
    clampView();
}

void SongTimeline::contextMenuEvent(QContextMenuEvent* event)
{
    const QPointF at = event->pos();
    const qint64 ms = std::clamp<qint64>(timeAt(at.x()), 0, durationMs());
    const int countIn = laneRect(Lane::CountIns).contains(at) ? countInAt(at.x()) : -1;
    emit menuRequested(event->globalPos(), ms, lineAt(ms), countIn);
}

void SongTimeline::changeEvent(QEvent* event)
{
    QWidget::changeEvent(event);
    if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange)
        updateGeometry();  // the lanes follow the text size
}
