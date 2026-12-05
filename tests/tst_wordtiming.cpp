// When the first listening misses singing (speech detection can drop sung
// passages), and when the user places lines by hand: listening again where
// words were missed, and timing the words of hand-placed lines from their
// starts. Invented words and synthetic "heard" results only; no real song.
#include "maker/KaraokeProject.h"
#include "maker/LyricsAlignment.h"
#include "maker/LyricsEditing.h"
#include "maker/ReviewFlags.h"
#include "maker/SongLyrics.h"

#include <QTemporaryDir>
#include <QTest>

using namespace maker;

namespace {

QList<HeardWord> heard(const QString& text, qint64 startMs, qint64 wordMs = 300, qint64 gapMs = 100, double p = 0.9)
{
    QList<HeardWord> out;
    qint64 t = startMs;
    for (const QString& w : text.split(QLatin1Char(' '), Qt::SkipEmptyParts)) {
        out.append(HeardWord{w, t, t + wordMs, p});
        t += wordMs + gapMs;
    }
    return out;
}

bool timedLine(const LyricLine& line)
{
    return line.startMs >= 0 && line.endMs > line.startMs;
}

// A whisper.cpp JSON result (DTW times, in the part's own time).
QByteArray whisperJson(const QList<HeardWord>& words)
{
    QByteArray tokens;
    for (const HeardWord& w : words) {
        if (!tokens.isEmpty())
            tokens += ',';
        tokens += QStringLiteral(R"({"text":" %1","offsets":{"from":%2,"to":%3},"t_dtw":%4,"p":0.9})")
                      .arg(w.text)
                      .arg(w.startMs)
                      .arg(w.endMs)
                      .arg(w.startMs / 10)
                      .toUtf8();
    }
    return R"({"transcription":[{"tokens":[)" + tokens + "]}]}";
}

// Lines placed by hand at these starts (as Starts Here leaves them: the
// words spread out, not yet timed to the singing).
SongLyrics placedByHand(const QString& text, const QList<qint64>& starts, qint64 durationMs)
{
    SongLyrics song;
    song.durationMs = durationMs;
    song.lines = linesFromText(text);
    for (int i = 0; i < starts.size(); ++i) {
        if (!placeLine(song, i, starts[i]))
            qFatal("cannot place a line");
    }
    return song;
}

} // namespace

class TestWordTiming : public QObject {
    Q_OBJECT

private slots:
    void timingThatStopsHalfWayIsListenedToAgain();
    void partsAreOnlyWhereTheVoiceSings();
    void identicalChorusesKeepTheirOwnPlaces();
    void repeatedSingleWordsAreNotGuessed();
    void aLongInstrumentalGapIsCrossed();
    void wordsAfterAHeldWordKeepTheirRoom();
    void aPartHeardInItsOwnTimeIsPutInSongTime();
    void whatWasHeardAgainIsKeptAndMerged();
    void handPlacedLinesAreFoundAndListenedTo();
    void wordsAreTimedFromAHandPlacedStart();
    void wordTimingNeverAddsAWord();
    void wordTimesToCheckAreFlaggedUntilChecked();
    void wordTimingIsSavedAndReadBack();
    void aRepeatBeforeThePlacedStartIsNotThisLine();
    void aLineWithNoRoomIsLeftAsPlaced();
    void wordsDraggedByHandInAnOlderProjectAreKept();
    void wordsBetweenTwoHeardWordsHaveRoom();
};

// The first listening heard the first half only (as speech detection did
// with a sung bridge): the rest is found by listening again to where it
// was missed, and the song is timed through to the end.
void TestWordTiming::timingThatStopsHalfWayIsListenedToAgain()
{
    const QString text = QStringLiteral(
        "the kettle sings a morning tune\nsparrows gather down the lane\nthe river runs by willow and stone\n"
        "hold the lantern and come home");
    const qint64 duration = 30000;
    const QList<HeardWord> first = heard(QStringLiteral("the kettle sings a morning tune"), 1000)
                                   + heard(QStringLiteral("sparrows gather down the lane"), 5000);
    QList<LyricLine> lines = linesFromText(text);
    alignLyrics(lines, first);
    QVERIFY(timedLine(lines[0]) && timedLine(lines[1]));
    QVERIFY(!timedLine(lines[2]) && !timedLine(lines[3]));  // never guessed

    // The voice sings on (the energy of the separated voice says so).
    const QList<TimeSpan> voice = {{900, 8500}, {12000, 20000}};
    const QList<TimeSpan> parts = partsToListenAgain(lines, voice, first, duration);
    QVERIFY(!parts.isEmpty());
    bool covers = false;
    for (const TimeSpan& p : parts) {
        QVERIFY(p.first >= 0 && p.second <= duration && p.first < p.second);
        covers = covers || (p.first <= 12500 && p.second >= 19000);
    }
    QVERIFY2(covers, "the missed singing is listened to again");

    // Listened to again without speech detection: the rest is heard.
    const QList<HeardWord> again = heard(QStringLiteral("the river runs by willow and stone"), 12500)
                                   + heard(QStringLiteral("hold the lantern and come home"), 16000);
    const QList<HeardWord> merged = mergeHeard(first, again, parts);
    QList<LyricLine> recovered = linesFromText(text);
    const AlignmentReport report = alignLyrics(recovered, merged);
    QVERIFY(report.uncertainLines.isEmpty());
    QCOMPARE(recovered[2].startMs, qint64(12500));
    QCOMPARE(recovered[3].startMs, qint64(16000));
    QCOMPARE(recovered[0].startMs, qint64(1000));  // the first half as it was
    QCOMPARE(wordsOf(recovered), wordsOf(linesFromText(text)));
}

