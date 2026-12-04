#include "lyrics/LyricsPainter.h"

#include <QFont>
#include <QFontMetricsF>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>

namespace lyrics {

namespace {

constexpr qint64 kLeadMs = 5000;        // upcoming lines are readable this early
constexpr qint64 kLongGapMs = 10000;    // a gap this long shows the break, not the next lines
constexpr int kLinesShown = 4;

QFont lyricFont(double pixelSize, bool bold = true)
{
    QFont font;
    font.setFamilies({QStringLiteral("Avenir Next"), QStringLiteral("Segoe UI"), QStringLiteral("Helvetica Neue"),
                      QStringLiteral("Arial")});
    font.setPixelSize(std::max(8, int(pixelSize)));
    font.setWeight(bold ? QFont::DemiBold : QFont::Normal);
    font.setStyleStrategy(QFont::PreferAntialias);
    return font;
}

// The first line still to finish at positionMs (being sung or next).
int currentLine(const ModernLyrics& l, qint64 positionMs)
{
    for (int i = 0; i < l.lines.size(); ++i) {
        if (l.lines[i].endMs > positionMs)
            return i;
    }
    return -1;
}

const Section* sectionAt(const ModernLyrics& l, qint64 positionMs)
{
    for (const Section& s : l.sections) {
        if (positionMs >= s.startMs && positionMs < s.endMs)
            return &s;
    }
    return nullptr;
}

// A lyric line broken into rows that fit the width; each word keeps its
// index in the line.
struct Row {
    QList<int> words;
    double width = 0;
};

QList<Row> wrap(const Line& line, const QFontMetricsF& metrics, double maxWidth)
{
    QList<Row> rows;
    Row row;
    const double space = metrics.horizontalAdvance(QLatin1Char(' '));
    for (int i = 0; i < line.words.size(); ++i) {
        const double w = metrics.horizontalAdvance(line.words[i].text);
        const double next = row.words.isEmpty() ? w : row.width + space + w;
        if (!row.words.isEmpty() && next > maxWidth) {
            rows.append(row);
            row = Row{};
            row.words.append(i);
            row.width = w;
        } else {
            row.words.append(i);
            row.width = next;
        }
    }
    if (!row.words.isEmpty())
        rows.append(row);
    return rows;
}

} // namespace

double wordProgress(const Word& word, qint64 positionMs)
{
    if (positionMs <= word.startMs)
        return 0.0;
    if (positionMs >= word.endMs || word.endMs <= word.startMs)
        return 1.0;
    return double(positionMs - word.startMs) / double(word.endMs - word.startMs);
}

ScreenState screenAt(const ModernLyrics& l, qint64 positionMs)
{
    ScreenState s;
    // Dots before an entrance: from one beat before the first dot until the entrance.
    for (int i = 0; i < l.countIns.size(); ++i) {
        const CountIn& c = l.countIns[i];
        const qint64 beat = c.beatsMs.size() > 1 ? c.beatsMs[1] - c.beatsMs[0] : 600;
        if (positionMs >= c.beatsMs.first() - beat && positionMs < c.entranceMs) {
            s.countIn = i;
            s.dotsLeft = int(std::count_if(c.beatsMs.begin(), c.beatsMs.end(),
                                           [positionMs](qint64 t) { return t > positionMs; }));
            break;
        }
    }
    const int cur = currentLine(l, positionMs);
    if (cur < 0)
        return s;
    const Line& line = l.lines[cur];
    const bool started = positionMs >= line.startMs;
    const qint64 untilStart = line.startMs - positionMs;
    if (!started && cur == 0 && untilStart > kLeadMs && s.countIn < 0) {
        s.titlePage = true;
        return s;
    }
    if (!started && untilStart > kLeadMs && s.countIn < 0) {
        // A break: shown as such once it is long; until then the last lines
        // stay (nothing new appears until the lead time).
        // The song's own instrumental sections when it has sections at all;
        // otherwise any long gap.
        if (!l.sections.isEmpty()) {
            const Section* section = sectionAt(l, positionMs);
            s.instrumental = section && section->kind == QLatin1String("instrumental");
        } else {
            const qint64 previousEnd = cur > 0 ? l.lines[cur - 1].endMs : 0;
            s.instrumental = line.startMs - previousEnd >= kLongGapMs;
        }
        if (s.instrumental)
            return s;
    }
    s.firstLine = cur;
    s.lineCount = int(std::min<qsizetype>(kLinesShown, l.lines.size() - cur));
    return s;
}

void paintLyrics(QPainter& p, const QRectF& area, const ModernLyrics& l, qint64 positionMs, const PaintColours& c)
{
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);
    QLinearGradient background(area.topLeft(), area.bottomLeft());
    background.setColorAt(0, c.backgroundTop);
    background.setColorAt(1, c.backgroundBottom);
    p.fillRect(area, background);

