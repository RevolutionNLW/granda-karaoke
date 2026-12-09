#include "maker/CdgLyricsWriter.h"

#include "cdg/CdgEncoder.h"
#include "maker/CdgIntro.h"

#include <QFont>
#include <QFontMetrics>
#include <QImage>
#include <QHash>
#include <QPainter>

#include <algorithm>
#include <limits>

namespace maker {

namespace {

using cdg::CdgEncoder;

constexpr std::uint8_t kBackground = 0;
constexpr std::uint8_t kUnsung = 1;
constexpr std::uint8_t kSung = 2;
constexpr std::uint8_t kTitle = 3;
constexpr std::uint8_t kDot = 4;

// Count-in dots: a row of small blocks in the top rows of a line's place
// (above the letters).
constexpr int kDotWidth = 6;
constexpr int kDotHeight = 5;
constexpr int kDotPitch = 12;
constexpr int kDotTop = 1;

// The safe area inside the CD+G border.
constexpr int kLeft = 6;
constexpr int kTop = 12;
constexpr int kAreaWidth = 288;
constexpr int kSlots = 4;
constexpr int kSlotHeight = 48;  // four tile rows
constexpr int kMargin = 6;

struct PlacedWord {
    qint64 startMs;
    qint64 endMs;
    int x0;  // area x where the word's text begins and ends
    int x1;
};

// The longest the FKS opening is shortened by to draw a first page unseen.
constexpr qint64 kMaxHiddenPageMs = 1200;

struct DisplayLine {
    QList<PlacedWord> words;
    QImage mask;  // kAreaWidth x kSlotHeight, 255 where a letter is
    qint64 startMs = 0;
    qint64 endMs = 0;
};

QFont lyricFont(const CdgLyricsStyle& style, int pixelSize)
{
    QFont font;
    font.setFamilies(style.fontFamilies);
    font.setPixelSize(pixelSize);
    font.setBold(true);
    font.setStyleStrategy(QFont::NoAntialias);
    font.setHintingPreference(QFont::PreferFullHinting);
    return font;
}

// Renders `words` (already known to fit) centred in a slot-sized mask.
DisplayLine renderLine(const QList<TimedWord>& words, const QFont& font)
{
    const QFontMetrics metrics(font);
    const int space = metrics.horizontalAdvance(QLatin1Char(' '));
    int width = 0;
    for (int i = 0; i < words.size(); ++i)
        width += metrics.horizontalAdvance(words[i].text) + (i ? space : 0);
    int x = std::max(kMargin, (kAreaWidth - width) / 2);
    const int baseline = (kSlotHeight + metrics.ascent() - metrics.descent()) / 2;

    DisplayLine line;
    line.mask = QImage(kAreaWidth, kSlotHeight, QImage::Format_Grayscale8);
    line.mask.fill(0);
    QPainter painter(&line.mask);
    painter.setFont(font);
    painter.setPen(Qt::white);
    painter.setRenderHint(QPainter::TextAntialiasing, false);
    for (int i = 0; i < words.size(); ++i) {
        if (i)
            x += space;
        const int advance = metrics.horizontalAdvance(words[i].text);
        painter.drawText(x, baseline, words[i].text);
        line.words.append(PlacedWord{words[i].startMs, words[i].endMs, x, x + advance});
        x += advance;
    }
    painter.end();
    line.startMs = words.first().startMs;
    line.endMs = words.last().endMs;
    return line;
}

// Wraps a lyric line into lines that fit across the screen.
QList<DisplayLine> layoutLine(const LyricLine& lyric, const CdgLyricsStyle& style, QStringList* warnings)
{
    const int usable = kAreaWidth - 2 * kMargin;
    QList<DisplayLine> out;
    QList<TimedWord> current;
    int pixelSize = style.pixelSize;
    QFont font = lyricFont(style, pixelSize);
    const auto widthOf = [&](const QList<TimedWord>& words, const QFont& f) {
        const QFontMetrics m(f);
        int w = 0;
        for (int i = 0; i < words.size(); ++i)
            w += m.horizontalAdvance(words[i].text) + (i ? m.horizontalAdvance(QLatin1Char(' ')) : 0);
        return w;
    };
    for (const TimedWord& word : lyric.words) {
        QList<TimedWord> tryLine = current;
        tryLine.append(word);
        if (current.isEmpty() || widthOf(tryLine, font) <= usable) {
            current = tryLine;
        } else {
            out.append(renderLine(current, font));
            current = {word};
        }
        // A single word wider than the screen: smaller letters for this line.
        while (current.size() == 1 && widthOf(current, font) > usable && pixelSize > style.minimumPixelSize) {
            font = lyricFont(style, --pixelSize);
        }
        if (current.size() == 1 && widthOf(current, font) > usable && warnings)
            warnings->append(QStringLiteral("\"%1\" is too long to fit across the screen").arg(word.text));
    }
    if (!current.isEmpty())
        out.append(renderLine(current, font));
    const QFontMetrics metrics(font);
    for (const QChar c : lyric.text()) {
        if (!c.isSpace() && !metrics.inFont(c) && warnings) {
            warnings->append(QStringLiteral("the letter \"%1\" cannot be shown").arg(c));
            break;
        }
    }
    return out;
}

// When the colour sweep passes area x (monotonic over the line).
qint64 sweepTime(const DisplayLine& line, int x)
{
    for (int i = 0; i < line.words.size(); ++i) {
        const PlacedWord& w = line.words[i];
        if (x <= w.x0)
            return w.startMs;
        if (x <= w.x1) {
            const qint64 span = std::max<qint64>(1, w.x1 - w.x0);
            return w.startMs + (w.endMs - w.startMs) * (x - w.x0) / span;
        }
    }
    return line.endMs;
}

void paintSlot(CdgEncoder::Screen& screen, int slot, const QImage* mask, std::uint8_t colour)
{
    const int top = kTop + slot * kSlotHeight;
    for (int y = 0; y < kSlotHeight; ++y) {
        const uchar* row = mask ? mask->constScanLine(y) : nullptr;
        for (int x = 0; x < kAreaWidth; ++x) {
            const bool on = row && row[x] > 127;
            screen[static_cast<std::size_t>(top + y) * CdgEncoder::kWidth + kLeft + x] = on ? colour : kBackground;
        }
    }
}

QImage textMask(const QString& text, const QFont& font)
{
    QImage mask(kAreaWidth, kSlotHeight, QImage::Format_Grayscale8);
    mask.fill(0);
    QPainter painter(&mask);
    painter.setFont(font);
    painter.setPen(Qt::white);
    painter.drawText(QRect(0, 0, kAreaWidth, kSlotHeight), Qt::AlignCenter,
                     QFontMetrics(font).elidedText(text, Qt::ElideRight, kAreaWidth - 2 * kMargin));
    return mask;
}

} // namespace

std::vector<std::uint8_t> writeCdgLyrics(const SongLyrics& lyrics, const CdgLyricsStyle& style,
                                         CdgLyricsReport* report, const QList<CdgCountIn>& countIns)
{
    CdgLyricsReport local;
    CdgLyricsReport& r = report ? *report : local;
    r = CdgLyricsReport{};

    QList<DisplayLine> lines;
    QList<int> lyricOf;  // the lyric line of each display line
    for (int i = 0; i < lyrics.lines.size(); ++i) {
        for (const DisplayLine& d : layoutLine(lyrics.lines[i], style, &r.warnings)) {
            lines.append(d);
            lyricOf.append(i);
        }
    }
    // The count-in before each display line (the first of the lyric line
    // that starts at or just after its entrance).
    QHash<int, CdgCountIn> countInBefore;
    for (const CdgCountIn& c : countIns) {
        if (c.dotsMs.isEmpty())
            continue;
        for (int k = 0; k < lines.size(); ++k) {
            if (lines[k].startMs >= c.entranceMs - 1) {
                if (k == 0 || lyricOf[k - 1] != lyricOf[k])
                    countInBefore.insert(k, c);
                break;
            }
        }
    }
    r.displayLines = static_cast<int>(lines.size());

    CdgEncoder encoder;
    const qint64 start = std::max<qint64>(0, style.fksIntroMs);
    std::array<std::uint32_t, 16> palette{};
    palette.fill(style.background);
    palette[kBackground] = style.background;
    palette[kUnsung] = style.unsung;
    palette[kSung] = style.sung;
    palette[kTitle] = style.titleColour;
    palette[kDot] = style.sung;

    const qint64 firstStart = lines.isEmpty() ? lyrics.durationMs : lines.first().startMs;
    qint64 lyricsFrom = std::max<qint64>(start, firstStart - style.leadMs);
    // The first page is up before any of its count-in dots are due.
    for (auto it = countInBefore.cbegin(); it != countInBefore.cend(); ++it) {
        if (it.key() < kSlots) {
            const QList<qint64>& d = it.value().dotsMs;
            const qint64 beat = d.size() > 1 ? d[1] - d[0] : 600;
            lyricsFrom = std::min(lyricsFrom, std::max<qint64>(start, d.first() - beat - 250));
        }
    }
    // Title page while the introduction plays (if there is time to read it).
    const bool titlePage = lyricsFrom - start >= 2000;
    if (!titlePage)
        lyricsFrom = start;

    if (start > 0) {
        // The FKS opening. When the singing starts at once, the first page
        // is drawn unseen while the opening is black (all its colours are)
        // and appears whole at `start` with the song's colours: the opening
        // gives up the time that takes (at most kMaxHiddenPageMs).
        CdgEncoder::Screen firstPage;
        qint64 openingEnd = start;
        if (!titlePage && !lines.isEmpty()) {
            firstPage.assign(static_cast<std::size_t>(CdgEncoder::kWidth) * CdgEncoder::kHeight, kBackground);
            for (int k = 0; k < std::min<int>(kSlots, static_cast<int>(lines.size())); ++k)
                paintSlot(firstPage, k, &lines[k].mask, kUnsung);
            CdgEncoder probe;
            probe.clear(0, kBackground);
            const qint64 needed = CdgEncoder::packetTimeMs(probe.drawScreen(0, firstPage)) + 40;
            openingEnd = start - std::min(needed, kMaxHiddenPageMs);
        }
        drawFksIntro(encoder, openingEnd);
        if (!firstPage.empty()) {
            encoder.clear(openingEnd, kBackground);
            encoder.drawScreen(openingEnd, firstPage);
            lyricsFrom = CdgEncoder::packetTimeMs(encoder.setPalette(start, palette));
        } else {
            encoder.setPalette(start, palette);
            encoder.clear(start, kBackground);
        }
    } else {
        encoder.setPalette(start, palette);
        encoder.clear(start, kBackground);
    }
    if (titlePage) {
        CdgEncoder::Screen title = encoder.screen();
        const QImage name = textMask(lyrics.title, lyricFont(style, style.pixelSize));
        const QImage by = textMask(lyrics.artist, lyricFont(style, std::max(style.minimumPixelSize, style.pixelSize * 2 / 3)));
        paintSlot(title, 1, &name, kUnsung);
        paintSlot(title, 2, &by, kTitle);
        encoder.drawScreen(start, title);
        encoder.clear(lyricsFrom, kBackground);
    }

    r.shortestLeadMs = std::numeric_limits<qint64>::max();
    for (int k = 0; k < lines.size(); ++k) {
        const DisplayLine& line = lines[k];
        const int slot = k % kSlots;
        // The first page appears together; later lines take the place of the
        // line four before them once that one has been sung.
        const qint64 drawAt = k < kSlots ? lyricsFrom : lines[k - kSlots].endMs + style.holdMs;
        CdgEncoder::Screen next = encoder.screen();
        paintSlot(next, slot, &line.mask, kUnsung);
        const std::size_t drawn = encoder.drawScreen(drawAt, next);
        r.shortestLeadMs = std::min(r.shortestLeadMs, line.startMs - CdgEncoder::packetTimeMs(drawn));
        // Count-in dots above it: all shown a beat before the first goes,
        // then one gone on each beat (asked for before this line's colour
        // changes, so they keep their order on screen).
        if (countInBefore.contains(k)) {
            const QList<qint64>& dots = countInBefore.value(k).dotsMs;
            const int n = std::min<int>(int(dots.size()), (kAreaWidth - kMargin * 2 + kDotPitch - kDotWidth) / kDotPitch);
            const int width = n * kDotPitch - (kDotPitch - kDotWidth);
            const int x0 = kLeft + (kAreaWidth - width) / 2;
            const int y0 = kTop + slot * kSlotHeight + kDotTop;
            const CdgEncoder::Screen under = encoder.screen();
            const auto dotPixels = [&](CdgEncoder::Screen& screen, int i, bool on) {
                for (int y = y0; y < y0 + kDotHeight; ++y) {
                    for (int x = x0 + i * kDotPitch; x < x0 + i * kDotPitch + kDotWidth; ++x) {
                        const std::size_t at = static_cast<std::size_t>(y) * CdgEncoder::kWidth + static_cast<std::size_t>(x);
                        screen[at] = on ? kDot : under[at];
                    }
                }
            };
            CdgEncoder::Screen shown = under;
            for (int i = 0; i < n; ++i)
                dotPixels(shown, i, true);
            const qint64 beat = dots.size() > 1 ? dots[1] - dots[0] : 600;
            encoder.drawScreen(std::max<qint64>(start, dots.first() - beat), shown);
            // With more dots than fit, the first ones go before any is shown.
            const int skipped = int(dots.size()) - n;
            for (int i = 0; i < n; ++i) {
                dotPixels(shown, i, false);
                encoder.drawScreen(dots[skipped + i], shown);
            }
        }
        // The colour sweep: each tile column changes once the sweep has
        // passed all of it.
        const int firstRow = (kTop + slot * kSlotHeight) / CdgEncoder::kTileHeight;
        const int lastRow = firstRow + kSlotHeight / CdgEncoder::kTileHeight - 1;
        for (int column = kLeft / CdgEncoder::kTileWidth; column < (kLeft + kAreaWidth) / CdgEncoder::kTileWidth;
             ++column) {
            const int areaRight = (column + 1) * CdgEncoder::kTileWidth - kLeft;
            encoder.recolour(sweepTime(line, areaRight), column, firstRow, lastRow, kUnsung, kSung);
        }
    }
    if (lines.isEmpty())
        r.shortestLeadMs = 0;
    r.worstLateMs = encoder.latenessMs();
    if (r.shortestLeadMs < 0)
        r.warnings.append(QStringLiteral("some lines appear after they start: lines follow each other very quickly"));
    // A clean screen at the end.
    if (!lines.isEmpty() && lines.last().endMs + 3000 < lyrics.durationMs)
        encoder.clear(lines.last().endMs + 3000, kBackground);
    return encoder.finish(lyrics.durationMs);
}

} // namespace maker
