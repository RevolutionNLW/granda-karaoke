// What the Song Maker asks the user to check (stage E), typed part labels,
// words timed again with hand-made changes kept, and what is kept in the
// project for it. Invented words only.
#include "maker/KaraokeProject.h"
#include "maker/LyricsAlignment.h"
#include "maker/LyricsEditing.h"
#include "maker/PlaybackLyrics.h"
#include "maker/ReviewFlags.h"

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>

using namespace maker;

namespace {

LyricLine timedLine(qint64 start, const QStringList& words, qint64 wordMs = 400, double confidence = 0.9)
{
    LyricLine l;
    qint64 t = start;
    for (const QString& w : words) {
        l.words.append(TimedWord{w, t, t + wordMs, confidence});
        t += wordMs;
    }
    l.startMs = start;
    l.endMs = t;
    return l;
}

QStringList words(const QString& text)
{
    return text.split(QLatin1Char(' '));
}

// A clear steady beat at 120 a minute (beat 0 at 0 ms).
TimingMap clearBeat(qint64 durationMs)
{
    TimingMap t = steadyGrid(120, 0, durationMs, Meter{});
    t.confidence = 0.9;
    t.meterConfidence = 0.9;
    t.tempoManual = t.meterManual = false;  // as if found by listening
    return t;
}

bool has(const QList<ReviewFlag>& flags, FlagKind kind, int line = -2)
{
    return std::any_of(flags.begin(), flags.end(),
                       [&](const ReviewFlag& f) { return f.kind == kind && (line == -2 || f.line == line); });
}

int countOf(const QList<ReviewFlag>& flags, FlagKind kind)
{
    return int(std::count_if(flags.begin(), flags.end(), [&](const ReviewFlag& f) { return f.kind == kind; }));
}

// A clean song: three clear lines with singing heard under each.
KaraokeProject cleanSong()
{
    KaraokeProject p;
    p.lyrics.durationMs = 60000;
    p.lyrics.lines = {timedLine(4000, words(QStringLiteral("the kettle sings a tune"))),
                      timedLine(8000, words(QStringLiteral("down the lane we go"))),
                      timedLine(12000, words(QStringLiteral("and the cat stays home")))};
    p.timing = clearBeat(p.lyrics.durationMs);
    p.voiceHeard = {{4000, 6000}, {8000, 10000}, {12000, 14000}};
    updateAutomaticTiming(p);
    return p;
}

} // namespace

class TestReviewFlags : public QObject {
    Q_OBJECT

private slots:
    void typedLabelsNameTheParts();
    void whisperSureness();
    void wordsNotSureAreFlaggedUntilChecked();
    void aCleanSongHasNothingToCheck();
    void everyKindOfProblemIsFound();
    void theComputerGettingStuckIsFound();
    void checkedProblemsStayChecked();
    void timingTheWordsAgainKeepsHandWork();
    void projectKeepsWhatWasHeard();
    void suppliedWordsAreNeverChangedByWhatWasHeard();
    void typedWordsThatSoundedDifferentAreShown();
    void wordsAreLinedUpWithTheFewestChanges();
    void comparingIsBoundedForTheWholeSong();
    void aSecondListeningPointsOutWordsToCheck();
};

