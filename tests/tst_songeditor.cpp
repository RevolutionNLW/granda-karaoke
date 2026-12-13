// The Song Maker's editor: changes made by hand to lines and words, the
// preview player (seek, loop), the timeline and the editor window (undo,
// autosave and recovery). Invented lyrics and synthetic audio only.
#include "GstMp3Startup.h"
#include "SongEditor.h"
#include "SongPreview.h"
#include "SongTimeline.h"
#include "TestMedia.h"
#include "maker/AudioConvert.h"
#include "maker/KaraokeProject.h"
#include "maker/LyricsAlignment.h"
#include "maker/LyricsEditing.h"
#include "maker/PlaybackLyrics.h"
#include "maker/PreviewAudio.h"
#include "maker/ReviewFlags.h"

#include <QCheckBox>
#include <QClipboard>
#include <QLineEdit>
#include <QMenu>
#include <QTimer>
#include <algorithm>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QLabel>
#include <QPushButton>
#include <QMouseEvent>
#include <QSpinBox>
#include <QSignalSpy>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QUndoStack>

using namespace maker;

namespace {

LyricLine timedLine(qint64 start, const QStringList& words, qint64 wordMs = 500)
{
    LyricLine l;
    qint64 t = start;
    for (const QString& w : words) {
        l.words.append(TimedWord{w, t, t + wordMs});
        t += wordMs;
    }
    l.startMs = start;
    l.endMs = t;
    return l;
}

// Three lines: 2.0-3.5, 5.0-6.0, 9.0-10.5 s in a 20 s song.
SongLyrics song()
{
    SongLyrics s;
    s.durationMs = 20000;
    s.lines = {timedLine(2000, {QStringLiteral("the"), QStringLiteral("kettle"), QStringLiteral("sings")}),
               timedLine(5000, {QStringLiteral("a"), QStringLiteral("tune")}),
               timedLine(9000, {QStringLiteral("down"), QStringLiteral("the"), QStringLiteral("lane")})};
    return s;
}

// Lines in order, not overlapping, words inside their lines and in order.
bool consistent(const SongLyrics& s)
{
    qint64 previous = 0;
    for (const LyricLine& l : s.lines) {
        if (l.startMs < 0)
            continue;
        if (l.startMs < previous || l.endMs <= l.startMs || l.endMs > s.durationMs)
            return false;
        qint64 floor = l.startMs;
        for (const TimedWord& w : l.words) {
            if (w.startMs < floor || w.endMs < w.startMs || w.endMs > l.endMs)
                return false;
            floor = w.startMs;
        }
        previous = l.endMs;
    }
    return true;
}

} // namespace

class TestSongEditor : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void linesMoveWithinTheirNeighbours();
    void lineEdgesAndWordsAreDragged();
    void linesAreSplitMergedDuplicatedAndPlaced();
    void wordsAreRetyped();
    void thePlayerSeeksAndRepeats();
    void timelineDragsAskForChanges();
    void changesAreUndoneAndRedone();
    void countInsSetByHandFollowTheirLine();
    void aCountInStaysWithItsOwnLineNotANeighbour();
    void tappingSetsTheTempo();
    void previewShowsBothKindsOfLyrics();
    void problemsAreVisitedAndChecked();
    void wordsOfPlacedLinesAreTimedInOneUndoableStep();
    void allTheWordsAreCopiedAsText();

private:
    QTemporaryDir m_media;
    QString m_mp3;
};

namespace {

KaraokeProject projectOf(const SongLyrics& lyrics)
{
    KaraokeProject p;
    p.lyrics = lyrics;
    p.timing = steadyGrid(120, 0, lyrics.durationMs, Meter{4, 4});
    p.timing.tempoManual = false;
    updateAutomaticTiming(p);
    return p;
}

void press(QWidget* w, QEvent::Type type, const QPointF& at, Qt::MouseButtons buttons, Qt::KeyboardModifiers mods = {})
{
    QMouseEvent event(type, at, w->mapToGlobal(at), type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                      buttons, mods);
    QApplication::sendEvent(w, &event);
}

void drag(QWidget* w, const QPointF& from, const QPointF& to, Qt::KeyboardModifiers mods = {})
{
    press(w, QEvent::MouseButtonPress, from, Qt::LeftButton, mods);
    press(w, QEvent::MouseMove, (from + to) / 2, Qt::LeftButton, mods);
    press(w, QEvent::MouseMove, to, Qt::LeftButton, mods);
    press(w, QEvent::MouseButtonRelease, to, Qt::NoButton, mods);
}

} // namespace

void TestSongEditor::initTestCase()
{
    gst_init(nullptr, nullptr);
    QVERIFY(gstmp3::serialiseDecoderStartup());  // as the program does
    // A tone, written as the Song Maker writes its MP3s (with a Xing header).
    const QString tone = m_media.filePath(QStringLiteral("tone-plain.mp3"));
    QVERIFY(testmedia::writeMp3(tone, 6000));
    m_mp3 = m_media.filePath(QStringLiteral("tone.mp3"));
    QString error;
    QVERIFY2(convertAudio(tone, m_mp3, AudioTarget::Mp3, &error), qPrintable(error));
}