void TestWordTiming::partsAreOnlyWhereTheVoiceSings()
{
    QList<LyricLine> lines = linesFromText(QStringLiteral("the kettle sings\na morning tune today"));
    const QList<HeardWord> first = heard(QStringLiteral("the kettle sings"), 1000);
    alignLyrics(lines, first);
    // No voice after the first line: nothing to listen to again.
    QVERIFY(partsToListenAgain(lines, {{900, 2300}}, first, 60000).isEmpty());
    // A short sound (under kMissedVoiceMs) is not worth listening to again.
    QVERIFY(partsToListenAgain(lines, {{900, 2300}, {30000, 31000}}, first, 60000).isEmpty());
    // Singing heard by nothing, even with every line timed, is listened to.
    QList<LyricLine> all = linesFromText(QStringLiteral("the kettle sings"));
    alignLyrics(all, first);
    const QList<TimeSpan> parts = partsToListenAgain(all, {{900, 2300}, {20000, 26000}}, first, 60000);
    QCOMPARE(parts.size(), 1);
    QVERIFY(parts[0].first <= 20000 && parts[0].second >= 26000);
    // Never more than kMaxPartsAgain parts.
    QList<TimeSpan> many;
    for (int i = 0; i < 100; ++i)
        many.append({10000 + i * 10000, 10000 + i * 10000 + 3000});
    QVERIFY(partsToListenAgain(all, many, first, 2000000).size() <= kMaxPartsAgain);
}

// The same chorus twice: the second is never put where the first is sung.
void TestWordTiming::identicalChorusesKeepTheirOwnPlaces()
{
    const QString text = QStringLiteral("the river runs\nsing it softly sing it clear\nby willow and stone\n"
                                        "sing it softly sing it clear");
    // The first chorus was missed; the second was heard.
    QList<LyricLine> lines = linesFromText(text);
    QList<HeardWord> said = heard(QStringLiteral("the river runs"), 1000);
    said += heard(QStringLiteral("by willow and stone"), 9000);
    said += heard(QStringLiteral("sing it softly sing it clear"), 12000);
    alignLyrics(lines, said);
    QCOMPARE(lines[1].startMs, qint64(-1));  // left for the user, not the second chorus's time
    QCOMPARE(lines[3].startMs, qint64(12000));
    // Both heard: each where it is sung.
    QList<LyricLine> both = linesFromText(text);
    QList<HeardWord> all = heard(QStringLiteral("the river runs"), 1000);
    all += heard(QStringLiteral("sing it softly sing it clear"), 3000);
    all += heard(QStringLiteral("by willow and stone"), 9000);
    all += heard(QStringLiteral("sing it softly sing it clear"), 12000);
    alignLyrics(both, all);
    QCOMPARE(both[1].startMs, qint64(3000));
    QCOMPARE(both[3].startMs, qint64(12000));
}

// "Oh" lines: one "oh" heard could be any of them, so none is guessed.
void TestWordTiming::repeatedSingleWordsAreNotGuessed()
{
    QList<LyricLine> lines = linesFromText(QStringLiteral("the kettle sings\noh\noh\ndown the lane"));
    QList<HeardWord> said = heard(QStringLiteral("the kettle sings"), 1000);
    said += heard(QStringLiteral("oh"), 4000);
    said += heard(QStringLiteral("down the lane"), 8000);
    alignLyrics(lines, said);
    QCOMPARE(lines[1].startMs, qint64(-1));
    QCOMPARE(lines[2].startMs, qint64(-1));
    QCOMPARE(lines[3].startMs, qint64(8000));
    // A line of many "oh"s with one heard: too little of it to trust.
    QList<LyricLine> ohs = linesFromText(QStringLiteral("the kettle sings\noh oh oh oh oh oh"));
    QList<HeardWord> one = heard(QStringLiteral("the kettle sings"), 1000);
    one += heard(QStringLiteral("oh"), 5000);
    alignLyrics(ohs, one);
    QCOMPARE(ohs[1].startMs, qint64(-1));
}

