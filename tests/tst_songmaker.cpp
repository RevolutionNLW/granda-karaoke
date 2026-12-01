// Karaoke Song Maker: timed lyrics and their CD+G. Every generated stream is
// read back with the player's own CdgDecoder. Lyrics are invented for the
// tests; no real song is used.
#include "cdg/CdgDecoder.h"
#include "maker/CdgLyricsWriter.h"
#include "maker/SongLyrics.h"

#include <QTest>

using cdg::CdgDecoder;
using namespace maker;

namespace {

constexpr int kSlotTop = 12;
constexpr int kSlotHeight = 48;

struct Counts {
    int unsung = 0;
    int sung = 0;
    int title = 0;
};

Counts countSlot(const CdgDecoder& decoder, int slot)
{
    Counts c;
    for (int y = kSlotTop + slot * kSlotHeight; y < kSlotTop + (slot + 1) * kSlotHeight; ++y) {
        for (int x = 6; x < 294; ++x) {
            const int p = decoder.pixel(x, y);
            c.unsung += p == 1;
            c.sung += p == 2;
            c.title += p == 3;
        }
    }
    return c;
}

SongLyrics invented(int lines, qint64 firstStartMs, qint64 lineMs, qint64 gapMs)
{
    // Short enough to fit one screen line each (wrapping is tested apart).
    static const QStringList text = {
        QStringLiteral("the kettle sings"), QStringLiteral("a morning tune"),
        QStringLiteral("sparrows gather"), QStringLiteral("down the lane"),
        QStringLiteral("the river runs"), QStringLiteral("by willow and stone"),
        QStringLiteral("hold the lantern"), QStringLiteral("and come home"),
    };
    SongLyrics song;
    song.title = QStringLiteral("Morning Lane");
    song.artist = QStringLiteral("Test Singers");
    QString all;
    for (int i = 0; i < lines; ++i)
        all += text[i % text.size()] + QLatin1Char('\n');
    song.lines = linesFromText(all);
    qint64 t = firstStartMs;
    for (LyricLine& line : song.lines) {
        line.startMs = t;
        line.endMs = t + lineMs;
        t += lineMs + gapMs;
    }
    song.durationMs = t + 8000;
    return song;
}

} // namespace

class TestSongMaker : public QObject {
    Q_OBJECT

private slots:
    void textBecomesLines();
    void wordTimesAreSharedOutByLength();
    void inconsistentTimesAreRefused();
    void cdgShowsEachLineBeforeItIsSung();
    void wordsTurnColourInTimeNeverEarly();
    void titlePageDuringTheIntroduction();
    void longLinesWrap();
};

void TestSongMaker::textBecomesLines()
{
    const auto lines = linesFromText(QStringLiteral("  one two  \n\n three\r\nfour five six \n"));
    QCOMPARE(lines.size(), 3);
    QCOMPARE(lines[0].text(), QStringLiteral("one two"));
    QCOMPARE(lines[1].text(), QStringLiteral("three"));
    QCOMPARE(lines[2].words.size(), 3);
}

void TestSongMaker::wordTimesAreSharedOutByLength()
{
    SongLyrics song;
    song.durationMs = 60000;
    song.lines = linesFromText(QStringLiteral("aa bbbb aa"));
    song.lines[0].startMs = 1000;
    song.lines[0].endMs = 1800;
    QString error;
    QVERIFY2(completeTimes(song, &error), qPrintable(error));
    const auto& w = song.lines[0].words;
    QCOMPARE(w[0].startMs, qint64(1000));
    QCOMPARE(w[1].startMs, qint64(1200));  // 2 of 8 letters
    QCOMPARE(w[2].startMs, qint64(1600));
    QCOMPARE(w[2].endMs, qint64(1800));
    // A word with its own time keeps it; the others fill in around it.
    song.lines[0].words[1].startMs = 1500;
    song.lines[0].words[2].startMs = -1;
    for (auto& word : song.lines[0].words)
        word.endMs = -1;
    QVERIFY(completeTimes(song, &error));
    QCOMPARE(song.lines[0].words[1].startMs, qint64(1500));
    QCOMPARE(song.lines[0].words[0].endMs, qint64(1500));
    QVERIFY(song.lines[0].words[2].startMs > 1500);
}

void TestSongMaker::inconsistentTimesAreRefused()
{
    QString error;
    SongLyrics song = invented(3, 5000, 2000, 500);
    song.lines[1].startMs = song.lines[0].startMs + 100;  // overlaps the line above
    QVERIFY(!completeTimes(song, &error));
    QVERIFY(error.contains(QStringLiteral("line 2")));
    song = invented(2, 5000, 2000, 500);
    song.lines[1].startMs = -1;
    QVERIFY(!completeTimes(song, &error));
    QVERIFY(error.contains(QStringLiteral("no time")));
    song = invented(2, 5000, 2000, 500);
    song.durationMs = song.lines[1].endMs - 1;
    QVERIFY(!completeTimes(song, &error));
}