void TestSongEditor::linesMoveWithinTheirNeighbours()
{
    SongLyrics s = song();
    QVERIFY(moveLine(s, 1, 5500));
    QCOMPARE(s.lines[1].startMs, qint64(5500));
    QCOMPARE(s.lines[1].words[1].startMs, qint64(6000));
    QVERIFY(s.lines[1].manual);
    QVERIFY(!s.lines[0].manual);
    // As far as the neighbours allow, no further.
    QVERIFY(moveLine(s, 1, 1000));
    QCOMPARE(s.lines[1].startMs, qint64(3500));
    QVERIFY(moveLine(s, 1, 20000));
    QCOMPARE(s.lines[1].endMs, qint64(9000));
    QVERIFY(consistent(s));
    // No room at all: unchanged.
    SongLyrics tight = song();
    tight.lines[1] = timedLine(3500, {QStringLiteral("a"), QStringLiteral("tune")}, 2750);
    const SongLyrics before = tight;
    QVERIFY(!moveLine(tight, 1, 9000) || tight.lines[1].startMs == before.lines[1].startMs);
    QVERIFY(!moveLine(s, 7, 100));
}

void TestSongEditor::lineEdgesAndWordsAreDragged()
{
    SongLyrics s = song();
    QVERIFY(setLineStart(s, 0, 1500));
    QCOMPARE(s.lines[0].startMs, qint64(1500));
    QCOMPARE(s.lines[0].words[0].startMs, qint64(1500));
    QCOMPARE(s.lines[0].words[1].startMs, qint64(2500));  // others keep their times
    // Squeezing: the start dragged past the second word pushes it along.
    QVERIFY(setLineStart(s, 0, 2900));
    QVERIFY(s.lines[0].words[1].startMs >= 2900 + kMinWordMs);
    QVERIFY(consistent(s));
    // Not before the line above, not shorter than the least a line lasts.
    QVERIFY(setLineStart(s, 1, 0));
    QCOMPARE(s.lines[1].startMs, s.lines[0].endMs);
    QVERIFY(setLineEnd(s, 1, 100));
    QCOMPARE(s.lines[1].endMs, s.lines[1].startMs + kMinLineMs);
    QVERIFY(setLineEnd(s, 1, 99999));
    QCOMPARE(s.lines[1].endMs, s.lines[2].startMs);
    QVERIFY(consistent(s));
    // A word boundary: the word before ends where the word starts.
    s = song();
    QVERIFY(setWordStart(s, 2, 1, 9800));
    QCOMPARE(s.lines[2].words[1].startMs, qint64(9800));
    QCOMPARE(s.lines[2].words[0].endMs, qint64(9800));
    QVERIFY(setWordStart(s, 2, 1, 9200));
    QCOMPARE(s.lines[2].words[0].endMs, qint64(9200));
    QVERIFY(setWordStart(s, 2, 2, 99999));  // not past the line's end
    QCOMPARE(s.lines[2].words[2].startMs, s.lines[2].endMs - kMinWordMs);
    QVERIFY(consistent(s));
    QVERIFY(!setWordStart(s, 2, 5, 9000));
    // Untimed lines cannot be dragged (they are placed).
    s.lines[1].startMs = s.lines[1].endMs = -1;
    QVERIFY(!setLineStart(s, 1, 5000));
}

void TestSongEditor::linesAreSplitMergedDuplicatedAndPlaced()
{
    SongLyrics s = song();
    QVERIFY(splitLine(s, 0, 1));
    QCOMPARE(s.lines.size(), 4);
    QCOMPARE(s.lines[0].text(), QStringLiteral("the"));
    QCOMPARE(s.lines[1].text(), QStringLiteral("kettle sings"));
    QCOMPARE(s.lines[0].endMs, qint64(2500));
    QCOMPARE(s.lines[1].startMs, qint64(2500));
    QCOMPARE(s.lines[1].endMs, qint64(3500));
    QVERIFY(consistent(s));
    QVERIFY(!splitLine(s, 0, 0));
    QVERIFY(!splitLine(s, 0, 1));  // one word: nothing to split
    // A half shorter than the least a line lasts is not made.
    SongLyrics quick = song();
    quick.lines[1] = timedLine(5000, {QStringLiteral("a"), QStringLiteral("tune")}, 120);
    const SongLyrics unsplit = quick;
    QVERIFY(!splitLine(quick, 1, 1));
    QCOMPARE(quick.lines.size(), unsplit.lines.size());
    QCOMPARE(quick.lines[1].text(), unsplit.lines[1].text());
    QCOMPARE(quick.lines[1].endMs, unsplit.lines[1].endMs);
    // A line already that short (from an old file) cannot be dragged into
    // nonsense: its edges are refused rather than clamped the wrong way.
    quick.lines[0] = timedLine(3000, {QStringLiteral("the"), QStringLiteral("kettle")}, 1000);
    quick.lines[1] = timedLine(5000, {QStringLiteral("a")}, 100);
    QVERIFY(!setLineStart(quick, 1, 4000));
    QCOMPARE(quick.lines[1].startMs, qint64(5000));
    quick.lines[2] = timedLine(5100, {QStringLiteral("down")}, 500);
    QVERIFY(!setLineEnd(quick, 1, 9000));
    QCOMPARE(quick.lines[1].endMs, qint64(5100));
    // Not into a named part (it would start earlier).
    s.lines[1].section = QStringLiteral("Chorus");
    QVERIFY(!mergeWithNext(s, 0));
    QCOMPARE(s.lines.size(), 4);
    s.lines[1].section.clear();
    QVERIFY(mergeWithNext(s, 0));
    QCOMPARE(s.lines.size(), 3);
    QCOMPARE(s.lines[0].text(), QStringLiteral("the kettle sings"));
    QCOMPARE(s.lines[0].startMs, qint64(2000));
    QCOMPARE(s.lines[0].endMs, qint64(3500));
    QCOMPARE(s.lines[0].words[1].startMs, qint64(2500));
    QVERIFY(!mergeWithNext(s, 2));
    // A copy waits to be placed; placing it finds room after the line above.
    const int copy = duplicateLine(s, 1);
    QCOMPARE(copy, 2);
    QCOMPARE(s.lines[2].text(), QStringLiteral("a tune"));
    QCOMPARE(s.lines[2].startMs, qint64(-1));
    QVERIFY(placeLine(s, 2, 7000));
    QCOMPARE(s.lines[2].startMs, qint64(7000));
    QVERIFY(s.lines[2].endMs <= s.lines[3].startMs);
    QVERIFY(consistent(s));
    QVERIFY(!placeLine(s, 2, 8990));  // no room before the next line
    QVERIFY(deleteLine(s, 2));
    QCOMPARE(s.lines.size(), 3);
    QCOMPARE(insertLine(s, 3, QStringLiteral("  and   home  ")), 3);
    QCOMPARE(s.lines[3].text(), QStringLiteral("and home"));
    QCOMPARE(insertLine(s, 0, QStringLiteral("   ")), -1);
    QCOMPARE(insertLine(s, 9, QStringLiteral("x")), -1);
    QVERIFY(placeLine(s, 3, 15000));
    QString error;
    QVERIFY2(completeTimes(s, &error), qPrintable(error));
}

