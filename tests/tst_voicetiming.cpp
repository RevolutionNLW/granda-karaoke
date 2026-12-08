// Timing typed words to the singing (maker/VoiceTiming.h) and "Refine
// Timing Automatically": reading the word timer's result, trusting it only
// where it is sure, never touching lines set by hand or the words, and the
// refined timing of a song already made. Invented words and synthetic
// times only (the timing that is "true" is known exactly).
#include "maker/LyricsAlignment.h"
#include "maker/SongLyrics.h"
#include "maker/VoiceTiming.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>

using namespace maker;

namespace {

// The word timer's result for these starts (ms; -1: no time), each word
// `wordMs` long.
QByteArray result(const QList<QList<qint64>>& starts, double score = 0.9, qint64 wordMs = 300)
{
    QJsonArray lines;
    for (const auto& line : starts) {
        QJsonArray words;
        for (const qint64 s : line)
            words.append(QJsonObject{{QStringLiteral("start"), s}, {QStringLiteral("end"), s < 0 ? -1 : s + wordMs},
                                     {QStringLiteral("score"), score}});
        lines.append(QJsonObject{{QStringLiteral("words"), words}});
    }
    return QJsonDocument(QJsonObject{{QStringLiteral("format"), 1}, {QStringLiteral("lines"), lines}}).toJson();
}

VoiceTiming voice(const QList<QList<qint64>>& starts, double score = 0.9, qint64 wordMs = 300)
{
    VoiceTiming v;
    for (const auto& line : starts) {
        QList<VoiceWord> words;
        for (const qint64 s : line)
            words.append(VoiceWord{s, s < 0 ? -1 : s + wordMs, score});
        v.lines.append(words);
    }
    return v;
}

// What a recogniser "heard": the words at `starts`, each `late` ms late,
// leaving out the words at the indexes in `missed`.
QList<HeardWord> heard(const QList<LyricLine>& lines, const QList<QList<qint64>>& starts, qint64 late,
                       const QSet<int>& missed = {})
{
    QList<HeardWord> out;
    int index = 0;
    for (int l = 0; l < lines.size(); ++l) {
        for (int w = 0; w < lines[l].words.size(); ++w, ++index) {
            if (missed.contains(index))
                continue;
            const qint64 s = starts[l][w] + late;
            out.append(HeardWord{lines[l].words[w].text, s, s + 250, 0.9});
        }
    }
    return out;
}

// The starts of a song sung exactly on time: line l at `first[l]`, its
// words `step` ms apart.
QList<QList<qint64>> sung(const QList<LyricLine>& lines, const QList<qint64>& first, qint64 step = 400)
{
    QList<QList<qint64>> out;
    for (int l = 0; l < lines.size(); ++l) {
        QList<qint64> words;
        for (int w = 0; w < lines[l].words.size(); ++w)
            words.append(first[l] + step * w);
        out.append(words);
    }
    return out;
}

const QString kSong = QStringLiteral("bright paper lanterns over water\n"
                                     "carry every wish across the harbour\n"
                                     "oh oh oh\n"
                                     "bright paper lanterns over water\n"
                                     "carry every wish across the harbour");

} // namespace

class TestVoiceTiming : public QObject {
    Q_OBJECT

private slots:
    void readsTheResult();
    void refusesAResultForOtherWords();
    void refusesTimesOutOfOrderOrPastTheEnd();
    void agreesWithWhatWasHeard();
    void timesALineNothingHeardWhenSure();
    void leavesAnUnsureLineToCheck();
    void neverTouchesALineSetByHand();
    void aVoiceLineThatRunsIntoAHandLineGoesBack();
    void aLongHandLineCoversSeveralVoiceLines();
    void wordsAreNeverChanged();

    void syntheticSongIsTimedExactly();
    void refineOffersBetterTiming();
    void refineKeepsHandLinesUnlessChosen();
    void refineSaysWhatIsAlreadyRight();
    void refineGivesWayToKeptLines();
    void refineLeavesUnsureLinesAlone();
};

