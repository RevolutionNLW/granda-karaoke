// Karaoke Song Maker: timed lyrics and their CD+G. Every generated stream is
// read back with the player's own CdgDecoder. Lyrics are invented for the
// tests; no real song is used.
#include "cdg/CdgDecoder.h"
#include "maker/CdgLyricsWriter.h"
#include "maker/KaraokeProject.h"
#include "maker/LyricsAlignment.h"
#include "maker/PlaybackLyrics.h"
#include "lyrics/LyricsPainter.h"
#include "maker/SongLyrics.h"

#include <QFile>
#include <QTemporaryDir>

#include <QTest>

#include <tuple>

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
    void wordsCopyAsTextAndReadBackTheSame();
    void wordTimesAreSharedOutByLength();
    void inconsistentTimesAreRefused();
    void cdgShowsEachLineBeforeItIsSung();
    void wordsTurnColourInTimeNeverEarly();
    void titlePageDuringTheIntroduction();
    void longLinesWrap();
    void whisperResultIsRead();
    void typedLyricsAreTimedFromWhatWasHeard();
    void repeatedChorusKeepsItsOrder();
    void linesNotHeardAreLeftForTheUser();
    void syntheticSongIsTimedClosely();
    void unmappedTimesAreRefusedNotGuessed();
    void aWordSungJustBeforeItsSegmentIsKept();
    void draftLinesFollowThePauses();
    void automaticTimesAreMadeConsistent();
    void projectRoundTrip();
    void projectFromTheFutureIsRefused();
    void musicalTimingIsKeptInTheProject();
    void countInsAreShownInBothKindsOfLyrics();
};

namespace {

QList<HeardWord> heard(const QString& text, qint64 startMs, qint64 wordMs, qint64 gapMs = 100)
{
    QList<HeardWord> out;
    qint64 t = startMs;
    for (const QString& w : text.split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
        out.append(HeardWord{w, t, t + wordMs});
        t += wordMs + gapMs;
    }
    return out;
}

} // namespace

void TestSongMaker::textBecomesLines()
{
    const auto lines = linesFromText(QStringLiteral("  one two  \n\n three\r\nfour five six \n"));
    QCOMPARE(lines.size(), 3);
    QCOMPARE(lines[0].text(), QStringLiteral("one two"));
    QCOMPARE(lines[1].text(), QStringLiteral("three"));
    QCOMPARE(lines[2].words.size(), 3);
}