void TestReviewFlags::typedLabelsNameTheParts()
{
    const QList<LyricLine> lines = linesFromText(QStringLiteral(
        "[Verse 1]\nthe kettle sings\na tune\n\n(Chorus)\ndown the lane\n(Ooh, ooh)\n[Bridge: both]\nhome again\n[Outro]"));
    QCOMPARE(lines.size(), 5);
    QCOMPARE(lines[0].section, QStringLiteral("Verse 1"));
    QCOMPARE(lines[0].text(), QStringLiteral("the kettle sings"));
    QVERIFY(lines[1].section.isEmpty());
    QCOMPARE(lines[2].section, QStringLiteral("Chorus"));
    // A sung line in round brackets stays a sung line.
    QCOMPARE(lines[3].text(), QStringLiteral("(Ooh, ooh)"));
    QVERIFY(lines[3].section.isEmpty());
    QCOMPARE(lines[4].section, QStringLiteral("Bridge: both"));
    QVERIFY(sectionLabel(QStringLiteral("(repeat chorus x2)")) == QStringLiteral("repeat chorus x2"));
    QVERIFY(sectionLabel(QStringLiteral("(we all sing)")).isEmpty());
    for (const char* label : {"(Chorus)", "(Verse 2)", "(Chorus x3)", "(Repeat the chorus)", "(Instrumental break)",
                              "(Guitar solo)", "(Chorus: everyone)", "(Pre-chorus 2)", "(Outro - fade)"}) {
        const bool isPart = QLatin1String(label) != QLatin1String("(Guitar solo)");
        QVERIFY2(sectionLabel(QString::fromUtf8(label)).isEmpty() != isPart, label);
    }
    // Sung lines that only start with a part's name stay sung.
    for (const char* sung : {"(Chorus, we sing all night)", "(Verse by verse)", "(Break it down)",
                             "(Bridge over the water)", "(Hook, line and sinker)", "(Tag, you're it)",
                             "(Ending all the same)", "(Solo in the moonlight)"})
        QVERIFY2(sectionLabel(QString::fromUtf8(sung)).isEmpty(), sung);

    // Timed, they become parts of the song (in the editor), never sung
    // and never shown to the singer.
    KaraokeProject p;
    p.lyrics.durationMs = 60000;
    p.lyrics.lines = lines;
    qint64 t = 2000;
    for (LyricLine& l : p.lyrics.lines) {
        l = LyricLine{timedLine(t, words(l.text())).words, t, t + 1500, false, l.section};
        t += 3000;
    }
    updateAutomaticTiming(p);
    QStringList labels;
    for (const SongSection& s : p.sections) {
        if (s.kind != QLatin1String("instrumental"))
            labels << s.label + QLatin1Char('@') + QString::number(s.startMs) + QLatin1Char('-') + QString::number(s.endMs);
    }
    QCOMPARE(labels, (QStringList{QStringLiteral("Verse 1@2000-6500"), QStringLiteral("Chorus@8000-12500"),
                                  QStringLiteral("Bridge: both@14000-15500")}));
    const lyrics::ModernLyrics modern = modernLyricsFor(p, {}, {});
    for (const lyrics::Section& s : modern.sections)
        QCOMPARE(s.kind, QStringLiteral("instrumental"));
    for (const lyrics::Line& l : modern.lines) {
        for (const lyrics::Word& w : l.words)
            QVERIFY(!w.text.startsWith(QLatin1Char('[')));
    }
    // Named by hand, and the name moves with its line.
    QVERIFY(setLineSection(p.lyrics, 1, QStringLiteral("[Pre-chorus]")));
    QCOMPARE(p.lyrics.lines[1].section, QStringLiteral("Pre-chorus"));
    QVERIFY(!setLineSection(p.lyrics, 1, QStringLiteral("Pre-chorus")));
    QVERIFY(moveLine(p.lyrics, 1, 5200));
    updateAutomaticTiming(p);
    QVERIFY(std::any_of(p.sections.begin(), p.sections.end(),
                        [](const SongSection& s) { return s.label == QLatin1String("Pre-chorus") && s.startMs == 5200; }));
    // A copied line does not copy where a part begins.
    const int copy = duplicateLine(p.lyrics, 0);
    QVERIFY(p.lyrics.lines[copy].section.isEmpty());
}

