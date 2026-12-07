#include "lyrics/LyricsPainter.h"

#include <QFont>
#include <QFontMetricsF>
#include <QLinearGradient>
#include <QPainter>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <limits>

namespace lyrics {

namespace {

constexpr qint64 kLeadMs = 5000;        // a page after a break is readable this early
constexpr qint64 kLongGapMs = 10000;    // a gap this long shows the break, not the next lines
constexpr qint64 kCountInNearMs = 1000; // a count-in leads into the line starting this near its entrance
constexpr double kMinPixels = 8;

QFont lyricFont(double pixelSize, bool bold = true)
{
    QFont font;
    font.setFamilies({QStringLiteral("Avenir Next"), QStringLiteral("Segoe UI"), QStringLiteral("Helvetica Neue"),
                      QStringLiteral("Arial")});
    font.setPixelSize(std::max(int(kMinPixels), int(std::lround(pixelSize))));
    font.setWeight(bold ? QFont::DemiBold : QFont::Normal);
    font.setStyleStrategy(QFont::PreferAntialias);
    return font;
}

const Section* sectionAt(const ModernLyrics& l, qint64 positionMs)
{
    for (const Section& s : l.sections) {
        if (positionMs >= s.startMs && positionMs < s.endMs)
            return &s;
    }
    return nullptr;
}

bool instrumentalBetween(const ModernLyrics& l, qint64 from, qint64 to)
{
    return std::any_of(l.sections.begin(), l.sections.end(), [from, to](const Section& s) {
        return s.kind == QLatin1String("instrumental") && s.startMs < to && s.endMs > from;
    });
}

// The instrumental screen is shown between two lines: the song's own
// instrumental sections when it has sections at all; otherwise any long gap.
bool breakScreenBetween(const ModernLyrics& l, qint64 previousEnd, qint64 nextStart)
{
    if (!l.sections.isEmpty())
        return instrumentalBetween(l, previousEnd, nextStart);
    return nextStart - previousEnd >= kLongGapMs;
}

qint64 countInShownFrom(const CountIn& c)
{
    // Dots before an entrance: from one beat before the first dot.
    const qint64 beat = c.beatsMs.size() > 1 ? c.beatsMs[1] - c.beatsMs[0] : 600;
    return c.beatsMs.first() - beat;
}

// The line a count-in leads into, -1 when none starts near its entrance.
int countInLine(const ModernLyrics& l, const CountIn& c)
{
    int best = -1;
    qint64 bestDistance = kCountInNearMs + 1;
    for (int i = 0; i < l.lines.size(); ++i) {
        const qint64 d = std::llabs(l.lines[i].startMs - c.entranceMs);
        if (d < bestDistance) {
            best = i;
            bestDistance = d;
        }
    }
    return best;
}

// Rows of words that fit a width, as even in length as the fewest rows
// allow. widths: each word's width; returns each row's word indexes.
QList<QList<int>> greedyRows(const QList<double>& widths, double space, double maxWidth)
{
    QList<QList<int>> rows;
    QList<int> row;
    double width = 0;
    for (int i = 0; i < widths.size(); ++i) {
        const double next = row.isEmpty() ? widths[i] : width + space + widths[i];
        if (!row.isEmpty() && next > maxWidth) {
            rows.append(row);
            row = {i};
            width = widths[i];
        } else {
            row.append(i);
            width = next;
        }
    }
    if (!row.isEmpty())
        rows.append(row);
    return rows;
}

QList<QList<int>> balancedRows(const QList<double>& widths, double space, double maxWidth)
{
    QList<QList<int>> rows = greedyRows(widths, space, maxWidth);
    if (rows.size() <= 1)
        return rows;
    // The narrowest width that still needs no more rows.
    double low = *std::max_element(widths.begin(), widths.end());
    double high = maxWidth;
    if (low >= high)
        return rows;
    for (int i = 0; i < 24 && high - low > 0.5; ++i) {
        const double mid = (low + high) / 2;
        if (greedyRows(widths, space, mid).size() <= rows.size())
            high = mid;
        else
            low = mid;
    }
    return greedyRows(widths, space, high);
}

double rowWidth(const QList<double>& widths, const QList<int>& row, double space)
{
    double w = 0;
    for (const int i : row)
        w += widths[i];
    return w + space * double(std::max<qsizetype>(0, row.size() - 1));
}

// The size of everything on a screen.
double lyricPixels(const QSizeF& size)
{
    return std::max(12.0, std::min(size.height() / 12.5, size.width() / 24.0));
}

double titleUnit(const QSizeF& size)
{
    return std::max(14.0, std::min(size.height() / 11.0, size.width() / 18.0));
}

double maxLyricWidth(const QSizeF& size)
{
    return size.width() * 0.9;
}

// Room for the lines of a page (the rest is margin, and room for the dots).
double lyricHeightAvailable(const QSizeF& size, double pixels)
{
    return size.height() * 0.88 - pixels * 2.0;
}

struct Metrics {
    QFont font;
    double pixels = 0;
    double ascent = 0;
    double height = 0;
    double rowStep = 0;  // from one row of a line to the next
    double lineGap = 0;  // added between lyric lines
    double space = 0;
    QFontMetricsF fm{QFont()};
};

Metrics metricsAt(double pixels)
{
    Metrics m;
    m.font = lyricFont(pixels);
    m.fm = QFontMetricsF(m.font);
    m.pixels = pixels;
    m.ascent = m.fm.ascent();
    m.height = m.fm.height();
    m.rowStep = m.height * 1.08;
    m.lineGap = m.height * 0.32;
    m.space = m.fm.horizontalAdvance(QLatin1Char(' '));
    return m;
}

QList<double> wordWidths(const Line& line, const Metrics& m)
{
    QList<double> widths;
    widths.reserve(line.words.size());
    for (const Word& w : line.words)
        widths.append(m.fm.horizontalAdvance(w.text));
    return widths;
}

double blockHeight(int rows, int lines, const Metrics& m)
{
    if (rows <= 0)
        return 0;
    return (rows - 1) * m.rowStep + m.height + (lines - 1) * m.lineGap;
}

// One page laid out: the rows of its lines, each fixed for the whole page.
struct PlacedRow {
    int line = -1;
    QList<int> words;
    double x = 0;
    double baseline = 0;
    double width = 0;
};

struct LaidOutPage {
    Metrics metrics;
    QList<PlacedRow> rows;
    double top = 0;
};

LaidOutPage layOutPage(const ModernLyrics& l, const Page& page, const QRectF& area)
{
    const double maxWidth = maxLyricWidth(area.size());
    double pixels = lyricPixels(area.size());
    LaidOutPage out;
    QList<QList<QList<int>>> rowsOfLine;
    double height = 0;
    // The usual size; smaller only for a page that does not fit (a single
    // very long line, or a word wider than the screen).
    for (int attempt = 0; attempt < 40; ++attempt) {
        out.metrics = metricsAt(pixels);
        rowsOfLine.clear();
        int rows = 0;
        double widest = 0;
        for (int i = page.firstLine; i < page.firstLine + page.lineCount; ++i) {
            const QList<double> widths = wordWidths(l.lines[i], out.metrics);
            const QList<QList<int>> r = balancedRows(widths, out.metrics.space, maxWidth);
            for (const QList<int>& row : r)
                widest = std::max(widest, rowWidth(widths, row, out.metrics.space));
            rows += int(r.size());
            rowsOfLine.append(r);
        }
        height = blockHeight(rows, page.lineCount, out.metrics);
        const bool fits = widest <= maxWidth && height <= lyricHeightAvailable(area.size(), pixels);
        if (fits || pixels <= kMinPixels)
            break;
        pixels = std::max(kMinPixels, pixels * 0.92);
    }
    const Metrics& m = out.metrics;
    out.top = area.top() + (area.height() - height) / 2;
    double y = out.top;
    for (int k = 0; k < rowsOfLine.size(); ++k) {
        const int lineIndex = page.firstLine + k;
        const QList<double> widths = wordWidths(l.lines[lineIndex], m);
        for (const QList<int>& row : rowsOfLine[k]) {
            PlacedRow placed;
            placed.line = lineIndex;
            placed.words = row;
            placed.width = rowWidth(widths, row, m.space);
            placed.x = area.center().x() - placed.width / 2;
            placed.baseline = y + m.ascent;
            out.rows.append(placed);
            y += m.rowStep;
        }
        y += m.lineGap;
    }
    return out;
}

// Text made to fit a width: smaller first (to four fifths), then on more
// rows, evenly, then smaller again; never wider than the width.
struct FittedText {
    QFont font;
    double pixels = 0;
    QStringList rows;
    double rowHeight = 0;
    double ascent = 0;
};

// Words, with a part in brackets such as "(Radio Edit)" kept as one piece.
QStringList titlePieces(const QString& text)
{
    QStringList pieces;
    QString open;
    for (const QString& word : text.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
        if (!open.isEmpty()) {
            open += QLatin1Char(' ') + word;
            if (word.endsWith(QLatin1Char(')'))) {
                pieces.append(open);
                open.clear();
            }
        } else if (word.startsWith(QLatin1Char('(')) && !word.endsWith(QLatin1Char(')'))) {
            open = word;
        } else {
            pieces.append(word);
        }
    }
    if (!open.isEmpty())
        pieces.append(open);
    return pieces;
}

FittedText fitText(const QString& text, double pixels, bool bold, double maxWidth, int maxRows)
{
    const QStringList pieces = titlePieces(text);
    FittedText out;
    for (double scale = 1.0;; scale *= 0.93) {
        const double px = std::max(kMinPixels, pixels * scale);
        out.font = lyricFont(px, bold);
        out.pixels = px;
        const QFontMetricsF fm(out.font);
        out.rowHeight = fm.height() * 1.04;
        out.ascent = fm.ascent();
        out.rows.clear();
        if (pieces.isEmpty())
            return out;
        // A bracketed piece too wide for a row of its own is broken into its words.
        QStringList words;
        for (const QString& piece : pieces) {
            if (piece.contains(QLatin1Char(' ')) && fm.horizontalAdvance(piece) > maxWidth)
                words += piece.split(QLatin1Char(' '));
            else
                words.append(piece);
        }
        const QString joined = words.join(QLatin1Char(' '));
        if (fm.horizontalAdvance(joined) <= maxWidth) {
            out.rows = {joined};
            return out;
        }
        const bool last = px <= kMinPixels;
        if (scale <= 0.8 || last) {
            QList<double> widths;
            for (const QString& w : words)
                widths.append(fm.horizontalAdvance(w));
            const double space = fm.horizontalAdvance(QLatin1Char(' '));
            const QList<QList<int>> rows = balancedRows(widths, space, maxWidth);
            double widest = 0;
            for (const QList<int>& row : rows)
                widest = std::max(widest, rowWidth(widths, row, space));
            if ((rows.size() <= maxRows && widest <= maxWidth) || last) {
                for (int r = 0; r < rows.size(); ++r) {
                    QStringList rowWords;
                    for (const int i : rows[r])
                        rowWords.append(words[i]);
                    if (r >= maxRows) {  // only at the smallest size: the rest joins the last row
                        out.rows.last() += QLatin1Char(' ') + rowWords.join(QLatin1Char(' '));
                        continue;
                    }
                    out.rows.append(rowWords.join(QLatin1Char(' ')));
                }
                for (QString& row : out.rows)
                    row = fm.elidedText(row, Qt::ElideRight, maxWidth);
                return out;
            }
        }
    }
}

void drawRows(QPainter& p, const FittedText& t, const QRectF& area, double top, const QColor& colour)
{
    p.setFont(t.font);
    p.setPen(colour);
    const QFontMetricsF fm(t.font);
    double y = top;
    for (const QString& row : t.rows) {
        const double w = fm.horizontalAdvance(row);
        const QPointF at(area.center().x() - w / 2, y + t.ascent);
        p.drawText(at, row);
        y += t.rowHeight;
    }
}

double rowsHeight(const FittedText& t)
{
    return t.rows.isEmpty() ? 0 : t.rowHeight * double(t.rows.size());
}

// The title page: the title (up to three rows) above the artist (up to two),
// together in the middle, never wider than the screen.
struct TitlePage {
    FittedText title;
    FittedText artist;
    double top = 0;
    double gap = 0;
};

TitlePage layOutTitle(const ModernLyrics& l, const QRectF& area)
{
    const double unit = titleUnit(area.size());
    const double maxWidth = area.width() * 0.88;
    TitlePage t;
    for (double scale = 1.0;; scale *= 0.9) {
        t.title = fitText(l.title, unit * 1.15 * scale, true, maxWidth, 3);
        t.artist = fitText(l.artist, unit * 0.7 * scale, false, maxWidth, 2);
        t.gap = t.title.rows.isEmpty() || t.artist.rows.isEmpty() ? 0 : unit * 0.3 * scale;
        const double height = rowsHeight(t.title) + t.gap + rowsHeight(t.artist);
        if (height <= area.height() * 0.9 || unit * 0.7 * scale <= kMinPixels) {
            t.top = area.top() + (area.height() - height) / 2;
            return t;
        }
    }
}

double pageCost(int lines)
{
    // Fewer pages, and no page of one or two lines where that can be helped.
    switch (lines) {
    case 1: return 4 + 8;
    case 2: return 4 + 3;
    case 3: return 4 + 0.5;
    default: return 4;
    }
}

double breakCost(const ModernLyrics& l, int before)
{
    // Between lines sung back to back a new page is hard to follow; a pause
    // is a good place for one.
    const qint64 gap = l.lines[before].startMs - l.lines[before - 1].endMs;
    if (gap < 250)
        return 3;
    if (gap < 800)
        return 1.5;
    if (gap >= 2500)
        return -1.5;
    return 0;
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

QList<Page> pagesOf(const ModernLyrics& l, const PageLimits& limits)
{
    const int n = int(l.lines.size());
    if (n == 0)
        return {};
    const int maxLines = std::max(1, limits.maxLines);

    // Where a page must start: after a break, and at a count-in.
    QList<bool> mustStart(n + 1, false);
    mustStart[0] = true;
    QList<int> countInOf(n, -1);
    for (int c = 0; c < l.countIns.size(); ++c) {
        if (l.countIns[c].beatsMs.isEmpty())
            continue;
        const int line = countInLine(l, l.countIns[c]);
        if (line >= 0) {
            mustStart[line] = true;
            if (countInOf[line] < 0)
                countInOf[line] = c;
        }
    }
    for (int k = 1; k < n; ++k) {
        const qint64 previousEnd = l.lines[k - 1].endMs;
        const qint64 start = l.lines[k].startMs;
        if (start - previousEnd >= kLongGapMs || breakScreenBetween(l, previousEnd, start))
            mustStart[k] = true;
    }

    // The cheapest way to cut the lines into pages.
    constexpr double kNone = std::numeric_limits<double>::infinity();
    QList<double> cost(n + 1, kNone);
    QList<int> from(n + 1, -1);
    cost[0] = 0;
    for (int j = 1; j <= n; ++j) {
        for (int i = j - 1; i >= 0 && j - i <= maxLines; --i) {
            if (i + 1 <= j - 1 && mustStart[i + 1])
                break;  // a page cannot run over a break
            if (j - i > 1 && limits.fits && !limits.fits(i, j - i))
                break;  // more lines will not fit either
            if (cost[i] == kNone)
                continue;
            const double c = cost[i] + pageCost(j - i) + (i > 0 && !mustStart[i] ? breakCost(l, i) : 0);
            if (c < cost[j]) {
                cost[j] = c;
                from[j] = i;
            }
        }
    }
    QList<Page> pages;
    for (int j = n; j > 0; j = from[j]) {
        Page p;
        p.firstLine = from[j];
        p.lineCount = j - from[j];
        pages.prepend(p);
    }

    // When each is shown.
    for (int k = 0; k < pages.size(); ++k) {
        Page& p = pages[k];
        const Line& first = l.lines[p.firstLine];
        qint64 end = first.endMs;
        for (int i = p.firstLine; i < p.firstLine + p.lineCount; ++i)
            end = std::max(end, l.lines[i].endMs);
        if (k + 1 < pages.size())
            end = std::min(end, l.lines[pages[k + 1].firstLine].startMs);
        qint64 lead = first.startMs - kLeadMs;
        if (countInOf[p.firstLine] >= 0)
            lead = std::min(lead, countInShownFrom(l.countIns[countInOf[p.firstLine]]));
        if (k == 0) {
            p.showMs = lead;
        } else {
            const Page& before = pages[k - 1];
            const qint64 previousLineEnd = l.lines[p.firstLine - 1].endMs;
            if (breakScreenBetween(l, previousLineEnd, first.startMs) && lead > before.endMs) {
                p.showMs = lead;
                p.breakBefore = true;
            } else {
                p.showMs = before.endMs;  // at once
            }
        }
        p.endMs = std::max(end, p.showMs);
    }
    return pages;
}

QList<Page> pagesFor(const ModernLyrics& l, const QSizeF& area)
{
    const Metrics m = metricsAt(lyricPixels(area));
    const double maxWidth = maxLyricWidth(area);
    const double available = lyricHeightAvailable(area, m.pixels);
    QList<int> rows;
    rows.reserve(l.lines.size());
    for (const Line& line : l.lines)
        rows.append(int(std::max<qsizetype>(1, balancedRows(wordWidths(line, m), m.space, maxWidth).size())));
    PageLimits limits;
    limits.fits = [&rows, &m, available](int first, int count) {
        int total = 0;
        for (int i = first; i < first + count; ++i)
            total += rows[i];
        return blockHeight(total, count, m) <= available;
    };
    return pagesOf(l, limits);
}

ScreenState screenAt(const ModernLyrics& l, const QList<Page>& pages, qint64 positionMs)
{
    ScreenState s;
    if (pages.isEmpty())
        return s;
    if (positionMs < pages.first().showMs) {
        s.titlePage = true;
        return s;
    }
    int k = 0;
    while (k + 1 < pages.size() && pages[k + 1].showMs <= positionMs)
        ++k;
    const Page& page = pages[k];
    if (positionMs >= page.endMs) {
        // Between pages: the break before the next one, or the song is over.
        if (k + 1 < pages.size() && pages[k + 1].breakBefore)
            s.instrumental = true;
        return s;
    }
    s.page = k;
    s.firstLine = page.firstLine;
    s.lineCount = page.lineCount;
    // Dots over the page while they count in to its first line.
    for (int i = 0; i < l.countIns.size(); ++i) {
        const CountIn& c = l.countIns[i];
        if (c.beatsMs.isEmpty() || countInLine(l, c) != page.firstLine)
            continue;
        if (positionMs >= countInShownFrom(c) && positionMs < c.entranceMs) {
            s.countIn = i;
            s.dotsLeft = int(std::count_if(c.beatsMs.begin(), c.beatsMs.end(),
                                           [positionMs](qint64 t) { return t > positionMs; }));
            break;
        }
    }
    return s;
}

ScreenState screenAt(const ModernLyrics& l, qint64 positionMs)
{
    return screenAt(l, pagesOf(l), positionMs);
}

const QList<Page>& PageCache::pages(const ModernLyrics& l, const QSizeF& area)
{
    if (m_lyrics != &l || m_lines != l.lines.size() || m_size != area) {
        m_pages = pagesFor(l, area);
        m_lyrics = &l;
        m_lines = l.lines.size();
        m_size = area;
    }
    return m_pages;
}

void paintLyrics(QPainter& p, const QRectF& area, const ModernLyrics& l, qint64 positionMs, const PaintColours& c,
                 PageCache* cache)
{
    p.save();
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);
    QLinearGradient background(area.topLeft(), area.bottomLeft());
    background.setColorAt(0, c.backgroundTop);
    background.setColorAt(1, c.backgroundBottom);
    p.fillRect(area, background);
    p.setClipRect(area);

    QList<Page> own;
    if (!cache)
        own = pagesFor(l, area.size());
    const QList<Page>& pages = cache ? cache->pages(l, area.size()) : own;
    const ScreenState state = screenAt(l, pages, positionMs);

    if (state.titlePage) {
        const TitlePage t = layOutTitle(l, area);
        drawRows(p, t.title, area, t.top, c.upcoming);
        drawRows(p, t.artist, area, t.top + rowsHeight(t.title) + t.gap, c.sung);
        p.restore();
        return;
    }
    if (state.instrumental) {
        const Section* section = sectionAt(l, positionMs);
        const QString label = section && !section->label.isEmpty() ? section->label : QStringLiteral("Instrumental");
        const FittedText t = fitText(QStringLiteral("♪  %1  ♪").arg(label), titleUnit(area.size()) * 0.6, false,
                                     area.width() * 0.88, 2);
        drawRows(p, t, area, area.center().y() - rowsHeight(t) / 2, c.dim);
        p.restore();
        return;
    }
    if (state.page < 0) {
        p.restore();
        return;
    }

    const LaidOutPage page = layOutPage(l, pages[state.page], area);
    const Metrics& m = page.metrics;
    p.setFont(m.font);

    // Countdown dots, above the page's first line (the one they lead into).
    if (state.countIn >= 0 && state.dotsLeft > 0) {
        const double r = std::max(3.0, m.pixels * 0.22);
        const double gap = r * 3.2;
        const double totalWidth = (state.dotsLeft - 1) * gap;
        const double dotsY = page.top - r * 2.4;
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

    for (const PlacedRow& row : page.rows) {
        const Line& line = l.lines[row.line];
        double x = row.x;
        for (const int index : row.words) {
            const Word& word = line.words[index];
            const double w = m.fm.horizontalAdvance(word.text);
            const QPointF at(x, row.baseline);
            // A soft shadow for contrast, then white, then gold as far as sung.
            p.setPen(QColor(0, 0, 0, 150));
            p.drawText(at + QPointF(m.pixels * 0.05, m.pixels * 0.06), word.text);
            p.setPen(c.upcoming);
            p.drawText(at, word.text);
            const double progress = wordProgress(word, positionMs);
            if (progress > 0) {
                p.save();
                p.setClipRect(QRectF(x - 2, row.baseline - m.ascent - 4, w * progress + 2, m.height + 8),
                              Qt::IntersectClip);
                p.setPen(c.sung);
                p.drawText(at, word.text);
                p.restore();
            }
            x += w + m.space;
        }
    }
    p.restore();
}

PageLayout pageLayoutAt(const ModernLyrics& l, const QRectF& area, qint64 positionMs)
{
    PageLayout out;
    const QList<Page> pages = pagesFor(l, area.size());
    const ScreenState state = screenAt(l, pages, positionMs);
    if (state.page < 0)
        return out;
    const LaidOutPage page = layOutPage(l, pages[state.page], area);
    out.pixels = page.metrics.pixels;
    for (const PlacedRow& row : page.rows)
        out.rows.append(LyricRow{row.line, QRectF(row.x, row.baseline - page.metrics.ascent, row.width,
                                                  page.metrics.height)});
    return out;
}

TitleLayout titleLayout(const ModernLyrics& l, const QRectF& area)
{
    const TitlePage t = layOutTitle(l, area);
    TitleLayout out;
    out.titleRows = t.title.rows;
    out.artistRows = t.artist.rows;
    out.titlePixels = t.title.pixels;
    out.artistPixels = t.artist.pixels;
    // The same placement as drawRows, measured only.
    const auto measure = [&out, &area](const FittedText& f, double top) {
        const QFontMetricsF fm(f.font);
        double y = top;
        for (const QString& row : f.rows) {
            const double w = fm.horizontalAdvance(row);
            out.rects.append(QRectF(area.center().x() - w / 2, y, w, fm.height()));
            y += f.rowHeight;
        }
    };
    measure(t.title, t.top);
    measure(t.artist, t.top + rowsHeight(t.title) + t.gap);
    return out;
}

} // namespace lyrics