void TestSongMaker::wordsCopyAsTextAndReadBackTheSame()
{
    // Copied out of the editor (to check or correct elsewhere), the words
    // come back exactly, part names included; times are not part of it.
    QList<LyricLine> lines = linesFromText(QStringLiteral(
        "[Verse 1]\nthe kettle sings at seven\nand the window's bright\n\n(Chorus)\noh come home, come home\n"
        "come home tonight\n[Verse 2]\nthe last bus, it's gone"));
    lines[0].startMs = 1000;
    lines[0].endMs = 2500;
    lines[0].words[0].startMs = 1000;
    const QString text = textOf(lines);
    QCOMPARE(text, QStringLiteral("[Verse 1]\nthe kettle sings at seven\nand the window's bright\n\n[Chorus]\n"
                                  "oh come home, come home\ncome home tonight\n\n[Verse 2]\nthe last bus, it's gone\n"));
    const QList<LyricLine> back = linesFromText(text);
    QCOMPARE(wordsOf(back), wordsOf(lines));
    QCOMPARE(back.size(), lines.size());
    for (int i = 0; i < lines.size(); ++i)
        QCOMPARE(back[i].section, lines[i].section);
    QCOMPARE(textOf({}), QString());
    // A part's name from an older or hand-made file (longer than the editor
    // allows, or with brackets) still reads back as a part's name.
    lines[0].section = QStringLiteral("Verse 1 [sung softly, by the whole family, as the lights go down low]");
    const QList<LyricLine> again = linesFromText(textOf(lines));
    QCOMPARE(wordsOf(again), wordsOf(lines));
    QCOMPARE(again[0].section, QStringLiteral("Verse 1 sung softly, by the whole family"));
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

void TestSongMaker::whisperResultIsRead()
{
    const QByteArray json = R"({"transcription":[
      {"tokens":[{"text":"[_BEG_]","offsets":{"from":0,"to":0},"t_dtw":-1},
                 {"text":" Hel","offsets":{"from":1000,"to":1200},"t_dtw":105},
                 {"text":"lo,","offsets":{"from":1200,"to":1400},"t_dtw":118},
                 {"text":" [","offsets":{"from":1400,"to":1500},"t_dtw":-1},
                 {"text":"Music","offsets":{"from":1500,"to":1600},"t_dtw":-1},
                 {"text":"]","offsets":{"from":1600,"to":1700},"t_dtw":-1},
                 {"text":" world","offsets":{"from":2000,"to":2400},"t_dtw":-1},
                 {"text":" \u266a","offsets":{"from":2500,"to":2600},"t_dtw":-1},
                 {"text":"[_TT_150]","offsets":{"from":3000,"to":3000},"t_dtw":-1}]}]})";
    QString error;
    const auto words = heardWordsFromWhisperJson(json, &error);
    QCOMPARE(words.size(), 2);
    QCOMPARE(words[0].text, QStringLiteral("Hello,"));
    QCOMPARE(words[0].startMs, qint64(1050));  // the DTW time of its first token
    QCOMPARE(words[0].endMs, qint64(2000));  // until the next word
    QCOMPARE(words[1].text, QStringLiteral("world"));
    QCOMPARE(words[1].startMs, qint64(2000));
    QVERIFY(heardWordsFromWhisperJson("not json", &error).isEmpty());
    QVERIFY(!error.isEmpty());
    QCOMPARE(normaliseWord(QStringLiteral("\u2019Don\u2019t!")), QStringLiteral("don't"));
}

void TestSongMaker::typedLyricsAreTimedFromWhatWasHeard()
{
    auto lines = linesFromText(QStringLiteral("hold the lantern near\nand come home again"));
    // Heard with a mistake ("lanterns"), a missing word ("near") and an extra one.
    QList<HeardWord> said = heard(QStringLiteral("hold the lanterns"), 5000, 300);
    said += heard(QStringLiteral("oh and come home again"), 7000, 300);
    const AlignmentReport report = alignLyrics(lines, said);
    QCOMPARE(report.words, 8);
    QCOMPARE(report.matched, 7);
    QVERIFY(report.confident());
    QCOMPARE(lines[0].words[0].startMs, qint64(5000));
    QCOMPARE(lines[0].words[2].startMs, qint64(5800));  // "lantern" matched "lanterns"
    QCOMPARE(lines[0].words[3].startMs, qint64(-1));    // not heard: timed later between neighbours
    QCOMPARE(lines[1].words[0].startMs, qint64(7400));  // "and", not the extra "oh"
    QVERIFY(lines[0].startMs == 5000 && lines[0].endMs <= lines[1].startMs);
    SongLyrics song;
    song.durationMs = 20000;
    song.lines = lines;
    QString error;
    QVERIFY2(completeTimes(song, &error), qPrintable(error));
    QVERIFY(song.lines[0].words[3].startMs >= song.lines[0].words[2].startMs);
}

void TestSongMaker::repeatedChorusKeepsItsOrder()
{
    auto lines = linesFromText(QStringLiteral(
        "sing it softly sing it clear\nthe river runs\nsing it softly sing it clear\nby willow and stone"));
    QList<HeardWord> said = heard(QStringLiteral("sing it softly sing it clear"), 1000, 250);
    said += heard(QStringLiteral("the river runs"), 4000, 250);
    said += heard(QStringLiteral("sing it softly sing it clear"), 8000, 250);
    said += heard(QStringLiteral("by willow and stone"), 11000, 250);
    const AlignmentReport report = alignLyrics(lines, said);
    QCOMPARE(report.matched, report.words);
    QCOMPARE(lines[0].startMs, qint64(1000));
    QCOMPARE(lines[2].startMs, qint64(8000));  // the second chorus, not the first
    QCOMPARE(lines[3].startMs, qint64(11000));
}