void TestReviewFlags::whisperSureness()
{
    // Tokens' probabilities become each word's (their mean).
    const QJsonObject seg{
        {QStringLiteral("offsets"), QJsonObject{{QStringLiteral("from"), 1000}, {QStringLiteral("to"), 3000}}},
        {QStringLiteral("tokens"),
         QJsonArray{QJsonObject{{QStringLiteral("text"), QStringLiteral(" ket")}, {QStringLiteral("p"), 0.9},
                                {QStringLiteral("t_dtw"), 100},
                                {QStringLiteral("offsets"), QJsonObject{{QStringLiteral("from"), 1000}, {QStringLiteral("to"), 1200}}}},
                    QJsonObject{{QStringLiteral("text"), QStringLiteral("tle")}, {QStringLiteral("p"), 0.5},
                                {QStringLiteral("t_dtw"), 120},
                                {QStringLiteral("offsets"), QJsonObject{{QStringLiteral("from"), 1200}, {QStringLiteral("to"), 1400}}}},
                    QJsonObject{{QStringLiteral("text"), QStringLiteral(" sings")}, {QStringLiteral("p"), 0.2},
                                {QStringLiteral("t_dtw"), 160},
                                {QStringLiteral("offsets"), QJsonObject{{QStringLiteral("from"), 1600}, {QStringLiteral("to"), 2000}}}}}}};
    const QByteArray json = QJsonDocument(QJsonObject{{QStringLiteral("transcription"), QJsonArray{seg}}}).toJson();
    const QList<HeardWord> heard = heardWordsFromWhisperJson(json);
    QCOMPARE(heard.size(), 2);
    QCOMPARE(heard[0].text, QStringLiteral("kettle"));
    QVERIFY(qAbs(heard[0].probability - 0.7) < 1e-9);
    QVERIFY(qAbs(heard[1].probability - 0.2) < 1e-9);

    // Typed words take the sureness of what they matched; a near match is
    // less sure; a word not heard has none.
    QList<LyricLine> lines = linesFromText(QStringLiteral("the kettle sings"));
    const QList<HeardWord> close = {{QStringLiteral("kettle"), 1000, 1400, 0.8}, {QStringLiteral("sing"), 1600, 2000, 0.9}};
    alignLyrics(lines, close);
    QVERIFY(lines[0].startMs >= 0);
    QCOMPARE(lines[0].words[1].confidence, 0.8);
    QVERIFY(qAbs(lines[0].words[2].confidence - 0.54) < 1e-9);  // "sing" for "sings"
    QCOMPARE(lines[0].words[0].confidence, 0.0);                 // not heard
    QList<HeardWord> said;
    lines = linesFromText(QStringLiteral("the old kettle sings"));
    said = {{QStringLiteral("the"), 800, 1000, 1.0}, {QStringLiteral("kettle"), 1400, 1800, 0.8},
            {QStringLiteral("sings"), 1800, 2200, 0.9}};
    alignLyrics(lines, said);
    QVERIFY(lines[0].startMs >= 0);
    QCOMPARE(lines[0].words[1].confidence, 0.0);
    // Words the computer wrote carry whisper's own sureness.
    const QList<LyricLine> draft = draftLinesFromHeard(said);
    QCOMPARE(draft[0].words[1].confidence, 0.8);
}

void TestReviewFlags::wordsNotSureAreFlaggedUntilChecked()
{
    KaraokeProject p = cleanSong();
    p.lyrics.lines[1].words[2].confidence = 0.3;   // may be misheard
    p.lyrics.lines[2].words[1].confidence = 0;     // one word not heard: fine
    QList<ReviewFlag> flags = reviewFlags(p);
    QCOMPARE(countOf(flags, FlagKind::NotSure), 1);
    QVERIFY(has(flags, FlagKind::NotSure, 1));
    const ReviewFlag notSure = *std::find_if(flags.begin(), flags.end(),
                                             [](const ReviewFlag& f) { return f.kind == FlagKind::NotSure; });
    QCOMPARE(notSure.word, 2);
    QVERIFY(notSure.text.contains(QStringLiteral("1 word may be misheard")));
    // Two words of five not heard: their times are guesses.
    p.lyrics.lines[2].words[3].confidence = 0;
    flags = reviewFlags(p);
    QVERIFY(has(flags, FlagKind::NotSure, 2));
    // "It is right" marks the line as checked by hand: not flagged again.
    QVERIFY(markChecked(p, notSure));
    QVERIFY(p.lyrics.lines[1].manual);
    QVERIFY(!markChecked(p, notSure));
    flags = reviewFlags(p);
    QVERIFY(!has(flags, FlagKind::NotSure, 1));
    QVERIFY(has(flags, FlagKind::NotSure, 2));
    // Changing a line by hand also counts as checking it.
    QVERIFY(setLineText(p.lyrics, 2, QStringLiteral("and the cat stays home")));
    QVERIFY(!has(reviewFlags(p), FlagKind::NotSure, 2));
}

void TestReviewFlags::aCleanSongHasNothingToCheck()
{
    const QList<ReviewFlag> flags = reviewFlags(cleanSong());
    QStringList texts;
    for (const ReviewFlag& f : flags)
        texts << f.text;
    QVERIFY2(flags.isEmpty(), qPrintable(texts.join(QLatin1Char('|'))));
}