void TestWordTiming::aLongInstrumentalGapIsCrossed()
{
    QList<LyricLine> lines = linesFromText(QStringLiteral(
        "the kettle sings\na morning tune\nthe river runs\nby willow and stone"));
    QList<HeardWord> said = heard(QStringLiteral("the kettle sings"), 1000);
    said += heard(QStringLiteral("a morning tune"), 3000);
    said += heard(QStringLiteral("the river runs"), 75000);  // after a minute without singing
    said += heard(QStringLiteral("by willow and stone"), 78000);
    const AlignmentReport report = alignLyrics(lines, said);
    QVERIFY(report.uncertainLines.isEmpty());
    QCOMPARE(lines[2].startMs, qint64(75000));
    QVERIFY(lines[1].endMs < 10000);  // not stretched across the gap
    // Nothing to listen to again in a gap with no voice.
    QVERIFY(partsToListenAgain(lines, {{900, 5000}, {74800, 80000}}, said, 90000).isEmpty());
}

// A long held word heard at the end of a line, then a line whose first
// words were not heard: those words still get room before the first word
// heard, not squeezed into nothing.
void TestWordTiming::wordsAfterAHeldWordKeepTheirRoom()
{
    QList<LyricLine> lines = linesFromText(QStringLiteral("the kettle sings\nand the sparrows gather"));
    QList<HeardWord> said = heard(QStringLiteral("the kettle"), 1000);
    said.append(HeardWord{QStringLiteral("sings"), 1800, 6000, 0.9});  // held until the next word heard
    said += heard(QStringLiteral("sparrows gather"), 6000);
    alignLyrics(lines, said);
    SongLyrics song;
    song.durationMs = 20000;
    song.lines = lines;
    QVERIFY(completeTimes(song, nullptr));
    const LyricLine& second = song.lines[1];
    // (Before: both squeezed into the moment "sparrows" was heard.)
    QVERIFY2(second.startMs <= 6000 - 2 * 150, qPrintable(QString::number(second.startMs)));
    for (int k = 0; k + 1 < second.words.size(); ++k)
        QVERIFY(second.words[k + 1].startMs - second.words[k].startMs >= 150);
    QVERIFY(song.lines[0].endMs <= second.startMs);
}

void TestWordTiming::aPartHeardInItsOwnTimeIsPutInSongTime()
{
    const QByteArray json = whisperJson(heard(QStringLiteral("the river runs"), 1000));
    QString error;
    const QList<HeardWord> words = heardInPart(json, 60000, 60000, 70000, &error);
    QVERIFY2(error.isEmpty(), qPrintable(error));
    QCOMPARE(words.size(), 3);
    QCOMPARE(words[0].text, QStringLiteral("the"));
    QCOMPARE(words[0].startMs, qint64(61000));
    // Only what starts inside the part.
    QCOMPARE(heardInPart(json, 60000, 61200, 70000).size(), 2);
    // Stuck repeating itself (more words than can be sung): nothing.
    QStringList loop;
    for (int i = 0; i < 80; ++i)
        loop << QStringLiteral("again");
    QVERIFY(heardInPart(whisperJson(heard(loop.join(QLatin1Char(' ')), 0, 40, 10)), 0, 0, 5000).isEmpty());
}