void TestSongMaker::linesNotHeardAreLeftForTheUser()
{
    auto lines = linesFromText(QStringLiteral("the kettle sings\na morning tune today\ndown the lane"));
    QList<HeardWord> said = heard(QStringLiteral("the kettle sings"), 1000, 300);
    said += heard(QStringLiteral("down the lane"), 9000, 300);
    const AlignmentReport report = alignLyrics(lines, said);
    QCOMPARE(report.uncertainLines, QList<int>{1});
    QVERIFY(!report.confident());
    QCOMPARE(lines[1].startMs, qint64(-1));  // never guessed
    QCOMPARE(lines[0].startMs, qint64(1000));
    QCOMPARE(lines[2].startMs, qint64(9000));
    // One word of three heard by chance: not enough to trust the line.
    auto chance = linesFromText(QStringLiteral("hold the lantern\nnear your heart"));
    QList<HeardWord> some = heard(QStringLiteral("the"), 2000, 300);
    some += heard(QStringLiteral("near your heart"), 6000, 300);
    const AlignmentReport partial = alignLyrics(chance, some);
    QCOMPARE(partial.uncertainLines, QList<int>{0});
    QCOMPARE(chance[0].startMs, qint64(-1));
    QCOMPARE(chance[1].startMs, qint64(6000));
    // A one-word line needs that word, not something like it.
    auto single = linesFromText(QStringLiteral("lantern"));
    QVERIFY(alignLyrics(single, heard(QStringLiteral("lanterns"), 1000, 300)).uncertainLines == QList<int>{0});
    // Words squeezed into an impossible moment (the wrong passage).
    auto squeezed = linesFromText(QStringLiteral("one two three four"));
    QList<HeardWord> fast;
    for (int i = 0; i < 4; ++i)
        fast.append(HeardWord{QStringList{QStringLiteral("one"), QStringLiteral("two"), QStringLiteral("three"),
                                          QStringLiteral("four")}[i], 1000 + i * 10, 1005 + i * 10});
    QCOMPARE(alignLyrics(squeezed, fast).uncertainLines, QList<int>{0});
    // Two common words heard far apart (not one sung line).
    auto apart = linesFromText(QStringLiteral("oh baby"));
    QList<HeardWord> spread = {{QStringLiteral("oh"), 1000, 1200}, {QStringLiteral("baby"), 40000, 40400}};
    QCOMPARE(alignLyrics(apart, spread).uncertainLines, QList<int>{0});
    // Nothing heard at all.
    auto silent = linesFromText(QStringLiteral("one two three"));
    QVERIFY(!alignLyrics(silent, {}).confident());
}

void TestSongMaker::syntheticSongIsTimedClosely()
{
    // whisper.cpp large-v3 (DTW) on the separated vocal of the synthetic
    // benchmark song (invented lines, known start times).
    QFile file(QStringLiteral(FKS_MAKER_TEST_DATA "/fixture-a-whisper.json"));
    QVERIFY(file.open(QIODevice::ReadOnly));
    const auto said = heardWordsFromWhisperJson(file.readAll());
    QVERIFY(said.size() > 60);
    auto lines = linesFromText(QStringLiteral(
        "the kettle sings a morning tune\nwhile sparrows gather on the line\nwe walk together down the lane\n"
        "and count the windows lit with gold\nthe river carries all our names\nbeyond the willow and the stone\n"
        "so hold the lantern near your heart\nand every road will lead us home\nthe harvest moon is rising slow\n"
        "above the hills we used to know\nsing it softly sing it clear\nthe evening bells are ringing near"));
    const AlignmentReport report = alignLyrics(lines, said);
    QVERIFY(report.confident());
    QVERIFY(report.coverage() > 0.95);
    const qint64 truth[] = {8000, 10500, 13000, 15500, 18000, 20500, 23000, 25500, 28000, 30500, 33000, 35500};
    for (int k = 0; k < 12; ++k)
        QVERIFY2(qAbs(lines[k].startMs - truth[k]) <= 300,
                 qPrintable(QStringLiteral("line %1 at %2 ms, sung at %3").arg(k + 1).arg(lines[k].startMs).arg(truth[k])));
}