void TestVoiceTiming::readsTheResult()
{
    const QList<LyricLine> lines = linesFromText(QStringLiteral("one two\nthree"));
    VoiceTiming v;
    QString error;
    QVERIFY2(readVoiceTiming(result({{1026, 1426}, {3026}}), lines, 10000, 26, &v, &error), qPrintable(error));
    QCOMPARE(v.lines.size(), 2);
    QCOMPARE(v.lines[0][0].startMs, 1000);  // the MP3's start-up delay taken off
    QCOMPARE(v.lines[0][1].startMs, 1400);
    QCOMPARE(v.lines[1][0].startMs, 3000);
    QCOMPARE(v.lines[1][0].endMs, 3300);
    QCOMPARE(v.lines[1][0].score, 0.9);
    // A word it could not place has no time.
    QVERIFY(readVoiceTiming(result({{1000, -1}, {3000}}), lines, 10000, 0, &v, &error));
    QCOMPARE(v.lines[0][1].startMs, -1);
}

void TestVoiceTiming::refusesAResultForOtherWords()
{
    const QList<LyricLine> lines = linesFromText(QStringLiteral("one two\nthree"));
    VoiceTiming v;
    QString error;
    QVERIFY(!readVoiceTiming(result({{1000, 1400}}), lines, 10000, 0, &v, &error));
    QVERIFY(!error.isEmpty());
    QVERIFY(!readVoiceTiming(result({{1000}, {3000}}), lines, 10000, 0, &v, &error));
    QVERIFY(!readVoiceTiming("not json", lines, 10000, 0, &v, &error));
    QVERIFY(!readVoiceTiming(R"({"format":2,"lines":[]})", lines, 10000, 0, &v, &error));
}

void TestVoiceTiming::refusesTimesOutOfOrderOrPastTheEnd()
{
    const QList<LyricLine> lines = linesFromText(QStringLiteral("one two\nthree"));
    VoiceTiming v;
    QString error;
    QVERIFY(!readVoiceTiming(result({{1400, 1000}, {3000}}), lines, 10000, 0, &v, &error));
    QVERIFY(!readVoiceTiming(result({{1000, 1400}, {900}}), lines, 10000, 0, &v, &error));
    QVERIFY(!readVoiceTiming(result({{1000, 1400}, {60000}}), lines, 10000, 0, &v, &error));
}

void TestVoiceTiming::agreesWithWhatWasHeard()
{
    QList<LyricLine> lines = linesFromText(QStringLiteral("one two three"));
    alignLyrics(lines, heard(lines, {{1000, 1400, 1800}}, 250));
    QCOMPARE(lines[0].startMs, 1250);
    const VoiceTimingReport report = timeFromVoice(lines, voice({{1000, 1400, 1800}}));
    QCOMPARE(report.timed, QList<int>{0});
    QCOMPARE(report.agreed, 3);
    QCOMPARE(lines[0].startMs, 1000);
    QCOMPARE(lines[0].words[1].startMs, 1400);
    QCOMPARE(lines[0].words[2].confidence, kAgreedConfidence);
}

void TestVoiceTiming::timesALineNothingHeardWhenSure()
{
    QList<LyricLine> lines = linesFromText(QStringLiteral("one two three"));
    const VoiceTimingReport report = timeFromVoice(lines, voice({{2000, 2400, 2800}}));
    QCOMPARE(report.timed, QList<int>{0});
    QCOMPARE(lines[0].startMs, 2000);
    QCOMPARE(lines[0].words[0].confidence, kVoiceOnlyConfidence);
}