void TestReviewFlags::everyKindOfProblemIsFound()
{
    KaraokeProject p = cleanSong();
    p.timing.confidence = 0.2;  // the beat not heard clearly
    LyricLine untimed;
    untimed.words = {TimedWord{QStringLiteral("lost"), -1, -1}};
    p.lyrics.lines.append(timedLine(16000, words(QStringLiteral("a b c d e f")), 50));  // 6 words in 0.3 s
    p.lyrics.lines.append(timedLine(20000, words(QStringLiteral("nobody sings here at all")), 400));
    p.lyrics.lines.append(timedLine(24000, words(QStringLiteral("this line goes on and on and on for ever more")), 300));
    p.lyrics.lines.append(timedLine(27400, words(QStringLiteral("oh")), 400));
    p.lyrics.lines.append(untimed);
    p.voiceHeard.append({16000, 16300});
    p.voiceHeard.append({24000, 27800});
    p.voiceHeard.append({35000, 39000});  // singing, no words
    // A count-in set by hand over the line before.
    p.countIns.append(CountIn{8000, 8, true, true});
    updateAutomaticTiming(p);
    const QList<ReviewFlag> flags = reviewFlags(p);
    QVERIFY(has(flags, FlagKind::Beat, -1));
    QCOMPARE(flags.first().kind, FlagKind::Beat);  // the song's own first
    QVERIFY(has(flags, FlagKind::OddTiming, 3));
    QVERIFY(has(flags, FlagKind::NoVoice, 4));
    QVERIFY(has(flags, FlagKind::LongLine, 5));
    QVERIFY(has(flags, FlagKind::ShortLine, 6));
    QVERIFY(has(flags, FlagKind::NoTime, 7));
    QVERIFY(has(flags, FlagKind::MissingWords, -1));
    QVERIFY(has(flags, FlagKind::CountIn));
    const ReviewFlag missing = *std::find_if(flags.begin(), flags.end(),
                                             [](const ReviewFlag& f) { return f.kind == FlagKind::MissingWords; });
    QVERIFY(missing.fromMs >= 35000 && missing.toMs == 39000);
    QVERIFY(missing.text.contains(QStringLiteral("0:35")));
    // In song order (after the song's own).
    qint64 previous = -1;
    for (int i = 1; i < flags.size(); ++i) {
        const ReviewFlag& f = flags[i];
        const qint64 at = f.fromMs >= 0 ? f.fromMs : (f.line >= 0 ? p.lyrics.lines[f.line].startMs : 0);
        if (at < 0)
            continue;  // no time: placed with its neighbours
        QVERIFY2(at >= previous, qPrintable(f.text));
        previous = at;
    }
    // A line with no time cannot just be called right.
    const ReviewFlag noTime = *std::find_if(flags.begin(), flags.end(),
                                            [](const ReviewFlag& f) { return f.kind == FlagKind::NoTime; });
    QVERIFY(!noTime.canBeChecked());
    QVERIFY(!markChecked(p, noTime));
    // Without a beat at all: tap it.
    p.timing = TimingMap{};
    QVERIFY(reviewFlags(p).first().text.contains(QStringLiteral("No beat")));
    // A beat set by hand is not questioned.
    p.timing = clearBeat(p.lyrics.durationMs);
    p.timing.confidence = 0.1;
    p.timing.tempoManual = p.timing.meterManual = true;
    QVERIFY(!has(reviewFlags(p), FlagKind::Beat));
}

void TestReviewFlags::theComputerGettingStuckIsFound()
{
    KaraokeProject p = cleanSong();
    p.lyrics.lines = {timedLine(4000, words(QStringLiteral("la la la la la"))),
                      timedLine(8000, words(QStringLiteral("round we go"))),
                      timedLine(10000, words(QStringLiteral("round we go"))),
                      timedLine(12000, words(QStringLiteral("round we go")))};
    p.voiceHeard = {{4000, 14000}};
    // Typed lyrics may repeat on purpose.
    p.transcriptionModel = QStringLiteral("typed; timed by listening");
    QCOMPARE(countOf(reviewFlags(p), FlagKind::Repeated), 0);
    p.transcriptionModel = QStringLiteral("written by the computer (draft)");
    const QList<ReviewFlag> flags = reviewFlags(p);
    QVERIFY(has(flags, FlagKind::Repeated, 0));
    QVERIFY(has(flags, FlagKind::Repeated, 1));
    QVERIFY(has(flags, FlagKind::Repeated, 2));
    QVERIFY(has(flags, FlagKind::Repeated, 3));
}