void TestSongEditor::wordsAreRetyped()
{
    SongLyrics s = song();
    // The same number of words: times kept.
    QVERIFY(setLineText(s, 0, QStringLiteral("the kettle sang")));
    QCOMPARE(s.lines[0].words[2].text, QStringLiteral("sang"));
    QCOMPARE(s.lines[0].words[2].startMs, qint64(3000));
    // Another number: shared over the line again.
    QVERIFY(setLineText(s, 0, QStringLiteral("the old kettle sang")));
    QCOMPARE(s.lines[0].words.size(), 4);
    QCOMPARE(s.lines[0].startMs, qint64(2000));
    QCOMPARE(s.lines[0].endMs, qint64(3500));
    QVERIFY(consistent(s));
    QVERIFY(!setLineText(s, 0, QStringLiteral("  ")));
    QVERIFY(s.lines[0].manual);
}

void TestSongEditor::thePlayerSeeksAndRepeats()
{
    PreviewAudio audio(nullptr, QStringLiteral("fakesink"));
    QSignalSpy problems(&audio, &PreviewAudio::problem);
    QVERIFY(audio.load(m_mp3, kMp3LyricsOffsetMs, 0));
    QTRY_VERIFY_WITH_TIMEOUT(audio.durationMs() > 0, 5000);
    QVERIFY2(std::abs(audio.durationMs() - (6000 - kMp3LyricsOffsetMs)) < 150, qPrintable(QString::number(audio.durationMs())));
    // A seek is shown at once, and stays until the music is there.
    audio.seek(2000);
    QCOMPARE(audio.positionMs(), qint64(2000));
    QTest::qWait(200);
    QVERIFY(std::abs(audio.positionMs() - 2000) <= 30);
    audio.play();
    QTest::qWait(400);
    QVERIFY2(audio.positionMs() > 2150 && audio.positionMs() < 2800, qPrintable(QString::number(audio.positionMs())));
    // A tap while the music is still on its way somewhere else is not taken.
    audio.seek(3000);
    QCOMPARE(audio.positionNow(), qint64(-1));
    QTRY_VERIFY_WITH_TIMEOUT(audio.positionNow() >= 3000, 2000);
    // Repeating: it goes to the start of the part and never past its end.
    audio.setLoop(1000, 1500);
    QVERIFY(audio.positionMs() <= 1100);
    qint64 latest = 0;
    bool wrapped = false;
    qint64 previous = audio.positionMs();
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < 1400) {
        QTest::qWait(20);
        latest = std::max(latest, audio.positionMs());
        wrapped = wrapped || audio.positionMs() < previous - 200;
        previous = audio.positionMs();
    }
    QVERIFY2(latest <= 1500 + 60, qPrintable(QString::number(latest)));
    QVERIFY(wrapped);
    audio.clearLoop();
    audio.pause();
    QVERIFY(!audio.isPlaying());
    // At the end it stops there.
    audio.seek(audio.durationMs() - 200);
    audio.play();
    QTRY_VERIFY_WITH_TIMEOUT(!audio.isPlaying(), 3000);
    QVERIFY(audio.positionMs() <= audio.durationMs());
    // A part to repeat that starts past the end is not gone round forever:
    // the song ends.
    audio.setLoop(audio.durationMs() + 500, audio.durationMs() + 2000);
    audio.play();
    QTRY_VERIFY_WITH_TIMEOUT(!audio.isPlaying(), 3000);
    QVERIFY(!audio.looping());
    QVERIFY(audio.positionMs() <= audio.durationMs());
    QCOMPARE(problems.count(), 0);
    // Nothing loaded: nothing is kept of the last recording.
    audio.unload();
    QCOMPARE(audio.positionMs(), qint64(0));
    QCOMPARE(audio.durationMs(), qint64(0));
    QCOMPARE(audio.positionNow(), qint64(0));
}