void TestWordTiming::whatWasHeardAgainIsKeptAndMerged()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("heard-again.json"));
    const QList<TimeSpan> parts = {{10000, 20000}, {30000, 34000}};
    const QList<HeardWord> again = heard(QStringLiteral("the river runs"), 12000);
    QVERIFY(writeHeardAgain(path, parts, again));
    QList<TimeSpan> readParts;
    QList<HeardWord> readWords;
    QVERIFY(readHeardAgain(path, &readParts, &readWords));
    QCOMPARE(readParts, parts);
    QCOMPARE(readWords.size(), 3);
    QCOMPARE(readWords[1].text, QStringLiteral("river"));
    QCOMPARE(readWords[1].startMs, qint64(12400));
    QVERIFY(!readHeardAgain(dir.filePath(QStringLiteral("missing.json")), &readParts, &readWords));
    // Damaged in any way: none of it is used, and saying so.
    const auto damaged = [&](const QByteArray& json) {
        const QString bad = dir.filePath(QStringLiteral("bad.json"));
        QFile f(bad);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
            return false;
        f.write(json);
        f.close();
        // What the caller had is left exactly as it was.
        QList<TimeSpan> ps = {{1, 2}};
        QList<HeardWord> ws = {HeardWord{QStringLiteral("kept"), 5, 6, 0.5}};
        QString error;
        const QList<HeardWord> first = heard(QStringLiteral("a morning tune"), 1000);
        const bool refused = !readHeardAgain(bad, &ps, &ws);
        const bool untouched = ps == QList<TimeSpan>{{1, 2}} && ws.size() == 1 && ws[0].text == QStringLiteral("kept");
        const QList<HeardWord> kept = withHeardAgain(first, bad, nullptr, &error);
        bool same = kept.size() == first.size();
        for (qsizetype i = 0; same && i < kept.size(); ++i)
            same = kept[i].text == first[i].text && kept[i].startMs == first[i].startMs
                   && kept[i].endMs == first[i].endMs && kept[i].probability == first[i].probability;
        return refused && untouched && !error.isEmpty() && same;
    };
    QVERIFY(damaged("{not json"));
    QVERIFY(damaged(R"({"parts":{},"words":[]})"));
    QVERIFY(damaged(R"({"parts":[[10000]],"words":[]})"));
    QVERIFY(damaged(R"({"parts":[[10000,20000]],"words":[["river",12000]]})"));
    QVERIFY(damaged(R"({"parts":[[10000,20000]],"words":[["river","x",12400,0.9]]})"));
    QVERIFY(damaged(R"({"parts":[[20000,10000]],"words":[]})"));
    // A good entry before a damaged one: still none of it.
    QVERIFY(damaged(R"({"parts":[[10000,20000]],"words":[["river",12000,12400,0.9],["runs",-5,12800,0.9]]})"));
    // No file: nothing was listened to again (not a problem).
    QString none;
    int partsAgain = -1;
    QCOMPARE(withHeardAgain(again, dir.filePath(QStringLiteral("absent.json")), &partsAgain, &none).size(), again.size());
    QVERIFY(none.isEmpty());
    QCOMPARE(partsAgain, 0);

    // Inside a part heard again: its words replace the first ones there.
    // A part with nothing heard again keeps what was first heard in it.
    const QList<HeardWord> first = heard(QStringLiteral("a morning tune"), 1000)
                                   + heard(QStringLiteral("thank you"), 15000)  // misheard first time
                                   + heard(QStringLiteral("down the lane"), 31000);
    const QList<HeardWord> merged = mergeHeard(first, again, parts);
    QStringList texts;
    for (const HeardWord& h : merged)
        texts << h.text;
    QCOMPARE(texts, QStringList({QStringLiteral("a"), QStringLiteral("morning"), QStringLiteral("tune"),
                                 QStringLiteral("the"), QStringLiteral("river"), QStringLiteral("runs"),
                                 QStringLiteral("down"), QStringLiteral("the"), QStringLiteral("lane")}));
    for (int i = 1; i < merged.size(); ++i)
        QVERIFY(merged[i - 1].startMs <= merged[i].startMs);
}

void TestWordTiming::handPlacedLinesAreFoundAndListenedTo()
{
    SongLyrics song = placedByHand(QStringLiteral("the kettle sings\na morning tune\ndown the lane\nby the stone"),
                                   {1000, 5000, 9000}, 60000);
    QVERIFY(wordsNeedTiming(song.lines[0]));
    QVERIFY(wordsNeedTiming(song.lines[2]));
    QVERIFY(!wordsNeedTiming(song.lines[3]));  // no time yet
    // A word set by hand: its times are the user's, not waiting.
    QVERIFY(setWordStart(song, 1, 1, 5600));
    QVERIFY(!wordsNeedTiming(song.lines[1]));
    // A line timed by listening (not placed by hand) is not waiting either.
    LyricLine heardLine = song.lines[0];
    heardLine.manual = false;
    QVERIFY(!wordsNeedTiming(heardLine));

    const WordTimingPlan plan = wordTimingParts(song, {0, 1, 2, 3});
    QCOMPARE(plan.partsOfLine.size(), 3);  // line 3 has no time: nothing to listen to
    QVERIFY(!plan.partsOfLine.contains(3));
    for (auto it = plan.partsOfLine.cbegin(); it != plan.partsOfLine.cend(); ++it) {
        QVERIFY(!it.value().isEmpty());
        const TimeSpan own = plan.parts[it.value().first()];
        // From a little before the line's start, and never past the next line.
        QCOMPARE(own.first, song.lines[it.key()].startMs - kListenBeforeMs);
        if (it.key() + 1 < 3)
            QVERIFY(own.second <= song.lines[it.key() + 1].startMs);
    }
}