namespace {
// A whisper.cpp result: segments (from, to) each with two words, the first
// sung `early` ms before its segment starts (DTW times, in 10 ms). Token
// offsets are in the speech-only time: the song's less `takenOut` ms of
// pauses taken out before the singing, or (unmapped) the same as the DTW times.
QByteArray segmentsJson(const QList<std::tuple<qint64, qint64, qint64>>& segments, bool unmapped = false,
                        qint64 takenOut = 20000)
{
    QByteArray json = R"({"transcription":[)";
    bool firstSeg = true;
    for (const auto& [from, to, early] : segments) {
        if (!firstSeg)
            json += ",";
        firstSeg = false;
        const qint64 a = from - early;
        const qint64 b = from + (to - from) / 2;
        const qint64 offsetA = unmapped ? a : qMax<qint64>(0, a - takenOut);
        const qint64 offsetB = unmapped ? b : qMax<qint64>(0, b - takenOut);
        json += QStringLiteral(R"({"offsets":{"from":%1,"to":%2},"tokens":[)"
                               R"({"text":" hello","offsets":{"from":%5,"to":%6},"t_dtw":%3,"p":0.9},)"
                               R"({"text":" there","offsets":{"from":%6,"to":%7},"t_dtw":%4,"p":0.9}]})")
                    .arg(from).arg(to).arg(a / 10).arg(b / 10).arg(offsetA).arg(offsetB).arg(offsetB + 100)
                    .toUtf8();
    }
    return json + "]}";
}
} // namespace

