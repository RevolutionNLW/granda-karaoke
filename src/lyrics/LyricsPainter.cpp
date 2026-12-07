#include "lyrics/LyricsPainter.h"

#include <QFont>
#include <QFontMetricsF>
#include <QHash>
#include <QLinearGradient>
#include <QPainter>
#include <QTextBoundaryFinder>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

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

// When a line's singing ends: its last word's end (a line may be given a
// later end of its own; the page does not wait for that).
qint64 sungEnd(const Line& line)
{
    if (line.words.isEmpty())
        return line.endMs;
    qint64 end = line.words.first().endMs;
    for (const Word& w : line.words)
        end = std::max(end, w.endMs);
    return end;
}

// When a line's singing starts: its first word (or its own start).
qint64 sungStart(const Line& line)
{
    qint64 start = line.startMs;
    for (const Word& w : line.words)
        start = std::min(start, w.startMs);
    return start;
}

const Section* instrumentalAt(const ModernLyrics& l, qint64 positionMs)
{
    for (const Section& s : l.sections) {
        if (s.kind == QLatin1String("instrumental") && positionMs >= s.startMs && positionMs < s.endMs)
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

// Items (words, or parts of a word too wide for a row) put in rows no wider
// than maxWidth; gapBefore: the space before an item when it is not first
// in its row. Returns each row's item indexes.
QList<QList<int>> greedyRows(const QList<double>& widths, const QList<double>& gapBefore, double maxWidth)
{
    QList<QList<int>> rows;
    QList<int> row;
    double width = 0;
    for (int i = 0; i < widths.size(); ++i) {
        const double next = row.isEmpty() ? widths[i] : width + gapBefore[i] + widths[i];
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

// As few rows as fit, as even in length as that number allows.
QList<QList<int>> balancedRows(const QList<double>& widths, const QList<double>& gapBefore, double maxWidth)
{
    QList<QList<int>> rows = greedyRows(widths, gapBefore, maxWidth);
    if (rows.size() <= 1)
        return rows;
    // The narrowest width that still needs no more rows.
    double low = *std::max_element(widths.begin(), widths.end());
    double high = maxWidth;
    if (low >= high)
        return rows;
    for (int i = 0; i < 24 && high - low > 0.5; ++i) {
        const double mid = (low + high) / 2;
        if (greedyRows(widths, gapBefore, mid).size() <= rows.size())
            high = mid;
        else
            low = mid;
    }
    return greedyRows(widths, gapBefore, high);
}

double rowWidth(const QList<double>& widths, const QList<double>& gapBefore, const QList<int>& row)
{
    double w = 0;
    for (int k = 0; k < row.size(); ++k)
        w += widths[row[k]] + (k > 0 ? gapBefore[row[k]] : 0);
    return w;
}

// Where a text too wide for maxWidth is cut, between letters (as the eye
// sees them): each part as wide as fits. (from, length) of each part.
QList<QPair<int, int>> partsOf(const QString& text, const QFontMetricsF& fm, double maxWidth)
{
    if (text.size() <= 1 || fm.horizontalAdvance(text) <= maxWidth)
        return {{0, int(text.size())}};
    QList<QPair<int, int>> parts;
    QTextBoundaryFinder letters(QTextBoundaryFinder::Grapheme, text);
    int start = 0;
    int lastFit = -1;  // the furthest boundary after start that fits
    for (qsizetype b = letters.toNextBoundary(); b != -1; b = letters.toNextBoundary()) {
        const int at = int(b);
        if (fm.horizontalAdvance(text.mid(start, at - start)) <= maxWidth || lastFit < 0) {
            lastFit = at;
            continue;
        }
        parts.append({start, lastFit - start});
        start = lastFit;
        lastFit = at;
    }
    if (start < text.size())
        parts.append({start, int(text.size()) - start});
    return parts;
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

// A word, or the part of one that fits a row (a word wider than the screen
// is shown over several rows, turning gold across them in turn).
struct Piece {
    int word = -1;
    int from = 0;
    int length = 0;
    QString text;
    double width = 0;
    double x = 0;  // once placed
};

struct LineRows {
    QList<QList<Piece>> rows;
    double widest = 0;
};

LineRows rowsOfLine(const Line& line, const Metrics& m, double maxWidth)
{
    QList<Piece> pieces;
    QList<double> widths;
    QList<double> gaps;
    bool split = false;
    for (int i = 0; i < line.words.size(); ++i) {
        const QString& text = line.words[i].text;
        const QList<QPair<int, int>> parts = partsOf(text, m.fm, maxWidth);
        split = split || parts.size() > 1;
        for (int k = 0; k < parts.size(); ++k) {
            Piece piece;
            piece.word = i;
            piece.from = parts[k].first;
            piece.length = parts[k].second;
            piece.text = parts.size() == 1 ? text : text.mid(piece.from, piece.length);
            piece.width = m.fm.horizontalAdvance(piece.text);
            pieces.append(piece);
            widths.append(piece.width);
            gaps.append(k == 0 ? m.space : 0.0);  // no space inside a word
        }
    }
    // Even rows for ordinary lines; a word cut into parts keeps them as cut.
    const QList<QList<int>> rows = split ? greedyRows(widths, gaps, maxWidth) : balancedRows(widths, gaps, maxWidth);
    LineRows out;
    for (const QList<int>& row : rows) {
        QList<Piece> placed;
        for (const int i : row)
            placed.append(pieces[i]);
        out.widest = std::max(out.widest, rowWidth(widths, gaps, row));
        out.rows.append(placed);
    }
    return out;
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
    QList<Piece> pieces;
    double baseline = 0;
    double left = 0;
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
    QList<LineRows> lines;
    double height = 0;
    // The usual size; smaller only for a page that does not fit (a single
    // very long line). A word wider than the screen is cut into rows, so
    // only the height can need smaller letters.
    for (int attempt = 0; attempt < 40; ++attempt) {
        out.metrics = metricsAt(pixels);
        lines.clear();
        int rows = 0;
        for (int i = page.firstLine; i < page.firstLine + page.lineCount; ++i) {
            lines.append(rowsOfLine(l.lines[i], out.metrics, maxWidth));
            rows += int(lines.last().rows.size());
        }
        height = blockHeight(rows, page.lineCount, out.metrics);
        if (height <= lyricHeightAvailable(area.size(), pixels) || pixels <= kMinPixels)
            break;
        pixels = std::max(kMinPixels, pixels * 0.92);
    }
    const Metrics& m = out.metrics;
    out.top = area.top() + std::max(0.0, (area.height() - height) / 2);
    double y = out.top;
    for (int k = 0; k < lines.size(); ++k) {
        for (const QList<Piece>& row : lines[k].rows) {
            PlacedRow placed;
            placed.line = page.firstLine + k;
            placed.pieces = row;
            double width = 0;
            for (int i = 0; i < row.size(); ++i)
                width += row[i].width + (i > 0 && row[i].from == 0 ? m.space : 0);
            placed.width = width;
            placed.left = area.center().x() - width / 2;
            double x = placed.left;
            for (int i = 0; i < placed.pieces.size(); ++i) {
                if (i > 0 && placed.pieces[i].from == 0)
                    x += m.space;
                placed.pieces[i].x = x;
                x += placed.pieces[i].width;
            }
            placed.baseline = y + m.ascent;
            out.rows.append(placed);
            y += m.rowStep;
        }
        y += m.lineGap;
    }
    return out;
}

// Text made to fit a width: smaller first (to four fifths), then on more
// rows (up to maxRows), evenly, then smaller again, and only at half size
// on more rows still. Never wider than the width; every letter kept (a
// word wider than the width is cut between letters).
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

FittedText fitText(const QString& text, double pixels, bool bold, double maxWidth, int maxRows, double maxHeight)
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
        const QString joined = pieces.join(QLatin1Char(' '));
        if (fm.horizontalAdvance(joined) <= maxWidth) {
            out.rows = {joined};
            return out;
        }
        const bool last = px <= kMinPixels;
        if (scale > 0.8 && !last)
            continue;
        // A bracketed piece too wide for a row of its own is broken into its
        // words; a word too wide, between its letters.
        QStringList tokens;
        QList<double> widths;
        QList<double> gaps;
        const double space = fm.horizontalAdvance(QLatin1Char(' '));
        for (const QString& piece : pieces) {
            const QStringList words = piece.contains(QLatin1Char(' ')) && fm.horizontalAdvance(piece) > maxWidth
                                          ? piece.split(QLatin1Char(' '))
                                          : QStringList{piece};
            for (const QString& word : words) {
                const QList<QPair<int, int>> parts = partsOf(word, fm, maxWidth);
                for (int k = 0; k < parts.size(); ++k) {
                    tokens.append(word.mid(parts[k].first, parts[k].second));
                    widths.append(fm.horizontalAdvance(tokens.last()));
                    gaps.append(k == 0 ? space : 0.0);
                }
            }
        }
        const QList<QList<int>> rows = balancedRows(widths, gaps, maxWidth);
        const bool fewEnough = int(rows.size()) <= maxRows;
        const bool lowEnough = scale < 0.5 && double(rows.size()) * out.rowHeight <= maxHeight;
        if (fewEnough || lowEnough || last) {
            for (const QList<int>& row : rows) {
                QString line;
                for (int k = 0; k < row.size(); ++k) {
                    if (k > 0 && gaps[row[k]] > 0)
                        line += QLatin1Char(' ');
                    line += tokens[row[k]];
                }
                out.rows.append(line);
            }
            return out;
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
        p.drawText(QPointF(area.center().x() - w / 2, y + t.ascent), row);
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
    const double room = area.height() * 0.9;
    TitlePage t;
    for (double scale = 1.0;; scale *= 0.9) {
        t.title = fitText(l.title, unit * 1.15 * scale, true, maxWidth, 3, room * 0.65);
        t.artist = fitText(l.artist, unit * 0.7 * scale, false, maxWidth, 2, room * 0.3);
        t.gap = t.title.rows.isEmpty() || t.artist.rows.isEmpty() ? 0 : unit * 0.3 * scale;
        const double height = rowsHeight(t.title) + t.gap + rowsHeight(t.artist);
        if (height <= room || unit * 0.7 * scale <= kMinPixels) {
            t.top = area.top() + std::max(0.0, (area.height() - height) / 2);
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
    const qint64 gap = sungStart(l.lines[before]) - sungEnd(l.lines[before - 1]);
    if (gap < 250)
        return 3;
    if (gap < 800)
        return 1.5;
    if (gap >= 2500)
        return -1.5;
    return 0;
}

} // namespace

// What the cache keeps: the pages, each page laid out once it is shown, and
// the title page and break label.
struct PageCacheData {
    const ModernLyrics* lyrics = nullptr;
    qsizetype lines = -1;
    QSizeF size;
    QList<Page> pages;
    QHash<int, LaidOutPage> laidOut;
    std::optional<TitlePage> title;
    QString label;
    std::optional<FittedText> labelText;
};

PageCache::PageCache()
    : m_data(std::make_unique<PageCacheData>())
{
}

PageCache::~PageCache() = default;

void PageCache::clear()
{
    *m_data = PageCacheData{};
}

const QList<Page>& PageCache::pages(const ModernLyrics& l, const QSizeF& area)
{
    PageCacheData& d = *m_data;
    if (d.lyrics != &l || d.lines != l.lines.size() || d.size != area) {
        d = PageCacheData{};
        d.pages = pagesFor(l, area);
        d.lyrics = &l;
        d.lines = l.lines.size();
        d.size = area;
    }
    return d.pages;
}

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
        const qint64 previousEnd = sungEnd(l.lines[k - 1]);
        const qint64 start = sungStart(l.lines[k]);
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
        qint64 end = sungEnd(first);
        for (int i = p.firstLine; i < p.firstLine + p.lineCount; ++i)
            end = std::max(end, sungEnd(l.lines[i]));
        if (k + 1 < pages.size())
            end = std::min(end, sungStart(l.lines[pages[k + 1].firstLine]));
        qint64 lead = sungStart(first) - kLeadMs;
        if (countInOf[p.firstLine] >= 0)
            lead = std::min(lead, countInShownFrom(l.countIns[countInOf[p.firstLine]]));
        if (k == 0) {
            p.showMs = lead;
        } else {
            const Page& before = pages[k - 1];
            const qint64 previousSungEnd = sungEnd(l.lines[p.firstLine - 1]);
            if (breakScreenBetween(l, previousSungEnd, sungStart(first)) && lead > before.endMs) {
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
        rows.append(int(std::max<qsizetype>(1, rowsOfLine(line, m, maxWidth).rows.size())));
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

namespace {

// How far a piece of a word is gold: the word's own progress, across its
// parts in turn when it is cut over several rows.
double pieceProgress(const Word& word, const Piece& piece, qint64 positionMs)
{
    const double progress = wordProgress(word, positionMs);
    const qsizetype total = word.text.size();
    if (piece.from == 0 && piece.length >= total)
        return progress;
    const double letters = progress * double(total);
    return std::clamp((letters - piece.from) / double(std::max(1, piece.length)), 0.0, 1.0);
}

} // namespace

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

    PageCache own;
    PageCache& pc = cache ? *cache : own;
    const QList<Page>& pages = pc.pages(l, area.size());
    PageCacheData& d = pc.data();
    const ScreenState state = screenAt(l, pages, positionMs);

    if (state.titlePage) {
        if (!d.title)
            d.title = layOutTitle(l, area);
        const TitlePage& t = *d.title;
        drawRows(p, t.title, area, t.top, c.upcoming);
        drawRows(p, t.artist, area, t.top + rowsHeight(t.title) + t.gap, c.sung);
        p.restore();
        return;
    }
    if (state.instrumental) {
        const Section* section = instrumentalAt(l, positionMs);
        const QString label = section && !section->label.isEmpty() ? section->label : QStringLiteral("Instrumental");
        if (!d.labelText || d.label != label) {
            d.label = label;
            d.labelText = fitText(QStringLiteral("♪  %1  ♪").arg(label), titleUnit(area.size()) * 0.6, false,
                                  area.width() * 0.88, 2, area.height() * 0.5);
        }
        drawRows(p, *d.labelText, area, area.center().y() - rowsHeight(*d.labelText) / 2, c.dim);
        p.restore();
        return;
    }
    if (state.page < 0) {
        p.restore();
        return;
    }

    auto laid = d.laidOut.find(state.page);
    if (laid == d.laidOut.end())
        laid = d.laidOut.insert(state.page, layOutPage(l, pages[state.page], area));
    const LaidOutPage& page = *laid;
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

    const QColor shadow(0, 0, 0, 150);
    const QPointF shadowOffset(m.pixels * 0.05, m.pixels * 0.06);
    for (const PlacedRow& row : page.rows) {
        const Line& line = l.lines[row.line];
        for (const Piece& piece : row.pieces) {
            const QPointF at(piece.x, row.baseline);
            // A soft shadow for contrast, then white, then gold as far as sung.
            p.setPen(shadow);
            p.drawText(at + shadowOffset, piece.text);
            p.setPen(c.upcoming);
            p.drawText(at, piece.text);
            const double progress = pieceProgress(line.words[piece.word], piece, positionMs);
            if (progress > 0) {
                p.save();
                p.setClipRect(QRectF(piece.x - 2, row.baseline - m.ascent - 4, piece.width * progress + 2,
                                     m.height + 8),
                              Qt::IntersectClip);
                p.setPen(c.sung);
                p.drawText(at, piece.text);
                p.restore();
            }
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
        out.rows.append(LyricRow{row.line, QRectF(row.left, row.baseline - page.metrics.ascent, row.width,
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