// The start the user gave stays exactly; the words follow the singing.
void TestWordTiming::wordsAreTimedFromAHandPlacedStart()
{
    SongLyrics song = placedByHand(QStringLiteral("the kettle sings\na morning tune\ndown the lane"),
                                   {1000, 6000, 12000}, 60000);
    // The first line was timed by listening and checked; the third has
    // word times the user set by hand: neither may change.
    song.lines[0].manual = false;
    for (TimedWord& w : song.lines[0].words)
        w.confidence = 0.95;
    QVERIFY(setWordStart(song, 2, 2, 12900));
    const SongLyrics before = song;
    QVERIFY(wordsNeedTiming(song.lines[1]));

    const WordTimingPlan plan = wordTimingParts(song, {1});
    QCOMPARE(plan.parts.size(), 1);
    // The singing, heard 150 ms after the start given; the words sung slowly.
    QList<QList<HeardWord>> byPart(plan.parts.size());
    byPart[0] = heard(QStringLiteral("a"), 6150, 200) + heard(QStringLiteral("morning"), 6700, 500)
                + heard(QStringLiteral("tune"), 7900, 900);
    const WordTimingReport report = timeWordsFromStarts(song, plan, byPart);
    QCOMPARE(report.timed, QList<int>{1});
    QVERIFY(report.notHeard.isEmpty());
    const LyricLine& line = song.lines[1];
    QCOMPARE(line.startMs, qint64(6000));        // exactly where it was put
    QCOMPARE(line.words[0].startMs, qint64(6000));
    QCOMPARE(line.words[1].startMs, qint64(6700));  // as sung, not spread evenly
    QCOMPARE(line.words[2].startMs, qint64(7900));
    QVERIFY(line.manual);
    QVERIFY(line.wordsTimedByListening);
    QVERIFY(!wordsNeedTiming(line));
    QCOMPARE(wordsOf(song.lines), wordsOf(before.lines));
    // Every other line exactly as it was.
    for (const int l : {0, 2}) {
        QCOMPARE(song.lines[l].startMs, before.lines[l].startMs);
        QCOMPARE(song.lines[l].endMs, before.lines[l].endMs);
        for (int k = 0; k < song.lines[l].words.size(); ++k) {
            QCOMPARE(song.lines[l].words[k].startMs, before.lines[l].words[k].startMs);
            QCOMPARE(song.lines[l].words[k].confidence, before.lines[l].words[k].confidence);
        }
    }
    QVERIFY(line.endMs <= song.lines[2].startMs);

    // Nothing heard: the line is left as it was, and said so.
    SongLyrics silent = before;
    const WordTimingReport none = timeWordsFromStarts(silent, plan, {QList<HeardWord>{}});
    QCOMPARE(none.notHeard, QList<int>{1});
    QVERIFY(none.timed.isEmpty());
    QCOMPARE(silent.lines[1].words[1].startMs, before.lines[1].words[1].startMs);
    QVERIFY(wordsNeedTiming(silent.lines[1]));
}

// A word heard but not given (or a word misheard as another) never becomes
// part of the song: only the times of the words given are set.
void TestWordTiming::wordTimingNeverAddsAWord()
{
    SongLyrics song = placedByHand(QStringLiteral("hold the lantern\nand come home"), {2000, 7000}, 30000);
    const QStringList given = wordsOf(song.lines);
    const WordTimingPlan plan = wordTimingParts(song, {0, 1});
    QList<QList<HeardWord>> byPart(plan.parts.size());
    for (int p = 0; p < plan.parts.size(); ++p) {
        byPart[p] = heard(QStringLiteral("Jack hold the Jack lanterns"), 2100) + heard(QStringLiteral("and Jack come home Jack"), 7100);
    }
    const WordTimingReport report = timeWordsFromStarts(song, plan, byPart);
    QCOMPARE(report.timed.size(), 2);
    QCOMPARE(wordsOf(song.lines), given);
    for (const LyricLine& line : song.lines) {
        QVERIFY(!line.text().contains(QStringLiteral("Jack")));
        for (const TimedWord& w : line.words)
            QVERIFY(w.text != QStringLiteral("Jack") && w.text != QStringLiteral("lanterns"));
    }
    QCOMPARE(song.lines[0].startMs, qint64(2000));
    QCOMPARE(song.lines[1].startMs, qint64(7000));
}