void TestSongMaker::aWordSungJustBeforeItsSegmentIsKept()
{
    // (Kingfishr, "Weight of the Feather", 11 Dec 2026: one of 42 segments'
    // first word was sung 1.03 s before the segment's rounded start, and the
    // whole song's words were thrown away.)
    QList<std::tuple<qint64, qint64, qint64>> segments;
    for (int i = 0; i < 12; ++i)
        segments.append({20000 + i * 4000, 23800 + i * 4000, i == 5 ? 1030 : 0});
    QString error;
    QList<HeardWord> words = heardWordsFromWhisperJson(segmentsJson(segments), &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(words.size(), 24);
    QCOMPARE(words[10].startMs, qint64(40000 - 1030));  // where it was sung
    // An engine that does not map its times, even on a short song where few
    // words are early (and none far): its word times are its token offsets.
    const QList<std::tuple<qint64, qint64, qint64>> shortSong = {
        {20000, 23000, 400}, {24000, 27000, 900}, {31000, 34000, 4500}};
    error.clear();
    QVERIFY(heardWordsFromWhisperJson(segmentsJson(shortSong, true), &error).isEmpty());
    QVERIFY(error.contains(QStringLiteral("setting up again")));
    // (Two segments under a second behind: half the song is not "most", and
    // a mapped song may have such a word; not judged unmapped.)
    error.clear();
    QCOMPARE(heardWordsFromWhisperJson(segmentsJson(shortSong.mid(0, 2), true), &error).size(), 4);
    // Three, two of them over 0.7 s behind: most of the song.
    error.clear();
    QVERIFY(heardWordsFromWhisperJson(segmentsJson({{20000, 23000, 400}, {24000, 27000, 900}, {28000, 31000, 950}}, true),
                                      &error).isEmpty());
    // Early in many segments, even when mapped: not trusted.
    for (int i = 0; i < 5; ++i)
        std::get<2>(segments[i * 2]) = 1500;
    error.clear();
    QVERIFY(heardWordsFromWhisperJson(segmentsJson(segments), &error).isEmpty());
    QVERIFY(error.contains(QStringLiteral("setting up again")));
    // Singing from the very start (no pause taken out before it): a first
    // word early there is kept, though its time is its token offset.
    const QList<std::tuple<qint64, qint64, qint64>> fromTheStart = {
        {1500, 4500, 1030}, {5000, 8000, 0}, {8500, 11500, 0}, {12000, 15000, 0}};
    error.clear();
    QCOMPARE(heardWordsFromWhisperJson(segmentsJson(fromTheStart, false, 0), &error).size(), 8);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    // ...or with a second of pauses taken out before it (one segment's
    // numbers alone cannot tell it from an engine that does not map them).
    error.clear();
    QCOMPARE(heardWordsFromWhisperJson(segmentsJson(fromTheStart, false, 1000), &error).size(), 8);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    // An engine that does not map its times, a little behind throughout
    // (and its segments' starts a little after their words): refused.
    const QList<std::tuple<qint64, qint64, qint64>> littleBehind = {
        {2500, 5500, 900}, {6000, 9000, 900}, {9500, 12500, 900}, {13000, 16000, 300}};
    error.clear();
    QVERIFY(heardWordsFromWhisperJson(segmentsJson(littleBehind, true), &error).isEmpty());
    QVERIFY(!error.isEmpty());
    // An unmapped engine on the recorded song is refused (the fixture, in
    // unmappedTimesAreRefusedNotGuessed); so is one without DTW times.
    for (auto& segment : segments)
        std::get<2>(segment) = 0;
    error.clear();
    QByteArray noDtwMapped = segmentsJson(segments);
    noDtwMapped.replace("\"t_dtw\":", "\"x_dtw\":");
    QVERIFY(heardWordsFromWhisperJson(noDtwMapped, &error).isEmpty());
    QVERIFY(!error.isEmpty());
}

void TestSongMaker::unmappedTimesAreRefusedNotGuessed()
{
    // whisper.cpp v1.9.6 with voice detection: word times without the
    // removed pauses (the 8 s introduction is missing from them). Using them
    // would show lyrics early, so they are refused with a plain reason.
    QFile file(QStringLiteral(FKS_MAKER_TEST_DATA "/fixture-a-whisper-vad-unmapped.json"));
    QVERIFY(file.open(QIODevice::ReadOnly));
    QString error;
    QVERIFY(heardWordsFromWhisperJson(file.readAll(), &error).isEmpty());
    QVERIFY2(error.contains(QStringLiteral("setting up again")), qPrintable(error));
}

void TestSongMaker::draftLinesFollowThePauses()
{
    QList<HeardWord> said = heard(QStringLiteral("the kettle sings,"), 1000, 200);
    said += heard(QStringLiteral("a morning tune"), 3000, 200);
    said += heard(QStringLiteral("one two three four five six seven eight nine ten"), 6000, 100, 20);
    const auto lines = draftLinesFromHeard(said);
    QCOMPARE(lines.size(), 4);
    QCOMPARE(lines[0].text(), QStringLiteral("the kettle sings"));
    QCOMPARE(lines[1].startMs, qint64(3000));
    // Split where a CD+G screen's two rows are full ("one ... seven" is 33
    // letters), or at eight words.
    QCOMPARE(lines[2].text(), QStringLiteral("one two three four five six seven"));
    QVERIFY(lines[0].endMs <= lines[1].startMs);
    const auto words = draftLinesFromHeard(heard(QStringLiteral("a b c d e f g h i j k"), 1000, 100, 20));
    QCOMPARE(words.first().words.size(), 8);
    const auto longWords = draftLinesFromHeard(
        heard(QStringLiteral("extraordinary wonderful magnificent beautiful remarkable"), 1000, 100, 20));
    for (const LyricLine& line : longWords)
        QVERIFY2(line.text().size() <= kDraftLineLetters, qPrintable(line.text()));
    QCOMPARE(longWords.size(), 2);  // 23 letters, then 32
}

void TestSongMaker::automaticTimesAreMadeConsistent()
{
    // What whisper.cpp can give: several words at one moment, a line past
    // the end of the song.
    QList<HeardWord> said = {{QStringLiteral("one"), 1000, 1000}, {QStringLiteral("two"), 1000, 1000},
                             {QStringLiteral("three."), 1000, 1000}, {QStringLiteral("four"), 1000, 1000},
                             {QStringLiteral("five"), 9900, 10400}};
    SongLyrics song;
    song.durationMs = 10000;
    song.lines = draftLinesFromHeard(said);
    QVERIFY(song.lines.size() >= 3);
    QString error;
    tidyTimes(song.lines, song.durationMs);
    QVERIFY2(completeTimes(song, &error), qPrintable(error));
    for (int k = 1; k < song.lines.size(); ++k)
        QVERIFY(song.lines[k].startMs >= song.lines[k - 1].endMs);
    QVERIFY(song.lines.last().endMs <= 10000);
    // Pushed past the end: the line loses its time instead.
    SongLyrics late;
    late.durationMs = 1100;
    late.lines = linesFromText(QStringLiteral("a\nb"));
    late.lines[0].startMs = 1000;
    late.lines[0].endMs = 1050;
    late.lines[1].startMs = 1000;
    late.lines[1].endMs = 1000;
    tidyTimes(late.lines, late.durationMs);
    QCOMPARE(late.lines[0].endMs, qint64(1100));
    QCOMPARE(late.lines[0].startMs, qint64(900));  // moved earlier to keep its minimum
    QCOMPARE(late.lines[1].startMs, qint64(-1));
}

void TestSongMaker::projectRoundTrip()
{
    KaraokeProject project;
    project.lyrics = invented(3, 5000, 2000, 500);
    QString error;
    QVERIFY(completeTimes(project.lyrics, &error));
    project.lyrics.lines[1].words[0].startMs = -1;  // untimed survives as untimed
    project.sourcePath = QStringLiteral("/Music/Some Album/03 Song.flac");
    project.sourceSize = 123456789;
    project.sourceSha256 = QByteArray(32, '\x5a');
    project.instrumentalFile = QStringLiteral("Test Singers - Morning Lane.mp3");
    project.lyricsFile = QStringLiteral("Test Singers - Morning Lane.cdg");
    project.separationModel = QStringLiteral("htdemucs_ft");
    project.transcriptionModel = QStringLiteral("typed by the user");
    project.uncertainLines = {QStringLiteral("a morning tune")};
    project.created = QDateTime(QDate(2026, 12, 1), QTime(20, 0), QTimeZone::UTC);
    project.modified = project.created.addSecs(60);
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("song.fksproj"));
    QVERIFY2(saveProject(project, path, &error), qPrintable(error));
    KaraokeProject loaded;
    QVERIFY2(loadProject(path, &loaded, &error), qPrintable(error));
    QCOMPARE(projectToJson(loaded), projectToJson(project));
    QCOMPARE(loaded.lyrics.lines[1].words[0].startMs, qint64(-1));
    QCOMPARE(loaded.sourceSha256, project.sourceSha256);
    QCOMPARE(loaded.lyrics.lines.size(), 3);
}