void TestSongEditor::timelineDragsAskForChanges()
{
    KaraokeProject p = projectOf(song());
    SongTimeline timeline;
    timeline.resize(1000, timeline.sizeHint().height());
    timeline.setProject(&p);
    timeline.setMsPerPixel(10, 0);
    timeline.setViewStartMs(0);
    QCOMPARE(timeline.timeAt(timeline.xAt(4321)), qint64(4321));
    const double lines = timeline.laneRect(SongTimeline::Lane::Lines).center().y();
    const double words = timeline.laneRect(SongTimeline::Lane::Words).center().y();
    // The body of line 2 (5.0-6.0 s) dragged 50 px later: 0.5 s.
    QSignalSpy moved(&timeline, &SongTimeline::lineMoved);
    drag(&timeline, {timeline.xAt(5500), lines}, {timeline.xAt(5500) + 50, lines});
    QCOMPARE(moved.count(), 1);
    QCOMPARE(moved[0][0].toInt(), 1);
    QCOMPARE(moved[0][1].toLongLong(), qint64(5500));
    // Its end edge.
    QSignalSpy ended(&timeline, &SongTimeline::lineEndDragged);
    drag(&timeline, {timeline.xAt(6000) - 1, lines}, {timeline.xAt(6000) + 29, lines});
    QCOMPARE(ended.count(), 1);
    QCOMPARE(ended[0][1].toLongLong(), qint64(6300));
    // The start of "kettle" (2.5 s) in the words lane.
    QSignalSpy word(&timeline, &SongTimeline::wordStartDragged);
    drag(&timeline, {timeline.xAt(2500) + 2, words}, {timeline.xAt(2500) - 18, words});
    QCOMPARE(word.count(), 1);
    QCOMPARE(word[0][1].toInt(), 1);
    QCOMPARE(word[0][2].toLongLong(), qint64(2300));
    // A click goes there; a click on a line chooses it and goes to its start.
    QSignalSpy seek(&timeline, &SongTimeline::seekRequested);
    QSignalSpy chosen(&timeline, &SongTimeline::lineSelected);
    drag(&timeline, {timeline.xAt(7000), lines}, {timeline.xAt(7000), lines});
    QCOMPARE(seek.last()[0].toLongLong(), qint64(7000));
    drag(&timeline, {timeline.xAt(9500), lines}, {timeline.xAt(9500), lines});
    QCOMPARE(chosen.last()[0].toInt(), 2);
    QCOMPARE(seek.last()[0].toLongLong(), qint64(9000));
    // Shift-drag chooses a part to repeat.
    QSignalSpy loop(&timeline, &SongTimeline::loopChosen);
    const double wave = timeline.laneRect(SongTimeline::Lane::Wave).center().y();
    drag(&timeline, {timeline.xAt(3000), wave}, {timeline.xAt(4500), wave}, Qt::ShiftModifier);
    QCOMPARE(loop.count(), 1);
    QCOMPARE(loop[0][0].toLongLong(), qint64(3000));
    QCOMPARE(loop[0][1].toLongLong(), qint64(4500));
    // Zooming keeps the moment under the pointer.
    timeline.setMsPerPixel(20, 9000);
    QVERIFY(std::abs(timeline.timeAt(timeline.xAt(9000)) - 9000) <= 20);
    QVERIFY(qFuzzyCompare(timeline.msPerPixel(), 20.0));
    QImage picture(timeline.size(), QImage::Format_ARGB32);
    timeline.render(&picture);  // paints without trouble
}

void TestSongEditor::changesAreUndoneAndRedone()
{
    KaraokeProject p = projectOf(song());
    SongEditor editor;
    editor.open(&p, m_media.filePath(QStringLiteral("none.mp3")), {});
    QSignalSpy edited(&editor, &SongEditor::edited);
    const qint64 before = p.lyrics.lines[1].startMs;
    QVERIFY(editor.edit(QStringLiteral("Move"), [](KaraokeProject& x) { return moveLine(x.lyrics, 1, 5500); }));
    QCOMPARE(p.lyrics.lines[1].startMs, qint64(5500));
    QVERIFY(p.lyrics.lines[1].manual);
    QCOMPARE(edited.count(), 1);
    // Nothing changed, or not possible: nothing to undo.
    QVERIFY(!editor.edit(QStringLiteral("Nothing"), [](KaraokeProject&) { return true; }));
    QVERIFY(!editor.edit(QStringLiteral("Impossible"), [](KaraokeProject& x) { return moveLine(x.lyrics, 7, 1); }));
    QCOMPARE(editor.undoStack()->count(), 1);
    editor.undoStack()->undo();
    QCOMPARE(p.lyrics.lines[1].startMs, before);
    QVERIFY(!p.lyrics.lines[1].manual);
    editor.undoStack()->redo();
    QCOMPARE(p.lyrics.lines[1].startMs, qint64(5500));
    // Steps with the same merge id are undone together.
    for (int i = 0; i < 3; ++i)
        QVERIFY(editor.edit(QStringLiteral("Later"), [i](KaraokeProject& x) { return moveLine(x.lyrics, 0, 2100 + 100 * i); }, 77));
    QCOMPARE(editor.undoStack()->count(), 2);
    editor.undoStack()->undo();
    QCOMPARE(p.lyrics.lines[0].startMs, qint64(2000));
    // Line tools on the chosen line: split, then undo.
    editor.setCurrentLine(0);
    const int lines = int(p.lyrics.lines.size());
    QVERIFY(editor.edit(QStringLiteral("Split"), [](KaraokeProject& x) { return splitLine(x.lyrics, 0, 1); }));
    QCOMPARE(int(p.lyrics.lines.size()), lines + 1);
    editor.undoStack()->undo();
    QCOMPARE(int(p.lyrics.lines.size()), lines);
    editor.close();
    QVERIFY(!editor.isOpen());
    QCOMPARE(editor.undoStack()->count(), 0);
}