void TestReviewFlags::checkedProblemsStayChecked()
{
    KaraokeProject p = cleanSong();
    p.voiceHeard.append({30000, 34000});
    p.timing.confidence = 0.2;
    QList<ReviewFlag> flags = reviewFlags(p);
    QCOMPARE(flags.size(), 2);
    for (const ReviewFlag& f : flags)
        QVERIFY(markChecked(p, f));
    QVERIFY(reviewFlags(p).isEmpty());
    // Kept with the song.
    KaraokeProject back;
    QString error;
    QVERIFY2(projectFromJson(projectToJson(p), &back, &error), qPrintable(error));
    QCOMPARE(back.checked, p.checked);
    QVERIFY(reviewFlags(back).isEmpty());
    // Something new in another place is still asked about.
    back.voiceHeard.append({45000, 48000});
    QCOMPARE(countOf(reviewFlags(back), FlagKind::MissingWords), 1);
}

void TestReviewFlags::timingTheWordsAgainKeepsHandWork()
{
    // Heard: each line's words, a little later than they are now.
    QList<HeardWord> heard;
    const QStringList texts = {QStringLiteral("the kettle sings"), QStringLiteral("a merry tune"),
                               QStringLiteral("down the lane"), QStringLiteral("we all go")};
    qint64 at = 2300;
    for (const QString& t : texts) {
        for (const QString& w : words(t)) {
            heard.append(HeardWord{w, at, at + 300, 0.9});
            at += 300;
        }
        at += 2100;
    }
    QList<LyricLine> lines;
    qint64 start = 2000;
    for (const QString& t : texts) {
        lines.append(timedLine(start, words(t), 300));
        start += 3000;
    }
    // Line 1 set by hand somewhere else; line 3 set by hand where line 2
    // would be timed (so line 2 keeps its time).
    lines[1] = timedLine(4600, words(texts[1]), 300);
    lines[1].manual = true;
    lines[3] = timedLine(9000, words(texts[3]), 300);
    lines[3].manual = true;
    const QList<LyricLine> before = lines;
    const int changed = retimeUnmarkedLines(lines, heard, 30000);
    QCOMPARE(changed, 1);
    QCOMPARE(lines[0].startMs, qint64(2300));  // timed again from what was heard
    QCOMPARE(lines[0].words[1].startMs, qint64(2600));
    QCOMPARE(lines[0].words[1].confidence, 0.9);
    QVERIFY(!lines[0].manual);
    QCOMPARE(lines[1].startMs, before[1].startMs);  // hand-made: untouched
    QCOMPARE(lines[1].words[0].startMs, before[1].words[0].startMs);
    QCOMPARE(lines[2].startMs, before[2].startMs);  // would run into line 3: as it was
    QCOMPARE(lines[3].startMs, before[3].startMs);
    // Again: nothing more to change.
    QCOMPARE(retimeUnmarkedLines(lines, heard, 30000), 0);
    // Nothing heard kept: nothing done.
    QCOMPARE(retimeUnmarkedLines(lines, {}, 30000), 0);
    // Far too many words to match (memory and time stay bounded): refused,
    // nothing changed.
    QList<LyricLine> huge;
    for (int l = 0; l < 600; ++l)
        huge.append(timedLine(l * 3000, words(QStringLiteral("one two three four five")), 300));
    QList<HeardWord> heardLots;
    for (int w = 0; w < 2000; ++w)
        heardLots.append(HeardWord{QStringLiteral("one"), w * 900, w * 900 + 300, 0.9});
    const QList<LyricLine> hugeBefore = huge;
    QCOMPARE(retimeUnmarkedLines(huge, heardLots, 600 * 3000), -1);
    QCOMPARE(huge[5].startMs, hugeBefore[5].startMs);
    const AlignmentReport refused = alignLyrics(huge, heardLots);
    QVERIFY(refused.tooLong);
    QVERIFY(!refused.confident());
    QCOMPARE(huge[5].startMs, hugeBefore[5].startMs);
}