// Word times found by listening on a hand-placed line are the computer's:
// those it is not sure of are flagged, until the user checks or changes the
// line. Words only spread out evenly are flagged too.
void TestWordTiming::wordTimesToCheckAreFlaggedUntilChecked()
{
    KaraokeProject p;
    p.lyrics = placedByHand(QStringLiteral("the kettle sings\na morning tune today"), {1000, 6000}, 60000);
    TimingSummary s = timingSummary(p);
    QCOMPARE(s.lines, 2);
    QCOMPARE(s.timed, 2);
    QCOMPARE(s.placedByHand, 2);
    QCOMPARE(s.spreadOnly, 2);
    QCOMPARE(s.firstToCheck, 0);
    QList<ReviewFlag> flags = reviewFlags(p);
    int spread = 0;
    for (const ReviewFlag& f : flags)
        spread += f.kind == FlagKind::NotSure && f.text.contains(QStringLiteral("spread out evenly"));
    QCOMPARE(spread, 2);

    const WordTimingPlan plan = wordTimingParts(p.lyrics, {0, 1});
    QList<QList<HeardWord>> byPart(plan.parts.size());
    for (int i = 0; i < plan.parts.size(); ++i)
        byPart[i] = heard(QStringLiteral("the kettle sings"), 1100) + heard(QStringLiteral("a morning"), 6100, 300, 100, 0.95)
                    + heard(QStringLiteral("tune"), 7000, 300, 100, 0.2)  // barely heard
                    + heard(QStringLiteral("today"), 7500, 300, 100, 0.95);
    const WordTimingReport report = timeWordsFromStarts(p.lyrics, plan, byPart);
    QCOMPARE(report.timed.size(), 2);
    QCOMPARE(report.wordsToCheck, 1);
    s = timingSummary(p);
    QCOMPARE(s.spreadOnly, 0);
    QCOMPARE(s.wordsToCheck, 1);
    QCOMPARE(s.firstToCheck, 1);
    QCOMPARE(s.untimed, 0);
    flags = reviewFlags(p);
    const auto toCheck = std::find_if(flags.cbegin(), flags.cend(), [](const ReviewFlag& f) {
        return f.kind == FlagKind::NotSure && f.line == 1;
    });
    QVERIFY(toCheck != flags.cend());
    QCOMPARE(toCheck->word, 2);
    QVERIFY(std::none_of(flags.cbegin(), flags.cend(), [](const ReviewFlag& f) { return f.line == 0; }));
    // It Is Right: checked, not flagged again (and not twice).
    QVERIFY(markChecked(p, *toCheck));
    QVERIFY(!p.lyrics.lines[1].wordsTimedByListening);
    QVERIFY(!markChecked(p, *toCheck));
    QCOMPARE(timingSummary(p).wordsToCheck, 0);
    const QList<ReviewFlag> after = reviewFlags(p);
    QVERIFY(std::none_of(after.cbegin(), after.cend(), [](const ReviewFlag& f) { return f.line >= 0; }));
    // Changing a line by hand checks it too.
    p.lyrics.lines[0].wordsTimedByListening = true;
    p.lyrics.lines[0].words[1].confidence = 0.1;
    QCOMPARE(timingSummary(p).wordsToCheck, 1);
    QVERIFY(setWordStart(p.lyrics, 0, 1, 1450));
    QCOMPARE(timingSummary(p).wordsToCheck, 0);
    // Spread out evenly and said to be right: no longer waiting.
    KaraokeProject q;
    q.lyrics = placedByHand(QStringLiteral("down the lane"), {3000}, 60000);
    const auto lineFlags = [](const KaraokeProject& k) {
        QList<ReviewFlag> out;
        for (const ReviewFlag& f : reviewFlags(k)) {
            if (f.line >= 0)
                out.append(f);
        }
        return out;
    };
    const QList<ReviewFlag> spreadFlags = lineFlags(q);
    QCOMPARE(spreadFlags.size(), 1);
    QVERIFY(markChecked(q, spreadFlags.first()));
    QVERIFY(!q.lyrics.lines[0].wordsSpread);
    QVERIFY(!wordsNeedTiming(q.lyrics.lines[0]));
    QVERIFY(lineFlags(q).isEmpty());
    // Lines without a time come first in the summary.
    KaraokeProject r;
    r.lyrics = placedByHand(QStringLiteral("the kettle sings\na morning tune\ndown the lane"), {1000}, 60000);
    s = timingSummary(r);
    QCOMPARE(s.untimed, 2);
    QCOMPARE(s.firstUntimed, 1);
}

void TestWordTiming::wordTimingIsSavedAndReadBack()
{
    KaraokeProject p;
    p.lyrics = placedByHand(QStringLiteral("the kettle sings\na morning tune"), {1000, 6000}, 60000);
    p.lyrics.title = QStringLiteral("Morning Lane");
    const WordTimingPlan plan = wordTimingParts(p.lyrics, {1});
    timeWordsFromStarts(p.lyrics, plan, {heard(QStringLiteral("a morning tune"), 6200, 400, 200, 0.3)});
    QVERIFY(p.lyrics.lines[1].wordsTimedByListening);
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("song.fksproj"));
    QString error;
    QVERIFY2(saveProject(p, path, &error), qPrintable(error));
    KaraokeProject back;
    QVERIFY2(loadProject(path, &back, &error), qPrintable(error));
    QVERIFY(back.lyrics.lines[1].wordsTimedByListening);
    QVERIFY(!back.lyrics.lines[0].wordsTimedByListening);
    QVERIFY(back.lyrics.lines[1].manual);
    QVERIFY(wordsNeedTiming(back.lyrics.lines[0]));
    for (int k = 0; k < 3; ++k) {
        QCOMPARE(back.lyrics.lines[1].words[k].startMs, p.lyrics.lines[1].words[k].startMs);
        QCOMPARE(back.lyrics.lines[1].words[k].confidence, p.lyrics.lines[1].words[k].confidence);
    }
    QCOMPARE(timingSummary(back).wordsToCheck, timingSummary(p).wordsToCheck);
}