void TestSongEditor::countInsSetByHandFollowTheirLine()
{
    KaraokeProject p = projectOf(song());
    SongEditor editor;
    editor.open(&p, {}, {});
    // Six dots before line 3 (9.0 s), set by hand.
    editor.setCurrentLine(2);
    editor.countInDots()->setValue(6);
    int i = -1;
    for (int k = 0; k < p.countIns.size(); ++k)
        if (p.countIns[k].entranceMs == 9000)
            i = k;
    QVERIFY(i >= 0);
    QCOMPARE(p.countIns[i].dots, 6);
    QVERIFY(p.countIns[i].manual);
    // The line moves to 10.0 s: its count-in goes with it.
    QVERIFY(editor.edit(QStringLiteral("Move"), [](KaraokeProject& x) { return moveLine(x.lyrics, 2, 10000); }));
    bool followed = false;
    for (const CountIn& c : p.countIns)
        followed = followed || (c.manual && c.entranceMs == 10000 && c.dots == 6);
    QVERIFY(followed);
    // Switched off by hand: kept off (and not made again).
    editor.setCurrentLine(2);
    editor.countInChoice()->click();
    bool off = false;
    for (const CountIn& c : p.countIns)
        off = off || (c.entranceMs == 10000 && !c.enabled);
    QVERIFY(off);
    QVERIFY(countInsForPlayback(p).size() < p.countIns.size());
    // The line merged into the one before: its count-in goes too (none is
    // left leading into nothing, and a line put there later gets its own).
    QVERIFY(editor.edit(QStringLiteral("Merge"), [](KaraokeProject& x) { return mergeWithNext(x.lyrics, 1); }));
    for (const CountIn& c : p.countIns)
        QVERIFY2(std::llabs(c.entranceMs - 10000) > 600, qPrintable(QString::number(c.entranceMs)));
    editor.undoStack()->undo();
    off = false;
    for (const CountIn& c : p.countIns)
        off = off || (c.entranceMs == 10000 && !c.enabled && c.manual);
    QVERIFY(off);
}

// Two lines starting half a second apart (within a beat of each other): a
// count-in set by hand belongs to its own line only. It moves with that
// line, and goes when that line is deleted or merged away, even though the
// other line is still near.
void TestSongEditor::aCountInStaysWithItsOwnLineNotANeighbour()
{
    SongLyrics s;
    s.durationMs = 20000;
    s.lines = {timedLine(6000, {QStringLiteral("one")}, 400),
               timedLine(6500, {QStringLiteral("two"), QStringLiteral("three")}),
               timedLine(12000, {QStringLiteral("four")})};
    const auto manualAt = [](const KaraokeProject& x, qint64 ms) {
        return std::any_of(x.countIns.cbegin(), x.countIns.cend(),
                           [ms](const CountIn& c) { return c.manual && c.entranceMs == ms; });
    };
    const auto manualCount = [](const KaraokeProject& x) {
        return std::count_if(x.countIns.cbegin(), x.countIns.cend(), [](const CountIn& c) { return c.manual; });
    };
    const auto withCountInAt = [&](qint64 ms) {
        KaraokeProject p = projectOf(s);
        p.countIns.append(CountIn{ms, 4, true, true});
        updateAutomaticTiming(p);
        return p;
    };

    {   // The first line deleted: its count-in is not handed to the second.
        KaraokeProject p = withCountInAt(6000);
        SongEditor editor;
        editor.open(&p, {}, {});
        QVERIFY(manualAt(p, 6000));
        QVERIFY(editor.edit(QStringLiteral("Delete"), [](KaraokeProject& x) { return deleteLine(x.lyrics, 0); }));
        QCOMPARE(manualCount(p), 0);
        editor.undoStack()->undo();
        QVERIFY(manualAt(p, 6000));
    }
    {   // The second line merged into the first: its count-in goes with it.
        KaraokeProject p = withCountInAt(6500);
        SongEditor editor;
        editor.open(&p, {}, {});
        QVERIFY(manualAt(p, 6500));
        QVERIFY(editor.edit(QStringLiteral("Merge"), [](KaraokeProject& x) { return mergeWithNext(x.lyrics, 0); }));
        QCOMPARE(manualCount(p), 0);
    }
    {   // The first line's count-in stays when the second is deleted or merged.
        KaraokeProject p = withCountInAt(6000);
        SongEditor editor;
        editor.open(&p, {}, {});
        QVERIFY(editor.edit(QStringLiteral("Merge"), [](KaraokeProject& x) { return mergeWithNext(x.lyrics, 0); }));
        QVERIFY(manualAt(p, 6000));
        editor.undoStack()->undo();
        QVERIFY(editor.edit(QStringLiteral("Delete"), [](KaraokeProject& x) { return deleteLine(x.lyrics, 1); }));
        QVERIFY(manualAt(p, 6000));
    }
    {   // Both lines moved by different amounts in one change: the count-in
        // follows its own line, not whichever was moved last.
        KaraokeProject p = withCountInAt(6000);
        SongEditor editor;
        editor.open(&p, {}, {});
        QVERIFY(editor.edit(QStringLiteral("Move both"), [](KaraokeProject& x) {
            return moveLine(x.lyrics, 1, 8000) && moveLine(x.lyrics, 0, 5000);
        }));
        QCOMPARE(p.lyrics.lines[0].startMs, qint64(5000));
        QCOMPARE(p.lyrics.lines[1].startMs, qint64(8000));
        QVERIFY(manualAt(p, 5000));
        QCOMPARE(manualCount(p), 1);
    }
}