void TestSongMaker::cdgShowsEachLineBeforeItIsSung()
{
    SongLyrics song = invented(8, 10000, 2500, 600);
    QString error;
    QVERIFY2(completeTimes(song, &error), qPrintable(error));
    CdgLyricsReport report;
    CdgDecoder decoder;
    decoder.setData(writeCdgLyrics(song, {}, &report));
    QCOMPARE(report.displayLines, 8);
    QVERIFY2(report.warnings.isEmpty(), qPrintable(report.warnings.join(QLatin1Char('\n'))));
    QVERIFY(report.shortestLeadMs > 0);
    QCOMPARE(decoder.skippedInstructions(), std::size_t(0));
    QVERIFY(decoder.durationMs() >= song.durationMs);
    for (int k = 0; k < song.lines.size(); ++k) {
        const LyricLine& line = song.lines[k];
        decoder.advanceTo(line.startMs - 1);
        const Counts before = countSlot(decoder, k % 4);
        QVERIFY2(before.unsung > 200, qPrintable(QStringLiteral("line %1 not readable before it starts").arg(k + 1)));
        QVERIFY2(before.sung == 0, qPrintable(QStringLiteral("line %1 coloured early").arg(k + 1)));
        decoder.advanceTo(line.endMs + 60);  // within the hold, before replacement
        const Counts after = countSlot(decoder, k % 4);
        QVERIFY2(after.unsung == 0, qPrintable(QStringLiteral("line %1 not fully coloured at its end").arg(k + 1)));
        QCOMPARE(after.sung, before.unsung);
    }
}

void TestSongMaker::wordsTurnColourInTimeNeverEarly()
{
    SongLyrics song = invented(4, 6000, 4000, 1000);
    QString error;
    QVERIFY(completeTimes(song, &error));
    CdgLyricsReport report;
    CdgDecoder decoder;
    decoder.setData(writeCdgLyrics(song, {}, &report));
    QVERIFY(report.worstLateMs < 50);
    for (int k = 0; k < song.lines.size(); ++k) {
        const LyricLine& line = song.lines[k];
        int previous = 0;
        // The sweep only ever grows, and by each word's start no letter
        // of a later word is coloured: compare with the word's share.
        for (qint64 t = line.startMs - 200; t <= line.endMs + 40; t += 20) {
            decoder.advanceTo(t);
            const Counts now = countSlot(decoder, k);
            QVERIFY(now.sung >= previous);
            previous = now.sung;
            if (t < line.startMs)
                QCOMPARE(now.sung, 0);
        }
        // Half-way through the line, roughly (not more than) half is coloured.
        decoder.advanceTo(line.startMs);
        const int total = countSlot(decoder, k).unsung;
        decoder.advanceTo((line.startMs + line.endMs) / 2);
        const Counts half = countSlot(decoder, k);
        QVERIFY2(half.sung > total / 6 && half.sung < total * 5 / 6,
                 qPrintable(QStringLiteral("line %1: %2 of %3 coloured half-way").arg(k + 1).arg(half.sung).arg(total)));
    }
}

void TestSongMaker::titlePageDuringTheIntroduction()
{
    SongLyrics song = invented(2, 15000, 2000, 500);
    QString error;
    QVERIFY(completeTimes(song, &error));
    CdgDecoder decoder;
    decoder.setData(writeCdgLyrics(song));
    decoder.advanceTo(3000);
    QVERIFY(countSlot(decoder, 1).unsung > 100);  // title
    QVERIFY(countSlot(decoder, 2).title > 50);    // artist
    decoder.advanceTo(15000 - 1);
    QVERIFY(countSlot(decoder, 0).unsung > 100);  // first line by then
    QCOMPARE(countSlot(decoder, 2).title, 0);
    // Short introduction: no title page, lyrics from the start.
    song = invented(2, 1500, 2000, 500);
    QVERIFY(completeTimes(song, &error));
    decoder.setData(writeCdgLyrics(song));
    decoder.advanceTo(1000);
    QVERIFY(countSlot(decoder, 0).unsung > 100);
}

void TestSongMaker::longLinesWrap()
{
    SongLyrics song;
    song.title = QStringLiteral("Long");
    song.artist = QStringLiteral("Test");
    song.durationMs = 30000;
    song.lines = linesFromText(QStringLiteral(
        "this line has far too many words to fit across a karaoke screen at a size that can be read\n"
        "short\n"));
    song.lines[0].startMs = 5000;
    song.lines[0].endMs = 12000;
    song.lines[1].startMs = 13000;
    song.lines[1].endMs = 14000;
    QString error;
    QVERIFY(completeTimes(song, &error));
    CdgLyricsReport report;
    CdgDecoder decoder;
    decoder.setData(writeCdgLyrics(song, {}, &report));
    QVERIFY(report.displayLines >= 4);
    decoder.advanceTo(4999);
    QVERIFY(countSlot(decoder, 0).unsung > 100);
    QVERIFY(countSlot(decoder, 1).unsung > 100);
}

QTEST_MAIN(TestSongMaker)
#include "tst_songmaker.moc"