// "Oh" lines placed by hand: the "oh" heard just before this line's start
// is the line before's, not this one's (the singing of this one was missed).
void TestWordTiming::aRepeatBeforeThePlacedStartIsNotThisLine()
{
    SongLyrics song = placedByHand(QStringLiteral("oh\noh\noh"), {3000, 4000, 5000}, 30000);
    const WordTimingPlan plan = wordTimingParts(song, {1});
    // Heard: the first "oh" (in this line's lead-in), not the second.
    const QList<HeardWord> previousOnly = heard(QStringLiteral("oh"), 3500, 300);
    SongLyrics a = song;
    WordTimingReport report = timeWordsFromStarts(a, plan, QList<QList<HeardWord>>(plan.parts.size(), previousOnly));
    QCOMPARE(report.notHeard, QList<int>{1});
    QVERIFY(report.timed.isEmpty());
    QVERIFY(!a.lines[1].wordsTimedByListening);
    // Heard where it was put (and the next one too): this one is timed.
    const QList<HeardWord> both = heard(QStringLiteral("oh"), 4050, 300) + heard(QStringLiteral("oh"), 5050, 300);
    SongLyrics b = song;
    report = timeWordsFromStarts(b, plan, QList<QList<HeardWord>>(plan.parts.size(), both));
    QCOMPARE(report.timed, QList<int>{1});
    QCOMPARE(b.lines[1].startMs, qint64(4000));
    QVERIFY(b.lines[1].endMs <= 5000);
    // Heard only a moment before where it was put: it may be the line
    // before's, so nothing is taken.
    const QList<HeardWord> early = heard(QStringLiteral("oh"), 3900, 300);
    SongLyrics c = song;
    report = timeWordsFromStarts(c, plan, QList<QList<HeardWord>>(plan.parts.size(), early));
    QCOMPARE(report.notHeard, QList<int>{1});
    // A longer line placed a little late, heard going on after its start:
    // its first word, heard before the start, is used and marked to check.
    SongLyrics late = placedByHand(QStringLiteral("the kettle sings\nhold the lantern near"), {1000, 4000}, 30000);
    const WordTimingPlan latePlan = wordTimingParts(late, {1});
    const QList<HeardWord> sung = heard(QStringLiteral("hold"), 3700, 250)
                                  + heard(QStringLiteral("the lantern near"), 4100, 250, 100);
    report = timeWordsFromStarts(late, latePlan, QList<QList<HeardWord>>(latePlan.parts.size(), sung));
    QCOMPARE(report.timed, QList<int>{1});
    QCOMPARE(late.lines[1].startMs, qint64(4000));
    QCOMPARE(late.lines[1].words[1].startMs, qint64(4100));
    QVERIFY(late.lines[1].words[0].confidence < kNotSureConfidence);
}

// No room for the words heard (an older project's very short line, or a
// line right up against the next): left as it was, reported, never
// squeezed into words of no length.
void TestWordTiming::aLineWithNoRoomIsLeftAsPlaced()
{
    SongLyrics song = placedByHand(QStringLiteral("the kettle sings\ndown the lane"), {1000, 8000}, 30000);
    LyricLine& tight = song.lines[1];
    tight.startMs = 8000;  // 100 ms: shorter than any line the editor makes
    tight.endMs = 8100;
    song.lines.append(linesFromText(QStringLiteral("by the stone")).first());
    QVERIFY(placeLine(song, 2, 8100));
    for (int k = 0; k < tight.words.size(); ++k) {
        song.lines[1].words[k].startMs = 8000 + k * 30;
        song.lines[1].words[k].endMs = 8000 + k * 30 + 30;
    }
    const SongLyrics before = song;
    const WordTimingPlan plan = wordTimingParts(song, {1});
    const QList<HeardWord> sung = heard(QStringLiteral("down the lane"), 8000, 400);
    const WordTimingReport report = timeWordsFromStarts(song, plan, QList<QList<HeardWord>>(plan.parts.size(), sung));
    QCOMPARE(report.notHeard, QList<int>{1});
    QCOMPARE(song.lines[1].endMs, before.lines[1].endMs);
    QCOMPARE(song.lines[1].words[2].startMs, before.lines[1].words[2].startMs);
    // Many words, few heard, in a short space: every word still in order
    // and lasting a moment, or the line is left alone.
    SongLyrics many = placedByHand(QStringLiteral("one two three four five six seven eight nine ten\nnext"),
                                   {1000, 1900}, 30000);
    const WordTimingPlan manyPlan = wordTimingParts(many, {0});
    const QList<HeardWord> some = heard(QStringLiteral("one two three four five six"), 1000, 100, 20);
    timeWordsFromStarts(many, manyPlan, QList<QList<HeardWord>>(manyPlan.parts.size(), some));
    const LyricLine& line = many.lines[0];
    QVERIFY(line.endMs <= many.lines[1].startMs);
    for (int k = 0; k < line.words.size(); ++k) {
        QVERIFY(line.words[k].endMs > line.words[k].startMs);
        if (k > 0)
            QVERIFY(line.words[k].startMs > line.words[k - 1].startMs);
    }
}