void TestReviewFlags::projectKeepsWhatWasHeard()
{
    KaraokeProject p = cleanSong();
    p.lyrics.lines[0].section = QStringLiteral("Verse");
    p.lyrics.lines[1].words[0].confidence = 0.42;
    p.heard = {{QStringLiteral("the"), 4000, 4400, 0.97}, {QStringLiteral("kettle"), 4400, 4800, -1}};
    p.checked = {QStringLiteral("beat")};
    KaraokeProject back;
    QString error;
    QVERIFY2(projectFromJson(projectToJson(p), &back, &error), qPrintable(error));
    QCOMPARE(back.lyrics.lines[0].section, QStringLiteral("Verse"));
    QCOMPARE(back.lyrics.lines[1].words[0].confidence, 0.42);
    QCOMPARE(back.lyrics.lines[2].words[0].confidence, 0.9);
    QCOMPARE(back.heard.size(), 2);
    QCOMPARE(back.heard[0].probability, 0.97);
    QCOMPARE(back.heard[1].probability, -1.0);
    QCOMPARE(back.heard[1].endMs, qint64(4800));
    QCOMPARE(back.checked, QStringList{QStringLiteral("beat")});
    // Damaged parts are left out, the rest kept.
    QJsonObject root = QJsonDocument::fromJson(projectToJson(p)).object();
    root.insert(QStringLiteral("heard"), QJsonArray{QJsonArray{QStringLiteral("x"), 5000, 4000, 0.5},
                                                    QJsonArray{QString(), 1, 2, 0.5},
                                                    QJsonArray{QStringLiteral("ok"), 100, 200, 7.0},
                                                    QJsonArray{QStringLiteral("late"), 50, 60, 0.5}});
    QJsonArray lines = root.value(QStringLiteral("lines")).toArray();
    QJsonObject line = lines[0].toObject();
    QJsonArray ws = line.value(QStringLiteral("words")).toArray();
    QJsonObject w = ws[0].toObject();
    w.insert(QStringLiteral("confidence"), 3.5);
    ws[0] = w;
    line.insert(QStringLiteral("words"), ws);
    lines[0] = line;
    root.insert(QStringLiteral("lines"), lines);
    QVERIFY(projectFromJson(QJsonDocument(root).toJson(), &back, &error));
    QCOMPARE(back.heard.size(), 1);
    QCOMPARE(back.heard[0].text, QStringLiteral("ok"));
    QCOMPARE(back.heard[0].probability, -1.0);
    QCOMPARE(back.lyrics.lines[0].words[0].confidence, -1.0);
}

// The words the user gives are the song's words. What was heard (here with
// "Jack", a word that is not in the song, heard in the middle of a line, in
// place of a sung word, and after the last line) only times them: it is never
// added, never put in place of a word, and a word not heard is flagged for a
// look rather than replaced.
void TestReviewFlags::suppliedWordsAreNeverChangedByWhatWasHeard()
{
    const QString supplied = QStringLiteral("[Verse]\nthe kettle sings\na merry tune\n[Chorus]\nthe kettle sings\n"
                                            "a merry tune");
    const QList<LyricLine> given = linesFromText(supplied);
    QList<HeardWord> heard;
    qint64 at = 1000;
    const auto hear = [&](const QString& w, double p = 0.9) {
        heard.append(HeardWord{w, at, at + 300, p});
        at += 350;
    };
    for (const char* w : {"the", "Jack", "kettle", "sings"})
        hear(QString::fromLatin1(w));
    at += 1500;
    for (const char* w : {"a", "Jack", "tune"})  // "merry" heard as "Jack"
        hear(QString::fromLatin1(w), 0.4);
    at += 1500;
    for (const char* w : {"the", "kettle", "sings", "Jack", "Jack"})
        hear(QString::fromLatin1(w));
    at += 1500;
    for (const char* w : {"a", "merry", "tune", "Jack"})
        hear(QString::fromLatin1(w));

    QList<LyricLine> lines = given;
    const AlignmentReport report = alignLyrics(lines, heard);
    QCOMPARE(wordsOf(lines), wordsOf(given));  // the same words, in the same order, every repeat kept
    QVERIFY(report.matched > 0);
    const auto noJack = [](const QList<LyricLine>& ls) {
        for (const LyricLine& l : ls) {
            for (const TimedWord& w : l.words) {
                if (w.text.contains(QLatin1String("jack"), Qt::CaseInsensitive))
                    return false;
            }
        }
        return true;
    };
    QVERIFY(noJack(lines));
    // The word heard as something else is not sure: it is asked about, not
    // changed.
    QCOMPARE(lines[1].words[1].text, QStringLiteral("merry"));
    QVERIFY(lines[1].words[1].confidence < kNotSureConfidence);
    KaraokeProject p;
    p.lyrics.durationMs = 30000;
    p.lyrics.lines = lines;
    p.heard = heard;
    p.transcriptionModel = QStringLiteral("typed; timed by listening");
    updateAutomaticTiming(p);
    const QList<ReviewFlag> flags = reviewFlags(p);
    QVERIFY(std::any_of(flags.begin(), flags.end(),
                        [](const ReviewFlag& f) { return f.kind == FlagKind::NotSure && f.line == 1; }));
    QVERIFY(std::none_of(flags.begin(), flags.end(), [](const ReviewFlag& f) {
        return f.kind == FlagKind::Repeated;  // only for words the computer wrote
    }));

    // Timed again, saved, read back and made into what the player shows:
    // still only the words given.
    QVERIFY(retimeUnmarkedLines(p.lyrics.lines, p.heard, p.lyrics.durationMs) >= 0);
    QCOMPARE(wordsOf(p.lyrics.lines), wordsOf(given));
    KaraokeProject back;
    QString error;
    QVERIFY2(projectFromJson(projectToJson(p), &back, &error), qPrintable(error));
    QCOMPARE(wordsOf(back.lyrics.lines), wordsOf(given));
    QVERIFY(completeTimes(back.lyrics, &error));
    const lyrics::ModernLyrics shown = modernLyricsFor(back, {}, {});
    QStringList shownWords;
    for (const lyrics::Line& l : shown.lines) {
        for (const lyrics::Word& w : l.words)
            shownWords << w.text;
    }
    QVERIFY(!shownWords.join(QLatin1Char(' ')).contains(QLatin1String("Jack"), Qt::CaseInsensitive));
    QCOMPARE(shownWords.size(), 12);
    QVERIFY(noJack(back.lyrics.lines));
}