void TestSongEditor::tappingSetsTheTempo()
{
    KaraokeProject p = projectOf(song());
    p.timing = {};
    SongEditor editor;
    editor.open(&p, {}, {});
    QVERIFY(!p.timing.hasGrid());
    // Taps at 100 a minute from 1.2 s (wall clock as tapped).
    for (int k = 0; k < 8; ++k)
        editor.tapTempo(1200 + 600 * k + (k % 2 ? 8 : -8), 1000 + 600 * k);
    QVERIFY(p.timing.hasGrid());
    QVERIFY(p.timing.tempoManual);
    QVERIFY(std::abs(p.timing.averageBpm() - 100) < 1);
    QVERIFY(p.timing.isDownbeat(int(std::lround(p.timing.beatAt(1200)))));  // the first tap begins a bar
    QVERIFY(std::abs(p.timing.msAt(std::round(p.timing.beatAt(1200))) - 1200) <= 15);
    QCOMPARE(editor.undoStack()->count(), 1);  // one tapping, one step
    QVERIFY(!p.countIns.isEmpty());            // count-ins follow from the beat
    QVERIFY(std::abs(editor.tempoBox()->value() - 100) < 1);
    // A pause, then tapping again starts afresh (a new step).
    for (int k = 0; k < 6; ++k)
        editor.tapTempo(4000 + 500 * k, 10000 + 500 * k);
    QVERIFY(std::abs(p.timing.averageBpm() - 120) < 1);
    QCOMPARE(editor.undoStack()->count(), 2);
    // Tap Along moves the beats to the taps, the tempo stays.
    editor.tapAlong(4100, 20000);
    editor.tapAlong(4600, 20500);
    QVERIFY(std::abs(p.timing.averageBpm() - 120) < 1);
    QVERIFY(std::abs(p.timing.msAt(std::round(p.timing.beatAt(4600))) - 4600) <= 2);
    // A tempo typed in, and the time signature.
    editor.setTempo(90);
    QVERIFY(std::abs(p.timing.averageBpm() - 90) < 0.5);
    editor.setMeter(Meter{3, 4});
    QCOMPARE(p.timing.meter, (Meter{3, 4}));
    QVERIFY(p.timing.meterManual);
    editor.undoStack()->undo();
    QCOMPARE(p.timing.meter, (Meter{4, 4}));
}

void TestSongEditor::previewShowsBothKindsOfLyrics()
{
    KaraokeProject p = projectOf(song());
    SongPreview preview;
    preview.resize(480, 270);
    preview.setProject(p);
    const auto lit = [](const QImage& image) {
        int count = 0;
        for (int y = 0; y < image.height(); y += 2)
            for (int x = 0; x < image.width(); x += 2)
                count += qGray(image.pixel(x, y)) > 90;
        return count;
    };
    preview.setPosition(2600);  // "kettle" being sung
    const QImage modern = preview.grabbed();
    QVERIFY(lit(modern) > 50);
    preview.setMode(SongPreview::Mode::Cdg);
    const QImage cdg = preview.grabbed();
    QVERIFY(lit(cdg) > 50);
    QVERIFY(modern != cdg);
    // Untimed lines: it says what is needed instead.
    p.lyrics.lines[1].startMs = p.lyrics.lines[1].endMs = -1;
    for (TimedWord& w : p.lyrics.lines[1].words)
        w.startMs = w.endMs = -1;
    p.lyrics.lines[2].startMs = 1000;  // out of order: cannot be completed
    preview.setProject(p);
    QVERIFY(lit(preview.grabbed()) > 0);
}