// Before word times set by hand were marked, a project kept them like
// spread-out words. A line whose words were dragged is not taken for one
// waiting to be timed (so timing all such lines cannot overwrite them);
// a placed line whose start or end was moved since still is.
void TestWordTiming::wordsDraggedByHandInAnOlderProjectAreKept()
{
    SongLyrics song = placedByHand(QStringLiteral("the kettle sings a morning tune"), {1000}, 30000);
    QVERIFY(wordsNeedTiming(song.lines[0]));
    SongLyrics moved = song;
    QVERIFY(moveLine(moved, 0, 1500));
    QVERIFY(wordsNeedTiming(moved.lines[0]));
    SongLyrics longer = song;
    QVERIFY(setLineEnd(longer, 0, longer.lines[0].endMs + 3000));
    QVERIFY(wordsNeedTiming(longer.lines[0]));
    SongLyrics later = song;
    QVERIFY(setLineStart(later, 0, 1200));
    QVERIFY(wordsNeedTiming(later.lines[0]));
    // As an older version saved a word dragged by hand (not marked sure,
    // nor marked spread).
    const auto older = [](SongLyrics s) {
        for (LyricLine& l : s.lines)
            l.wordsSpread = false;
        return s;
    };
    QVERIFY(wordsNeedTiming(older(song).lines[0]));
    QVERIFY(wordsNeedTiming(older(moved).lines[0]));
    QVERIFY(wordsNeedTiming(older(longer).lines[0]));
    QVERIFY(wordsNeedTiming(older(later).lines[0]));
    SongLyrics dragged = older(song);
    dragged.lines[0].words[3].startMs += 180;
    dragged.lines[0].words[2].endMs = dragged.lines[0].words[3].startMs;
    QVERIFY(!wordsNeedTiming(dragged.lines[0]));
    // Two words: a dragged boundary cannot be told from a spread one, so
    // an older line of two words is kept; one word has nothing to drag.
    QVERIFY(!wordsNeedTiming(older(placedByHand(QStringLiteral("down there"), {1000}, 30000)).lines[0]));
    QVERIFY(wordsNeedTiming(older(placedByHand(QStringLiteral("oh"), {1000}, 30000)).lines[0]));
    // Lines placed now are marked, however short; dragging a word (now
    // marked sure) ends the wait.
    SongLyrics two = placedByHand(QStringLiteral("down there"), {1000}, 30000);
    QVERIFY(two.lines[0].wordsSpread && wordsNeedTiming(two.lines[0]));
    QVERIFY(setWordStart(two, 0, 1, two.lines[0].words[1].startMs + 100));
    QVERIFY(!wordsNeedTiming(two.lines[0]));
    // Timed from what is heard: no longer spread.
    QList<LyricLine> heardLines = placedByHand(QStringLiteral("down there"), {1000}, 30000).lines;
    QVERIFY(heardLines[0].wordsSpread);
    alignLyrics(heardLines, heard(QStringLiteral("down there"), 1200));
    QVERIFY(!heardLines[0].wordsSpread);
    QList<LyricLine> unheard = placedByHand(QStringLiteral("down there"), {1000}, 30000).lines;
    alignLyrics(unheard, {});
    QVERIFY(!unheard[0].wordsSpread);
    // Kept when saved.
    KaraokeProject p;
    p.lyrics = placedByHand(QStringLiteral("down there"), {1000}, 30000);
    QTemporaryDir dir;
    QVERIFY(saveProject(p, dir.filePath(QStringLiteral("p.fksproj")), nullptr));
    KaraokeProject back;
    QVERIFY(loadProject(dir.filePath(QStringLiteral("p.fksproj")), &back, nullptr));
    QVERIFY(back.lyrics.lines[0].wordsSpread);
}

// Only the first and last words heard: the words between are sung after
// the first, so they share its time rather than being pushed onto the last.
void TestWordTiming::wordsBetweenTwoHeardWordsHaveRoom()
{
    SongLyrics song = placedByHand(QStringLiteral("hold the lantern near\nby the stone"), {2000, 9000}, 30000);
    const WordTimingPlan plan = wordTimingParts(song, {0});
    const QList<HeardWord> sung = {HeardWord{QStringLiteral("hold"), 2000, 3500, 0.9},  // held to "near"
                                   HeardWord{QStringLiteral("near"), 3500, 4200, 0.9}};
    const WordTimingReport report = timeWordsFromStarts(song, plan, QList<QList<HeardWord>>(plan.parts.size(), sung));
    QCOMPARE(report.timed, QList<int>{0});
    const LyricLine& line = song.lines[0];
    QCOMPARE(line.words[3].startMs, qint64(3500));
    QVERIFY(line.words[1].startMs > 2000 && line.words[2].startMs > line.words[1].startMs
            && line.words[2].startMs < 3500);
    QCOMPARE(report.wordsToCheck, 2);  // the two not heard
}

QTEST_GUILESS_MAIN(TestWordTiming)
#include "tst_wordtiming.moc"