// Approximate typed words (such as words found online): a word whisper
// clearly heard as another is pointed out, with what it sounded like; the
// typed word is never changed, and once checked it is not asked about again.
void TestReviewFlags::typedWordsThatSoundedDifferentAreShown()
{
    KaraokeProject p = cleanSong();
    p.transcriptionModel = QStringLiteral("typed; timed by listening");
    for (const LyricLine& l : p.lyrics.lines) {
        for (const TimedWord& w : l.words)
            p.heard.append(HeardWord{w.text, w.startMs, w.endMs, 0.95});
    }
    QVERIFY(reviewFlags(p).isEmpty());  // heard as typed: nothing to check
    p.heard[6].text = QStringLiteral("barrow");  // line 1, "the": heard surely as another word
    QList<ReviewFlag> flags = reviewFlags(p);
    QCOMPARE(countOf(flags, FlagKind::NotSure), 1);
    const ReviewFlag flag = *std::find_if(flags.begin(), flags.end(),
                                          [](const ReviewFlag& f) { return f.kind == FlagKind::NotSure; });
    QCOMPARE(flag.line, 1);
    QCOMPARE(flag.word, 1);
    QVERIFY2(flag.text.contains(QStringLiteral("\"the\" sounded like \"barrow\"")), qPrintable(flag.text));
    QCOMPARE(p.lyrics.lines[1].text(), QStringLiteral("down the lane we go"));
    // Heard, but not surely: not worth asking about.
    p.heard[6].probability = kSoundedDifferentConfidence - 0.1;
    QVERIFY(!has(reviewFlags(p), FlagKind::NotSure, 1));
    p.heard[6].probability = 0.95;
    // Two words: the first is named, the other counted.
    p.heard[8].text = QStringLiteral("trundle,");
    flags = reviewFlags(p);
    const ReviewFlag two = *std::find_if(flags.begin(), flags.end(),
                                         [](const ReviewFlag& f) { return f.kind == FlagKind::NotSure; });
    QVERIFY2(two.text.contains(QStringLiteral("(and 1 more word sounded different)")), qPrintable(two.text));
    // Checked ("it is right"): kept, and not asked about again.
    QVERIFY(markChecked(p, two));
    QVERIFY(!has(reviewFlags(p), FlagKind::NotSure, 1));
    QCOMPARE(p.lyrics.lines[1].text(), QStringLiteral("down the lane we go"));
    // Words the computer wrote are its own hearing: not compared like this.
    KaraokeProject computer = cleanSong();
    computer.transcriptionModel = QStringLiteral("written by the computer (draft)");
    computer.heard = p.heard;
    QVERIFY(!has(reviewFlags(computer), FlagKind::NotSure));
}