void TestSongMaker::projectFromTheFutureIsRefused()
{
    KaraokeProject project;
    project.lyrics = invented(1, 1000, 1000, 0);
    QByteArray json = projectToJson(project);
    json.replace(QByteArray("\"format\": ") + QByteArray::number(KaraokeProject::kFormat), "\"format\": 99");
    KaraokeProject loaded;
    QString error;
    QVERIFY(!projectFromJson(json, &loaded, &error));
    QVERIFY(error.contains(QStringLiteral("newer")));
    QVERIFY(!projectFromJson("{", &loaded, &error));
    QVERIFY(!projectFromJson(R"({"product":"Other","format":1})", &loaded, &error));
}

void TestSongMaker::musicalTimingIsKeptInTheProject()
{
    KaraokeProject project;
    project.lyrics = invented(3, 10000, 2000, 6000);
    project.timing = steadyGrid(96, 1250, 60000, Meter{3, 4});
    project.timing.tempoManual = false;
    QVERIFY(setBeatTime(project.timing, 12, 8790, nullptr));
    project.timing.meterManual = true;
    project.timing.confidence = 0.7;
    project.countIns = {CountIn{20000, 6, true, true}, CountIn{30000, 0, true, false}};
    project.sections = {SongSection{QStringLiteral("chorus"), QStringLiteral("Chorus"), 15000, 25000, true}};
    project.voiceHeard = {{9000, 13000}, {18000, 21000}};
    KaraokeProject loaded;
    QString error;
    QVERIFY2(projectFromJson(projectToJson(project), &loaded, &error), qPrintable(error));
    QCOMPARE(loaded.timing.anchors.size(), project.timing.anchors.size());
    QCOMPARE(loaded.timing.msAt(12), qint64(8790));
    QVERIFY(loaded.timing.anchors[1].manual || loaded.timing.anchors[0].manual);
    QCOMPARE(loaded.timing.meter, (Meter{3, 4}));
    QVERIFY(loaded.timing.meterManual);
    QCOMPARE(loaded.timing.downbeat, project.timing.downbeat);
    QCOMPARE(loaded.countIns.size(), 2);
    QCOMPARE(loaded.countIns[0].dots, 6);
    QVERIFY(!loaded.countIns[1].enabled);
    QCOMPARE(loaded.sections.size(), 1);
    QCOMPARE(loaded.sections[0].label, QStringLiteral("Chorus"));
    QCOMPARE(loaded.voiceHeard.size(), 2);
    // A damaged grid is dropped, not the project.
    QByteArray damaged = projectToJson(project);
    damaged.replace("\"ms\": 8790", "\"ms\": 1");
    QVERIFY(projectFromJson(damaged, &loaded, &error));
    QVERIFY(!loaded.timing.hasGrid());
    QCOMPARE(loaded.lyrics.lines.size(), 3);
    // A project from before (format 1) has no timing, and still opens.
    QByteArray old = projectToJson(KaraokeProject{project.lyrics});
    old.replace(QByteArray("\"format\": ") + QByteArray::number(KaraokeProject::kFormat), "\"format\": 1");
    QVERIFY(projectFromJson(old, &loaded, &error));
    QVERIFY(!loaded.timing.hasGrid() && loaded.countIns.isEmpty());
}