void TestSongEditor::problemsAreVisitedAndChecked()
{
    KaraokeProject p = projectOf(song());
    p.timing.confidence = p.timing.meterConfidence = 0.9;
    p.lyrics.lines[1].words[1].confidence = 0.2;  // may be misheard
    p.voiceHeard = {{2000, 3500}, {5000, 6000}, {9000, 10500}, {13000, 16000}};  // singing with no words at 13 s
    // What was heard: every word 0.2 s later than it is now.
    for (const LyricLine& l : std::as_const(p.lyrics.lines)) {
        for (const TimedWord& w : l.words)
            p.heard.append(HeardWord{w.text, w.startMs + 200, w.endMs + 200, 0.9});
    }
    SongEditor editor;
    QTableWidget* table = editor.lineTable();
    table->setRowCount(int(p.lyrics.lines.size()));
    for (int row = 0; row < table->rowCount(); ++row) {
        table->setItem(row, 0, new QTableWidgetItem(QStringLiteral("time")));
        table->setItem(row, 1, new QTableWidgetItem(p.lyrics.lines[row].text()));
    }
    editor.open(&p, m_media.filePath(QStringLiteral("none.mp3")), {});
    QCOMPARE(editor.flags().size(), 2);
    QCOMPARE(editor.flags()[0].kind, FlagKind::NotSure);
    QCOMPARE(editor.flags()[1].kind, FlagKind::MissingWords);
    QCOMPARE(editor.checkLabel()->text(), QStringLiteral("2 things to check"));
    // The line to check is marked in the table.
    QVERIFY(table->item(1, 0)->background().style() != Qt::NoBrush);
    QVERIFY(table->item(1, 1)->toolTip().contains(QStringLiteral("misheard")));
    QCOMPARE(table->item(0, 0)->background().style(), Qt::NoBrush);

    // Next Check: to the line, a moment before the word, saying what to check.
    QSignalSpy messages(&editor, &SongEditor::message);
    QSignalSpy chosen(&editor, &SongEditor::lineChosen);
    editor.nextFlag();
    QCOMPARE(editor.currentFlag(), 0);
    QCOMPARE(editor.currentLine(), 1);
    QCOMPARE(chosen.count(), 1);
    QCOMPARE(editor.timeline()->position(), qint64(5500 - 1000));
    QVERIFY(messages.last().at(0).toString().contains(QStringLiteral("1 of 2")));
    QVERIFY(editor.looksRightButton()->isEnabled());
    editor.nextFlag();
    QCOMPARE(editor.currentFlag(), 1);
    QCOMPARE(editor.timeline()->position(), qint64(12000));
    editor.nextFlag();
    QCOMPARE(editor.currentFlag(), 0);  // round again
    // Choosing a line chooses its first thing to check.
    editor.setCurrentLine(0);
    QCOMPARE(editor.currentFlag(), -1);  // nothing to check on it
    QVERIFY(!editor.looksRightButton()->isEnabled());
    editor.setCurrentLine(1);
    QCOMPARE(editor.currentFlag(), 0);

    // It Is Right: the line counts as checked, the next one is chosen; undoable.
    QVERIFY(editor.looksRight());
    QVERIFY(p.lyrics.lines[1].manual);
    QCOMPARE(editor.flags().size(), 1);
    QCOMPARE(editor.currentFlag(), 0);
    QCOMPARE(editor.flags()[0].kind, FlagKind::MissingWords);
    QCOMPARE(table->item(1, 0)->background().style(), Qt::NoBrush);
    QVERIFY(editor.looksRight());
    QVERIFY(editor.flags().isEmpty());
    QCOMPARE(p.checked.size(), 1);
    QCOMPARE(editor.checkLabel()->text(), QStringLiteral("Nothing to check"));
    QVERIFY(!editor.looksRightButton()->isEnabled());
    QVERIFY(!editor.nextCheckButton()->isEnabled());
    QVERIFY(!editor.looksRight());
    editor.undoStack()->undo();
    editor.undoStack()->undo();
    QCOMPARE(editor.flags().size(), 2);
    QVERIFY(!p.lyrics.lines[1].manual);
    QVERIFY(p.checked.isEmpty());

    // Time the Words Again: from what was heard, lines set by hand kept.
    QVERIFY(editor.edit(QStringLiteral("Move"), [](KaraokeProject& x) { return moveLine(x.lyrics, 2, 9500); }));
    QVERIFY(editor.timeWordsAgain());
    QCOMPARE(p.lyrics.lines[0].startMs, qint64(2200));
    QCOMPARE(p.lyrics.lines[1].startMs, qint64(5200));
    QCOMPARE(p.lyrics.lines[2].startMs, qint64(9500));
    QVERIFY(consistent(p.lyrics));
    QVERIFY(!editor.timeWordsAgain());  // nothing more to change
    editor.undoStack()->undo();
    QCOMPARE(p.lyrics.lines[0].startMs, qint64(2000));
    // A song made before what was heard was kept: explained, nothing done.
    const QList<HeardWord> heard = p.heard;
    QVERIFY(editor.edit(QStringLiteral("Forget"), [](KaraokeProject& x) {
        x.heard.clear();
        return true;
    }));
    QVERIFY(!editor.timeWordsAgain());
    QVERIFY(messages.last().at(1).toBool());

    // Parts named by hand show in the song's sections, and are undone.
    QVERIFY(editor.nameSection(0, QStringLiteral("Verse")));
    QVERIFY(std::any_of(p.sections.begin(), p.sections.end(),
                        [](const SongSection& s) { return s.label == QLatin1String("Verse") && s.startMs == 2000; }));
    QVERIFY(table->item(0, 1)->toolTip().contains(QStringLiteral("Verse")));
    editor.undoStack()->undo();
    QVERIFY(std::none_of(p.sections.begin(), p.sections.end(),
                         [](const SongSection& s) { return s.label == QLatin1String("Verse"); }));
    editor.close();
    QVERIFY(editor.flags().isEmpty());
}