void TestVoiceTiming::leavesAnUnsureLineToCheck()
{
    // Barely matched by the model, and nothing heard there to agree: kept
    // as it was (no time), never invented.
    QList<LyricLine> lines = linesFromText(QStringLiteral("one two three"));
    VoiceTimingReport report = timeFromVoice(lines, voice({{2000, 2400, 2800}}, 0.01));
    QCOMPARE(report.notSure, QList<int>{0});
    QCOMPARE(lines[0].startMs, -1);
    // Heard far away from where the model put it: the heard timing stays,
    // marked to check.
    lines = linesFromText(QStringLiteral("one two three"));
    alignLyrics(lines, heard(lines, {{6000, 6400, 6800}}, 0));
    report = timeFromVoice(lines, voice({{2000, 2400, 2800}}, 0.01));
    QCOMPARE(report.notSure, QList<int>{0});
    QCOMPARE(lines[0].startMs, 6000);
    for (const TimedWord& w : std::as_const(lines[0].words))
        QVERIFY(w.confidence <= kToCheckConfidence);
    // A word with something to sing that could not be placed: not sure.
    lines = linesFromText(QStringLiteral("one two three"));
    report = timeFromVoice(lines, voice({{2000, -1, 2800}}));
    QCOMPARE(report.notSure, QList<int>{0});
}

void TestVoiceTiming::neverTouchesALineSetByHand()
{
    QList<LyricLine> lines = linesFromText(QStringLiteral("one two three"));
    alignLyrics(lines, heard(lines, {{1000, 1400, 1800}}, 250));
    lines[0].manual = true;
    const LyricLine before = lines[0];
    const VoiceTimingReport report = timeFromVoice(lines, voice({{1000, 1400, 1800}}));
    QVERIFY(report.timed.isEmpty());
    QCOMPARE(lines[0].startMs, before.startMs);
    QCOMPARE(lines[0].words[2].startMs, before.words[2].startMs);
}

void TestVoiceTiming::aVoiceLineThatRunsIntoAHandLineGoesBack()
{
    QList<LyricLine> lines = linesFromText(QStringLiteral("one two\nthree four"));
    alignLyrics(lines, heard(lines, {{1000, 1400}, {5000, 5400}}, 0));
    // Set by hand to start where the voice timing puts the line before.
    lines[0].manual = true;
    lines[0].startMs = 1000;
    lines[0].endMs = 4200;
    const VoiceTimingReport report = timeFromVoice(lines, voice({{1000, 1400}, {4000, 4400}}));
    QVERIFY(!report.timed.contains(1));
    QVERIFY(report.notSure.contains(1));
    QCOMPARE(lines[1].startMs, 5000);  // what it was
    QCOMPARE(lines[0].startMs, 1000);
}

// A line set by hand that covers more than one line the voice timing
// would place: every one of them goes back (none is pushed somewhere the
// voice timing never put it).
void TestVoiceTiming::aLongHandLineCoversSeveralVoiceLines()
{
    QList<LyricLine> lines = linesFromText(QStringLiteral("one two\nthree four\nfive six"));
    alignLyrics(lines, heard(lines, {{500, 900}, {11000, 11400}, {13000, 13400}}, 0));
    lines[0].manual = true;
    lines[0].startMs = 0;
    lines[0].endMs = 10000;
    const VoiceTimingReport report = timeFromVoice(lines, voice({{500, 900}, {2000, 2400}, {4000, 4400}}));
    tidyTimes(lines, 20000);
    QVERIFY(report.timed.isEmpty());
    QCOMPARE(report.notSure, (QList<int>{1, 2}));
    QCOMPARE(lines[1].startMs, 11000);
    QCOMPARE(lines[2].startMs, 13000);
    QCOMPARE(lines[0].endMs, 10000);
}

void TestVoiceTiming::wordsAreNeverChanged()
{
    QList<LyricLine> lines = linesFromText(kSong);
    const QStringList before = wordsOf(lines);
    alignLyrics(lines, heard(lines, sung(lines, {1000, 5000, 9000, 12000, 16000}), 200, {3, 4, 5}));
    timeFromVoice(lines, voice(sung(lines, {1000, 5000, 9000, 12000, 16000})));
    QCOMPARE(wordsOf(lines), before);
}