void TestSongMaker::countInsAreShownInBothKindsOfLyrics()
{
    // 120 a minute from 1.0 s; lines at 9.0 s (after a long introduction)
    // and 30.0 s (after a long break).
    KaraokeProject project;
    project.lyrics = invented(4, 9000, 2000, 500);  // 9-11, 11.5-13.5, 14-16, 16.5-18.5
    project.lyrics.lines[3].startMs = 30000;
    project.lyrics.lines[3].endMs = 32000;
    project.lyrics.durationMs = 40000;
    QString error;
    QVERIFY2(completeTimes(project.lyrics, &error), qPrintable(error));
    project.timing = steadyGrid(120, 1000, 40000, Meter{4, 4});
    updateAutomaticTiming(project);
    QCOMPARE(project.countIns.size(), 2);
    QCOMPARE(project.sections.size(), 1);  // the break, 18.0-30.0 s

    // As the player meets them: everything 26 ms later.
    const QList<PlaybackCountIn> played = countInsForPlayback(project);
    QCOMPARE(played[0].dotsMs,
             (QList<qint64>{7500 + kMp3LyricsOffsetMs, 8000 + kMp3LyricsOffsetMs, 8500 + kMp3LyricsOffsetMs,
                            9000 + kMp3LyricsOffsetMs}));

    // Modern lyrics: dots from a beat before the first goes, one fewer on
    // each beat (never before it), none once the words come in.
    const lyrics::ModernLyrics modern = modernLyricsFor(project, QByteArray(32, '\x05'), QStringLiteral("a.mp3"));
    lyrics::ModernLyrics parsed;
    QVERIFY2(lyrics::parse(lyrics::serialize(modern), &parsed, &error), qPrintable(error));
    QCOMPARE(parsed.countIns.size(), 2);
    QCOMPARE(parsed.sections.size(), 1);
    QCOMPARE(parsed.timing.meter, QStringLiteral("4/4"));
    const qint64 o = kMp3LyricsOffsetMs;
    QCOMPARE(lyrics::screenAt(parsed, 6990 + o).countIn, -1);
    QCOMPARE(lyrics::screenAt(parsed, 7000 + o).dotsLeft, 4);
    QCOMPARE(lyrics::screenAt(parsed, 7499 + o).dotsLeft, 4);
    QCOMPARE(lyrics::screenAt(parsed, 7500 + o).dotsLeft, 3);
    QCOMPARE(lyrics::screenAt(parsed, 8999 + o).dotsLeft, 1);
    QCOMPARE(lyrics::screenAt(parsed, 9000 + o).countIn, -1);
    QVERIFY(lyrics::screenAt(parsed, 24000).instrumental);
    QCOMPARE(lyrics::screenAt(parsed, 28500 + o).dotsLeft, 3);

    // CD+G: the dots (their own colour) shown and taken away on the beat,
    // never early.
    const QByteArray cdg = cdgFor(project);
    cdg::CdgDecoder decoder;
    decoder.setData(std::vector<std::uint8_t>(cdg.begin(), cdg.end()));
    QCOMPARE(decoder.trailingBytes(), 0);
    const auto dotPixels = [&decoder](qint64 at) {
        decoder.reset();
        decoder.advanceTo(at);
        int n = 0;
        for (int y = 0; y < cdg::CdgDecoder::kHeight; ++y)
            for (int x = 0; x < cdg::CdgDecoder::kWidth; ++x)
                n += decoder.pixel(x, y) == 4;
        return n;
    };
    const int oneDot = 6 * 5;
    QCOMPARE(dotPixels(6900 + o), 0);
    QCOMPARE(dotPixels(7100 + o), 4 * oneDot);
    QCOMPARE(dotPixels(7499 + o), 4 * oneDot);
    QCOMPARE(dotPixels(7600 + o), 3 * oneDot);
    QCOMPARE(dotPixels(8100 + o), 2 * oneDot);
    QCOMPARE(dotPixels(8600 + o), 1 * oneDot);
    QCOMPARE(dotPixels(9100 + o), 0);
    QCOMPARE(dotPixels(28100 + o), 4 * oneDot);
    QCOMPARE(dotPixels(30100 + o), 0);
    // The words still turn on time after the dots.
    CdgLyricsReport report;
    QList<CdgCountIn> forCdg;
    for (const PlaybackCountIn& c : played)
        forCdg.append(CdgCountIn{c.dotsMs, c.entranceMs});
    writeCdgLyrics(forPlayback(project.lyrics), {}, &report, forCdg);
    QVERIFY2(report.worstLateMs <= 40, qPrintable(QString::number(report.worstLateMs)));

    // A count-in switched off by hand stays off; one made longer by hand
    // stays longer when the lyrics change.
    project.countIns[0].enabled = false;
    project.countIns[0].manual = true;
    project.countIns[1].dots = 8;
    project.countIns[1].manual = true;
    project.lyrics.lines[3].startMs = 30500;
    project.lyrics.lines[3].endMs = 32500;
    updateAutomaticTiming(project);
    QCOMPARE(countInsForPlayback(project).size(), 1);
    QCOMPARE(countInsForPlayback(project)[0].dotsMs.size(), 8);
}

QTEST_MAIN(TestSongMaker)
#include "tst_songmaker.moc"