void TestReviewFlags::wordsAreLinedUpWithTheFewestChanges()
{
    const QStringList a = words(QStringLiteral("the kettle sings a tune"));
    QCOMPARE(lineUpWords(a, a), (QList<int>{0, 1, 2, 3, 4}));
    // One changed and one added; one left out.
    QCOMPARE(lineUpWords(a, words(QStringLiteral("the kettle hums a tune loud"))), (QList<int>{0, 1, 2, 3, 4}));
    QCOMPARE(lineUpWords(a, words(QStringLiteral("the kettle a tune"))), (QList<int>{0, 1, -1, 2, 3}));
    QCOMPARE(lineUpWords(a, QStringList()), (QList<int>{-1, -1, -1, -1, -1}));
    QVERIFY(lineUpWords(QStringList(), a).isEmpty());
    // Too many to line up: nothing is paired (one -1 per word).
    const QStringList many(kMaxLineUpPairs / 5 + 1, QStringLiteral("tune"));
    QCOMPARE(lineUpWords(a, many), (QList<int>{-1, -1, -1, -1, -1}));
    const QStringList enough(kMaxLineUpPairs / 5, QStringLiteral("tune"));
    QCOMPARE(lineUpWords(a, enough).last(), int(enough.size()) - 1);
}

// Lines that overlap (a project changed by hand) with very many words heard:
// comparing is bounded, so the review stays quick.
void TestReviewFlags::comparingIsBoundedForTheWholeSong()
{
    KaraokeProject p;
    p.lyrics.durationMs = 600000;
    p.transcriptionModel = QStringLiteral("typed; timed by listening");
    for (int i = 0; i < 2000; ++i)
        p.lyrics.lines.append(timedLine(1000, words(QStringLiteral("the kettle sings a merry tune to me")), 70000));
    for (int i = 0; i < 40000; ++i)
        p.heard.append(HeardWord{QStringLiteral("barrow"), 1000 + i * 10, 1000 + i * 10 + 10, 0.95});
    QElapsedTimer clock;
    clock.start();
    const QList<ReviewFlag> flags = reviewFlags(p);
    QVERIFY2(clock.elapsed() < 5000, qPrintable(QString::number(clock.elapsed())));
    QVERIFY(!flags.isEmpty());
}

// Lines the computer wrote, checked against a second listening: words heard
// differently (or not at all) where it heard that line are marked not sure;
// the words are never changed, and lines checked by hand are left alone.
void TestReviewFlags::aSecondListeningPointsOutWordsToCheck()
{
    KaraokeProject p = cleanSong();
    p.transcriptionModel = QStringLiteral("written by the computer (draft)");
    QList<HeardWord> check;
    const auto hear = [&check](const LyricLine& line, const QStringList& said) {
        qint64 t = line.startMs;
        for (const QString& w : said) {
            check.append(HeardWord{w, t, t + 400, 0.9});
            t += 400;
        }
    };
    hear(p.lyrics.lines[0], words(QStringLiteral("the kettle sings a tune")));  // the same
    hear(p.lyrics.lines[1], words(QStringLiteral("down the lane go")));         // "we" not heard
    // (Line 2: nothing heard the second time, so nothing to go by.)
    p.lyrics.lines[2].manual = false;
    QList<LyricLine> lines = p.lyrics.lines;
    QCOMPARE(markWordsHeardDifferently(lines, check), 1);
    QCOMPARE(wordsOf(lines), wordsOf(p.lyrics.lines));
    QVERIFY(lines[1].words[3].confidence > 0);  // not sure, not "not heard"
    QVERIFY(lines[1].words[3].confidence < kNotSureConfidence);
    QCOMPARE(lines[0].words[1].confidence, 0.9);
    QCOMPARE(lines[2].words[1].confidence, 0.9);
    p.lyrics.lines = lines;
    const QList<ReviewFlag> flags = reviewFlags(p);
    QVERIFY(has(flags, FlagKind::NotSure, 1));
    QVERIFY(!has(flags, FlagKind::NotSure, 0));
    // A line checked by hand is never marked.
    p.lyrics.lines[1].manual = true;
    p.lyrics.lines[1].words[3].confidence = 0.9;
    QList<LyricLine> again = p.lyrics.lines;
    QCOMPARE(markWordsHeardDifferently(again, check), 0);
    QCOMPARE(again[1].words[3].confidence, 0.9);
}

QTEST_MAIN(TestReviewFlags)
#include "tst_reviewflags.moc"