// Again > Time the Words of ...: the editor asks for the lines, the window
// listens; what was heard is one step, undone and redone as one. The start
// placed by hand stays, and so does everything else.
void TestSongEditor::wordsOfPlacedLinesAreTimedInOneUndoableStep()
{
    SongLyrics lyrics = song();
    lyrics.lines[1].startMs = lyrics.lines[1].endMs = -1;
    for (TimedWord& w : lyrics.lines[1].words) {
        w.startMs = w.endMs = -1;
        w.confidence = -1;
    }
    KaraokeProject p = projectOf(lyrics);
    SongEditor editor;
    editor.open(&p, m_media.filePath(QStringLiteral("none.mp3")), {});
    QSignalSpy asked(&editor, &SongEditor::timeWordsRequested);
    QVERIFY(!editor.timeWordsOfPlacedLines());  // nothing placed by hand yet
    QVERIFY(editor.edit(QStringLiteral("Place"), [](KaraokeProject& x) { return placeLine(x.lyrics, 1, 5000); }));
    QVERIFY(wordsNeedTiming(p.lyrics.lines[1]));
    QVERIFY(editor.timeWordsOfPlacedLines());
    QCOMPARE(asked.count(), 1);
    QCOMPARE(asked.last().at(0).value<QList<int>>(), QList<int>{1});
    editor.setCurrentLine(2);
    QVERIFY(editor.timeWordsOfChosenLines());
    QCOMPARE(asked.last().at(0).value<QList<int>>(), QList<int>{2});
    // While listening, no second request.
    editor.setTimingWords(true);
    QVERIFY(!editor.timeWordsOfPlacedLines());
    QCOMPARE(asked.count(), 2);
    editor.setTimingWords(false);

    const KaraokeProject placed = p;
    const int steps = editor.undoStack()->count();
    const WordTimingPlan plan = wordTimingParts(p.lyrics, {1});
    QList<QList<HeardWord>> byPart(plan.parts.size());
    for (QList<HeardWord>& part : byPart)
        part = {HeardWord{QStringLiteral("a"), 5100, 5300, 0.9}, HeardWord{QStringLiteral("Jack"), 5300, 5500, 0.9},
                HeardWord{QStringLiteral("tune"), 6100, 6900, 0.9}};
    WordTimingReport report;
    QVERIFY(editor.applyWordTiming(plan, byPart, &report));
    QCOMPARE(report.timed, QList<int>{1});
    QCOMPARE(editor.undoStack()->count(), steps + 1);
    QCOMPARE(p.lyrics.lines[1].startMs, qint64(5000));
    QCOMPARE(p.lyrics.lines[1].words[1].startMs, qint64(6100));
    QCOMPARE(wordsOf(p.lyrics.lines), wordsOf(placed.lyrics.lines));
    QCOMPARE(p.lyrics.lines[0].startMs, placed.lyrics.lines[0].startMs);
    QCOMPARE(p.lyrics.lines[2].words[2].startMs, placed.lyrics.lines[2].words[2].startMs);
    const QByteArray timed = projectToJson(p);
    editor.undoStack()->undo();
    QCOMPARE(projectToJson(p), projectToJson(placed));
    QVERIFY(wordsNeedTiming(p.lyrics.lines[1]));
    editor.undoStack()->redo();
    QCOMPARE(projectToJson(p), timed);
    QVERIFY(p.lyrics.lines[1].wordsTimedByListening);
    // Nothing heard: nothing changes, nothing to undo.
    QVERIFY(!editor.applyWordTiming(plan, QList<QList<HeardWord>>(plan.parts.size()), &report));
    QCOMPARE(report.notHeard, QList<int>{1});
    QCOMPARE(editor.undoStack()->count(), steps + 1);
}

void TestSongEditor::allTheWordsAreCopiedAsText()
{
    SongLyrics s = song();
    QVERIFY(setLineSection(s, 0, QStringLiteral("Verse 1")));
    QVERIFY(setLineSection(s, 2, QStringLiteral("Chorus")));
    KaraokeProject p = projectOf(s);
    const KaraokeProject before = p;
    SongEditor editor;
    editor.open(&p, {}, {});
    editor.show();
    QVERIFY(QTest::qWaitForWindowExposed(&editor));
    QSignalSpy messages(&editor, &SongEditor::message);
    QClipboard* clipboard = QApplication::clipboard();
    const QString all = QStringLiteral("[Verse 1]\nthe kettle sings\na tune\n\n[Chorus]\ndown the lane\n");

    // Cmd-C (Ctrl-C) on the lines: the words alone, no times, no markup.
    // (The Song Maker window fills the rows: the time, then the words.)
    QTableWidget* table = editor.lineTable();
    table->setRowCount(int(p.lyrics.lines.size()));
    for (int i = 0; i < p.lyrics.lines.size(); ++i) {
        table->setItem(i, 0, new QTableWidgetItem(QString::number(p.lyrics.lines[i].startMs)));
        table->setItem(i, 1, new QTableWidgetItem(p.lyrics.lines[i].text()));
    }
    table->setFocus();
    QVERIFY(QTest::qWaitForWindowActive(&editor));
    table->selectRow(1);
    clipboard->setText(QStringLiteral("something else"));
    QTest::keySequence(table, QKeySequence::Copy);
    QCOMPARE(clipboard->text(), all);
    QCOMPARE(messages.count(), 1);
    // Nothing of the song has changed, and nothing waits to be undone.
    QCOMPARE(editor.undoStack()->count(), 0);
    QCOMPARE(p.lyrics.lines.size(), before.lyrics.lines.size());
    for (int i = 0; i < p.lyrics.lines.size(); ++i) {
        QCOMPARE(p.lyrics.lines[i].startMs, before.lyrics.lines[i].startMs);
        QCOMPARE(p.lyrics.lines[i].text(), before.lyrics.lines[i].text());
    }
    // Pasted back as a new song's words, it reads as the same lines and parts.
    const QList<LyricLine> back = linesFromText(clipboard->text());
    QCOMPARE(wordsOf(back), wordsOf(p.lyrics.lines));
    for (int i = 0; i < back.size(); ++i)
        QCOMPARE(back[i].section, p.lyrics.lines[i].section);

    // While a line's words are being typed, Copy is the text field's own.
    table->editItem(table->item(1, 1));
    QLineEdit* field = table->findChild<QLineEdit*>();
    QVERIFY(field && field->isVisible());
    field->setFocus();
    field->selectAll();
    QTest::keySequence(field, QKeySequence::Copy);
    QCOMPARE(clipboard->text(), QStringLiteral("a tune"));
    QCOMPARE(messages.count(), 1);
    QTest::keyClick(field, Qt::Key_Escape);

    // Right-click on the lines offers the same.
    clipboard->clear();
    bool offered = false;
    QTimer::singleShot(0, this, [&offered] {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (!menu)
            return;
        for (QAction* a : menu->actions()) {
            if (a->text() == QStringLiteral("Copy All the Words as Text") && a->isEnabled()) {
                offered = true;
                a->trigger();
            }
        }
        menu->close();
    });
    emit table->customContextMenuRequested(QPoint(4, 4));
    QVERIFY(offered);
    QCOMPARE(clipboard->text(), all);
    QCOMPARE(editor.undoStack()->count(), 0);
    editor.close();
}

QTEST_MAIN(TestSongEditor)
#include "tst_songeditor.moc"