    const double unit = std::max(14.0, std::min(area.height() / 11.0, area.width() / 18.0));
    const ScreenState state = screenAt(l, positionMs);

    if (state.titlePage) {
        p.setFont(lyricFont(unit * 1.15));
        p.setPen(c.upcoming);
        const QRectF titleBox(area.left(), area.center().y() - unit * 1.6, area.width(), unit * 1.5);
        p.drawText(titleBox, Qt::AlignHCenter | Qt::AlignBottom, l.title);
        p.setFont(lyricFont(unit * 0.7, false));
        p.setPen(c.sung);
        const QRectF artistBox(area.left(), area.center().y() + unit * 0.1, area.width(), unit * 1.0);
        p.drawText(artistBox, Qt::AlignHCenter | Qt::AlignTop, l.artist);
        p.restore();
        return;
    }
    if (state.instrumental) {
        p.setFont(lyricFont(unit * 0.6, false));
        p.setPen(c.dim);
        const Section* section = sectionAt(l, positionMs);
        const QString label = section && !section->label.isEmpty() ? section->label : QStringLiteral("Instrumental");
        p.drawText(area, Qt::AlignCenter, QStringLiteral("♪  %1  ♪").arg(label));
        p.restore();
        return;
    }
    if (state.firstLine < 0) {
        p.restore();
        return;
    }

    // Rows of the lines shown (at most five rows). Letters get smaller, for
    // these lines only, when a word is too wide for the screen or one line
    // needs more than five rows.
    const double maxWidth = area.width() * 0.88;
    struct Placed {
        int line;
        Row row;
    };
    QFont font;
    QList<Placed> placed;
    double scale = 1.0;
    for (int attempt = 0; attempt < 12; ++attempt) {
        font = lyricFont(unit * scale);
        const QFontMetricsF m(font);
        placed.clear();
        bool tooManyRows = false;
        double widest = 0;
        for (int i = state.firstLine; i < state.firstLine + state.lineCount; ++i) {
            const QList<Row> rows = wrap(l.lines[i], m, maxWidth);
            if (!placed.isEmpty() && placed.size() + rows.size() > 5)
                break;
            tooManyRows = tooManyRows || rows.size() > 5;
            for (const Row& r : rows) {
                widest = std::max(widest, r.width);
                placed.append({i, r});
            }
        }
        if ((widest <= maxWidth && !tooManyRows) || scale < 0.05)
            break;
        scale *= widest > maxWidth ? std::min(0.9, maxWidth / widest * 0.98) : 0.85;
    }
    if (placed.size() > 5)
        placed.resize(5);
    const QFontMetricsF metrics(font);
    const double rowHeight = metrics.height() * 1.25;
    p.setClipRect(area);
    const double blockHeight = placed.size() * rowHeight;
    double y = area.top() + (area.height() - blockHeight) / 2 + metrics.ascent() + (rowHeight - metrics.height()) / 2;
    const double space = metrics.horizontalAdvance(QLatin1Char(' '));
    p.setFont(font);

    // Countdown dots, above the line they lead into.
    if (state.countIn >= 0 && state.dotsLeft > 0) {
        const double r = unit * 0.2;
        const double gap = r * 3.2;
        const double totalWidth = (state.dotsLeft - 1) * gap;
        const double dotsY = y - metrics.ascent() - r * 2.6;
        const double startX = area.center().x() - totalWidth / 2;
        p.setPen(Qt::NoPen);
        for (int i = 0; i < state.dotsLeft; ++i) {
            const QPointF centre(startX + i * gap, dotsY);
            QColor glow = c.sung;
            glow.setAlphaF(0.25);
            p.setBrush(glow);
            p.drawEllipse(centre, r * 1.6, r * 1.6);
            p.setBrush(c.sung);
            p.drawEllipse(centre, r, r);
        }
    }

    for (const Placed& row : placed) {
        const Line& line = l.lines[row.line];
        double x = area.center().x() - row.row.width / 2;
        for (int k = 0; k < row.row.words.size(); ++k) {
            const Word& word = line.words[row.row.words[k]];
            const double w = metrics.horizontalAdvance(word.text);
            const QPointF at(x, y);
            // A soft shadow for contrast, then white, then gold as far as sung.
            p.setPen(QColor(0, 0, 0, 150));
            p.drawText(at + QPointF(unit * 0.04, unit * 0.05), word.text);
            p.setPen(c.upcoming);
            p.drawText(at, word.text);
            const double progress = wordProgress(word, positionMs);
            if (progress > 0) {
                p.save();
                p.setClipRect(QRectF(x - 2, y - metrics.ascent() - 4, w * progress + 2, metrics.height() + 8));
                p.setPen(c.sung);
                p.drawText(at, word.text);
                p.restore();
            }
            x += w + space;
        }
        y += rowHeight;
    }
    p.restore();
}

} // namespace lyrics
