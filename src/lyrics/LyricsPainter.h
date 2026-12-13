#pragma once

#include "lyrics/FksIntro.h"
#include "lyrics/ModernLyrics.h"

#include <QColor>
#include <QList>
#include <QRectF>
#include <QSizeF>
#include <QStringList>

#include <functional>
#include <memory>

class QPainter;

// Paints the modern lyrics screen (dark background, white lyrics turning gold
// as they are sung, countdown dots before entrances) for one audio position,
// at whatever size and pixel density the painter has: text is drawn, not
// scaled, so it stays crisp. Shows nothing ahead of positionMs: a word turns
// gold only as far as the audio has reached.
//
// The lyrics are shown a page at a time, as on a karaoke machine: a page of
// up to four lines stays still, each line in its place, while it is sung;
// sung lines stay on it, gold, until the whole page is finished; then the
// next page takes its place at once (or, after a break, a few seconds before
// its first word, or as its count-in starts).
namespace lyrics {

struct PaintColours {
    QColor backgroundTop{0x0b, 0x0d, 0x12};
    QColor backgroundBottom{0x17, 0x1a, 0x23};
    QColor upcoming{0xf5, 0xf5, 0xf2};
    QColor sung{0xe8, 0xb8, 0x4a};
    QColor dim{0x9a, 0x9e, 0xa8};
};

inline constexpr int kMaxLinesPerPage = 4;

// A page: lines shown together, and when.
struct Page {
    int firstLine = 0;
    int lineCount = 0;
    qint64 showMs = 0;  // shown from here (before the first page: the title)
    qint64 endMs = 0;   // until here: its last word, or the next page's first word if sooner
    bool breakBefore = false;  // the time between the page before and showMs is an instrumental break
};

// How many lines a page may hold. fits (when given) says whether lines
// [firstLine, firstLine + count) fit the screen together; a single line is
// always given a page of its own (its letters are made smaller if need be).
struct PageLimits {
    int maxLines = kMaxLinesPerPage;
    std::function<bool(int firstLine, int count)> fits;
};

// The pages of a song: a new page after each break (a long gap or an
// instrumental section) and at each count-in, and otherwise as even as the
// gaps between lines allow (no page of a single line where that can be
// helped).
QList<Page> pagesOf(const ModernLyrics& lyrics, const PageLimits& limits = {});

// The pages for a screen of this size (lines that need two rows there take
// more room).
QList<Page> pagesFor(const ModernLyrics& lyrics, const QSizeF& area);

// What is on screen at a position (also used by tests).
struct ScreenState {
    int page = -1;           // the page shown, -1: none
    int firstLine = -1;      // index of the topmost lyric line shown, -1: none
    int lineCount = 0;       // lyric lines shown
    int countIn = -1;        // count-in whose dots are shown, -1: none
    int dotsLeft = 0;        // dots still shown
    bool titlePage = false;
    bool instrumental = false;
    bool fksIntro = false;   // the FKS opening card (before the music starts)
};

ScreenState screenAt(const ModernLyrics& lyrics, const QList<Page>& pages, qint64 positionMs);
// With the pages of pagesOf(lyrics) (every line one row).
ScreenState screenAt(const ModernLyrics& lyrics, qint64 positionMs);

// How far (0..1) a word is sung at positionMs.
double wordProgress(const Word& word, qint64 positionMs);

// Letters as the eye sees them (an accented letter or an emoji is one).
int letterCount(const QString& text);

// For tests: a word wider than the screen is shown over several rows; the
// rows of word `word` of line `line` at this size, as (text, gold 0..1).
QList<QPair<QString, double>> wordRowsAt(const ModernLyrics& lyrics, const QRectF& area, int line, int word,
                                         qint64 positionMs);

// The pages of one song at one size, and where everything on them goes,
// kept between paints (only the gold changes as the song plays). Clear it
// when the lyrics change (a different lyrics object or size is noticed by
// itself).
struct PageCacheData;
class PageCache {
public:
    PageCache();
    ~PageCache();
    PageCache(const PageCache&) = delete;
    PageCache& operator=(const PageCache&) = delete;
    void clear();
    const QList<Page>& pages(const ModernLyrics& lyrics, const QRectF& area);
    PageCacheData& data() { return *m_data; }

private:
    std::unique_ptr<PageCacheData> m_data;
};

void paintLyrics(QPainter& painter, const QRectF& area, const ModernLyrics& lyrics, qint64 positionMs,
                 const PaintColours& colours = {}, PageCache* cache = nullptr);

// For tests: where each shown lyric line's words are (one rectangle per row)
// and their letter size, at this size and position.
struct LyricRow {
    int line = -1;
    QRectF rect;
};
struct PageLayout {
    QList<LyricRow> rows;
    double pixels = 0;
};
PageLayout pageLayoutAt(const ModernLyrics& lyrics, const QRectF& area, qint64 positionMs);

// For tests: the title page's rows (title then artist) and letter sizes.
struct TitleLayout {
    QStringList titleRows;
    QStringList artistRows;
    double titlePixels = 0;
    double artistPixels = 0;
    QList<QRectF> rects;  // every row, title first
};
TitleLayout titleLayout(const ModernLyrics& lyrics, const QRectF& area);

// The small FKS logo kept in a corner after the opening (songs with the FKS
// opening only), where paintLyrics puts it at this size and position.
FksCornerLogo fksCornerLogoFor(const ModernLyrics& lyrics, const QRectF& area, qint64 positionMs);
// For tests: where everything paintLyrics shows at this position is.
QList<QRectF> shownRectsAt(const ModernLyrics& lyrics, const QRectF& area, qint64 positionMs);

} // namespace lyrics