// The failure seen on a real song, made synthetic: the recogniser hears
// every word a little late (as it does on singing) and misses the first
// words of a line; the voice timing puts every word where it is sung.
void TestVoiceTiming::syntheticSongIsTimedExactly()
{
    QList<LyricLine> lines = linesFromText(kSong);
    const QList<qint64> first{1000, 5000, 9000, 12000, 16000};
    const auto truth = sung(lines, first);
    // The second line's first three words are not heard.
    const int secondLine = int(lines[0].words.size());
    alignLyrics(lines, heard(lines, truth, 250, {secondLine, secondLine + 1, secondLine + 2}));
    tidyTimes(lines, 25000);
    QVERIFY(lines[1].startMs - truth[1][0] > 500);  // heard: the line starts far too late
    const VoiceTimingReport report = timeFromVoice(lines, voice(truth));
    tidyTimes(lines, 25000);
    QCOMPARE(report.timed.size(), lines.size());
    for (int l = 0; l < lines.size(); ++l) {
        QCOMPARE(lines[l].startMs, truth[l][0]);
        for (int w = 0; w < lines[l].words.size(); ++w)
            QCOMPARE(lines[l].words[w].startMs, truth[l][w]);
    }
}

void TestVoiceTiming::refineOffersBetterTiming()
{
    SongLyrics lyrics;
    lyrics.durationMs = 25000;
    lyrics.lines = linesFromText(kSong);
    const auto truth = sung(lyrics.lines, {1000, 5000, 9000, 12000, 16000});
    const QList<HeardWord> h = heard(lyrics.lines, truth, 250);
    alignLyrics(lyrics.lines, h);
    tidyTimes(lyrics.lines, lyrics.durationMs);
    const QStringList words = wordsOf(lyrics.lines);
    const QList<RefinedLine> proposal = refinedTiming(lyrics, h, voice(truth));
    QCOMPARE(proposal.size(), lyrics.lines.size());
    for (const RefinedLine& r : proposal) {
        QCOMPARE(r.kind, RefinedLine::Kind::Better);
        QVERIFY(r.chosen);
        QVERIFY(r.moveMs >= 250);
    }
    QCOMPARE(lyrics.lines[0].startMs, 1250);  // the proposal changes nothing
    int givenWay = -1;
    QCOMPARE(applyRefinedTiming(lyrics.lines, proposal, &givenWay), lyrics.lines.size());
    QCOMPARE(givenWay, 0);
    QCOMPARE(wordsOf(lyrics.lines), words);
    for (int l = 0; l < lyrics.lines.size(); ++l)
        QCOMPARE(lyrics.lines[l].words.last().startMs, truth[l].last());
}

void TestVoiceTiming::refineKeepsHandLinesUnlessChosen()
{
    SongLyrics lyrics;
    lyrics.durationMs = 25000;
    lyrics.lines = linesFromText(kSong);
    const auto truth = sung(lyrics.lines, {1000, 5000, 9000, 12000, 16000});
    const QList<HeardWord> h = heard(lyrics.lines, truth, 250);
    alignLyrics(lyrics.lines, h);
    tidyTimes(lyrics.lines, lyrics.durationMs);
    lyrics.lines[1].manual = true;  // moved by hand to 5.6 s
    for (TimedWord& w : lyrics.lines[1].words) {
        w.startMs += 350;
        w.endMs += 350;
    }
    lyrics.lines[1].startMs += 350;
    lyrics.lines[1].endMs += 350;
    const LyricLine hand = lyrics.lines[1];
    QList<RefinedLine> proposal = refinedTiming(lyrics, h, voice(truth));
    QCOMPARE(proposal[1].kind, RefinedLine::Kind::HandSet);
    QVERIFY(!proposal[1].chosen);
    QCOMPARE(proposal[1].after.startMs, 5000);
    QList<LyricLine> lines = lyrics.lines;
    applyRefinedTiming(lines, proposal);
    QCOMPARE(lines[1].startMs, hand.startMs);
    QVERIFY(lines[1].manual);
    QCOMPARE(lines[0].startMs, 1000);
    // Chosen: it takes the new timing (and stays the user's).
    proposal[1].chosen = true;
    lines = lyrics.lines;
    applyRefinedTiming(lines, proposal);
    QCOMPARE(lines[1].startMs, 5000);
    QVERIFY(lines[1].manual);
}

void TestVoiceTiming::refineSaysWhatIsAlreadyRight()
{
    SongLyrics lyrics;
    lyrics.durationMs = 25000;
    lyrics.lines = linesFromText(kSong);
    const auto truth = sung(lyrics.lines, {1000, 5000, 9000, 12000, 16000});
    const QList<HeardWord> h = heard(lyrics.lines, truth, 250);
    alignLyrics(lyrics.lines, h);
    timeFromVoice(lyrics.lines, voice(truth));
    tidyTimes(lyrics.lines, lyrics.durationMs);
    const QList<RefinedLine> proposal = refinedTiming(lyrics, h, voice(truth));
    for (const RefinedLine& r : proposal) {
        QCOMPARE(r.kind, RefinedLine::Kind::Same);
        QVERIFY(!r.chosen);
    }
    QList<LyricLine> lines = lyrics.lines;
    QCOMPARE(applyRefinedTiming(lines, proposal), 0);
}

void TestVoiceTiming::refineGivesWayToKeptLines()
{
    SongLyrics lyrics;
    lyrics.durationMs = 25000;
    lyrics.lines = linesFromText(kSong);
    const auto truth = sung(lyrics.lines, {1000, 5000, 9000, 12000, 16000});
    const QList<HeardWord> h = heard(lyrics.lines, truth, 250);
    alignLyrics(lyrics.lines, h);
    tidyTimes(lyrics.lines, lyrics.durationMs);
    // A line set by hand that runs on to 5.2 s: the next line cannot start
    // at 5.0 s unless it is moved too.
    lyrics.lines[0].manual = true;
    lyrics.lines[0].endMs = 5200;
    const LyricLine second = lyrics.lines[1];
    const QList<RefinedLine> proposal = refinedTiming(lyrics, h, voice(truth));
    QList<LyricLine> lines = lyrics.lines;
    int givenWay = 0;
    applyRefinedTiming(lines, proposal, &givenWay);
    QCOMPARE(givenWay, 1);
    QCOMPARE(lines[1].startMs, second.startMs);
    QCOMPARE(lines[0].endMs, 5200);
    QCOMPARE(lines[2].startMs, 9000);
    for (int l = 1; l < lines.size(); ++l)
        QVERIFY(lines[l - 1].endMs <= lines[l].startMs);
}

void TestVoiceTiming::refineLeavesUnsureLinesAlone()
{
    SongLyrics lyrics;
    lyrics.durationMs = 25000;
    lyrics.lines = linesFromText(kSong);
    const auto truth = sung(lyrics.lines, {1000, 5000, 9000, 12000, 16000});
    // Nothing heard of the "oh" line, and the model barely matches it.
    const int ohs = int(lyrics.lines[0].words.size() + lyrics.lines[1].words.size());
    const QList<HeardWord> h = heard(lyrics.lines, truth, 250, {ohs, ohs + 1, ohs + 2});
    alignLyrics(lyrics.lines, h);
    tidyTimes(lyrics.lines, lyrics.durationMs);
    lyrics.lines[2].manual = false;
    VoiceTiming v = voice(truth);
    for (VoiceWord& w : v.lines[2])
        w.score = 0.01;
    const LyricLine before = lyrics.lines[2];
    const QList<RefinedLine> proposal = refinedTiming(lyrics, h, v);
    QCOMPARE(proposal[2].kind, RefinedLine::Kind::NotSure);
    QVERIFY(!proposal[2].chosen);
    QList<LyricLine> lines = lyrics.lines;
    applyRefinedTiming(lines, proposal);
    QCOMPARE(lines[2].startMs, before.startMs);
    QCOMPARE(lines[3].startMs, 12000);
}

QTEST_GUILESS_MAIN(TestVoiceTiming)
#include "tst_voicetiming.moc"
