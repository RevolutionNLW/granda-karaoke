// The Karaoke Song Maker window, driven as the owner would, with a stand-in
// engine (fks-fake-engine). Synthetic audio and invented words only.
#include "GstMp3Startup.h"
#include "BusTestPlayer.h"
#include "MainWindow.h"
#include "SettingsDialog.h"
#include "RefineTimingDialog.h"
#include "SongEditor.h"
#include "SongMakerDialog.h"
#include "SongSharing.h"
#include "platform/SongsSecretStore.h"
#include <QComboBox>
#include <QPointer>
#include "SongSettings.h"
#include "SongPair.h"
#include "TestMedia.h"
#include "KaraokePlayer.h"
#include "maker/IntroAudio.h"
#include "maker/KaraokeProject.h"
#include "maker/KaraokeExport.h"
#include "maker/KeptMusic.h"
#include "maker/LyricsAlignment.h"
#include "maker/LyricsEditing.h"
#include "maker/PlaybackLyrics.h"
#include "lyrics/FksIntro.h"
#include "lyrics/ModernLyrics.h"
#include "maker/SongSaver.h"
#include "SongPreview.h"
#include "SongTimeline.h"
#include "ui/Theme.h"

#include <QApplication>
#include "library/Id3Reader.h"
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMap>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QCheckBox>
#include <QPushButton>
#include <QRadioButton>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QScopeGuard>
#include <QScrollArea>
#include <QScrollBar>
#include <QDirIterator>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QTest>
#include <QUndoStack>

// Saving may first make the MP3 with the FKS opening (in the background):
// it is saved once that is ready.
#define CLICK_SAVE(dialog)                                                              \
    do {                                                                                \
        QTest::mouseClick((dialog)->saveButton(), Qt::LeftButton);                      \
        QTRY_VERIFY_WITH_TIMEOUT(!(dialog)->makingOpening(), 60000);                    \
    } while (false)

using namespace maker;

namespace {

bool touch(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write("x") == 1;
}

void installFakeEngine(const QString& dataFolder)
{
    const QString folder = QDir(dataFolder).filePath(QStringLiteral("maker-engine"));
    QDir().mkpath(folder);
    touch(QDir(folder).filePath(QStringLiteral("fks_separate.py")));
    touch(QDir(folder).filePath(QStringLiteral("model.bin")));
    touch(QDir(folder).filePath(QStringLiteral("vad.bin")));
    QFile json(QDir(folder).filePath(QStringLiteral("engine.json")));
    if (!json.open(QIODevice::WriteOnly))
        qFatal("cannot write engine.json");
    json.write(QStringLiteral(R"({"format":1,"python":"%1","separateScript":"fks_separate.py",
        "whisperCli":"%1","whisperModel":"model.bin","vadModel":"vad.bin"})")
                   .arg(QStringLiteral(FKS_FAKE_ENGINE)).toUtf8());
}

// The fake engine with its word timer too (Refine Timing Automatically).
void installFakeAligner(const QString& dataFolder)
{
    const QString folder = QDir(dataFolder).filePath(QStringLiteral("maker-engine"));
    touch(QDir(folder).filePath(QStringLiteral("fks_align.py")));
    QFile json(QDir(folder).filePath(QStringLiteral("engine.json")));
    if (!json.open(QIODevice::WriteOnly))
        qFatal("cannot write engine.json");
    json.write(QStringLiteral(R"({"format":1,"python":"%1","separateScript":"fks_separate.py",
        "whisperCli":"%1","whisperModel":"model.bin","vadModel":"vad.bin","alignScript":"fks_align.py"})")
                   .arg(QStringLiteral(FKS_FAKE_ENGINE)).toUtf8());
}

// Every time in the lyrics (lines and words): what making the music another
// way must leave as it is.
QList<qint64> timesOf(const QList<LyricLine>& lines)
{
    QList<qint64> times;
    for (const LyricLine& line : lines) {
        times << line.startMs << line.endMs << (line.manual ? 1 : 0);
        for (const TimedWord& word : line.words)
            times << word.startMs << word.endMs;
    }
    return times;
}

// The fake engine with the RoFormer weights; ways: engine.json "musicWays"
// (empty: an engine set up before it was written).
void installFakeRoformerEngine(const QString& dataFolder, const QByteArray& ways)
{
    installFakeEngine(dataFolder);
    const QString folder = QDir(dataFolder).filePath(QStringLiteral("maker-engine"));
    touch(QDir(folder).filePath(QStringLiteral("roformer.ckpt")));
    QFile json(QDir(folder).filePath(QStringLiteral("engine.json")));
    if (!json.open(QIODevice::ReadOnly))
        qFatal("cannot read engine.json");
    QByteArray text = json.readAll();
    json.close();
    text.replace("\"vadModel\"", "\"roformerModel\":\"roformer.ckpt\","
                                   + (ways.isEmpty() ? QByteArray() : "\"musicWays\":" + ways + ",")
                                   + "\"vadModel\"");
    if (!json.open(QIODevice::WriteOnly | QIODevice::Truncate))
        qFatal("cannot write engine.json");
    json.write(text);
}

QByteArray readAll(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

} // namespace

class TestSongMakerDialog : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void init();
    void cleanup();
    void withoutTheEngineNothingCanBeMade();
    void aTypedSongIsMadeReviewedAndSaved();
    void theOriginalKeyGoesWithANewSong();
    void theOpeningCanBeTurnedOffAndOnAgain();
    void wordsWrittenByListening();
    void aLineNotHeardIsTimedByHand();
    void linesCanBeNudged();
    void playItUsesTheMainPlayer();
    void saveTakesOverAnOpeningMadeToPlayIt();
    void playItIsPausedAndStoppedFromTheSongMaker();
    void savingWaitsForTheBeatBeingFound();
    void aSavedSongCanBeChanged();
    void severalSongsAreExported();
    void exportsGoToOneRememberedFolder();
    void songDetailsAreEditedAfterSaving();
    void cancellingKeepsNothing();
    void aProblemIsExplained();
    void closingWhileMakingAsksThenStops();
    void anUnfinishedSongIsKeptAndFinishedLater();
    void wordsHeardThatCouldNotBeReadAreUsedLater();
    void workThatCannotBeRemovedAtOnceIsNeverListed();
    void unfinishedWorkCanBeDeleted();
    void changesToASavedSongAreNotLostByClosing();
    void unsavedChangesComeBackAfterACrash();
    void keptMusicSurvivesSwitchingSavingAndACrash();
    void theEditorFitsALaptopScreen();
    void openedFromSettingsOnlyWhereSongsAreMade();
    void theMusicCanBeMadeAgainTheOtherWay();
    void theCleanestMusicIsMadeWhenTheEngineCan();
    void olderRecordingsIsChosenFirstOrAfter();
    void aSongGoesAllTheWayFromMakingToPlaying();
    void theWordsGivenAreTheFirstChoice();
    void aWordHeardButNotGivenNeverReachesTheSong();
    void singingMissedIsListenedToAgain();
    void whenListeningAgainFailsTheLinesWaitForTheUser();
    void wordsOfAPlacedLineAreTimedKeptAndExported();
    void leavingWhileTimingWordsAsksAndStops();
    void whatTheUserDoesWhileListeningIsKept();
    void typedWordsAreTimedToTheSinging();
    void timingIsRefinedOnlyAsChosenAndUndone();
    void refiningNeedsTheWordTimer();
    void refiningCanBeLeftAndFailsPlainly();
    void theRefinePreviewOffersOnlyWhatCanChange();

private:
    void makeSong(const QString& title, const QString& words);
    QString m_song;
    QTemporaryDir m_media;
    std::unique_ptr<QTemporaryDir> m_data;
    std::unique_ptr<SongMakerDialog> m_dialog;
    // As in the program: Song Sharing is there (not set up), so Finish &
    // Push and Push to Frankie's Laptop are shown.
    std::unique_ptr<SongSharing> m_sharing;
    SongMakerDialog::Context m_context;
    QStringList m_previews;
    QStringList m_released;
    QStringList m_questions;
    QMessageBox::StandardButton m_answer = QMessageBox::Yes;
    // Refine Timing Automatically: what was shown, and the answer.
    QList<RefinedLine> m_refineShown;
    std::function<void(RefineTimingDialog&)> m_refineTicks;
    bool m_refineAnswer = true;
    int m_refineShownCount = 0;
};

void TestSongMakerDialog::initTestCase()
{
    gst_init(nullptr, nullptr);
    QVERIFY(gstmp3::serialiseDecoderStartup());  // as the program does
    m_song = m_media.filePath(QStringLiteral("Test Band - 01 - A Little Tune.mp3"));
    QVERIFY(testmedia::writeMp3(m_song, 5000));
}

void TestSongMakerDialog::init()
{
    qputenv("FKS_FAKE_ENGINE", "ok");
    qunsetenv("FKS_FAKE_PART_WORDS");
    m_data = std::make_unique<QTemporaryDir>();
    installFakeEngine(m_data->path());
    m_previews.clear();
    m_released.clear();
    m_answer = QMessageBox::Yes;
    SongMakerDialog::Context context;
    context.dataFolder = m_data->path();
    SongSharing::Setup sharing;
    sharing.dataFolder = m_data->path();
    sharing.secrets = std::make_shared<MemorySongsSecretStore>();
    m_sharing = std::make_unique<SongSharing>(sharing);
    context.sharing = m_sharing.get();
    context.preview = [this](const QString& mp3) {
        m_previews << mp3;
        return resolveSongPair(mp3).pair.isValid();
    };
    context.releasePreview = [this](const QString& mp3) { m_released << mp3; };
    context.ask = [this](const QString& text, QMessageBox::StandardButtons) {
        m_questions << text;
        return m_answer;
    };
    context.reviewRefinement = [this](RefineTimingDialog& dialog) {
        ++m_refineShownCount;
        m_refineShown = dialog.proposal();
        if (m_refineTicks)
            m_refineTicks(dialog);
        return m_refineAnswer;
    };
    m_refineShown.clear();
    m_refineTicks = {};
    m_refineAnswer = true;
    m_refineShownCount = 0;
    qunsetenv("FKS_FAKE_ALIGN");
    qunsetenv("FKS_FAKE_ALIGN_SHIFT");
    m_questions.clear();
    m_answer = QMessageBox::Yes;
    m_context = context;
    m_dialog = std::make_unique<SongMakerDialog>(context);
    m_dialog->show();
}

void TestSongMakerDialog::cleanup()
{
    m_dialog.reset();
    m_data.reset();
}

void TestSongMakerDialog::makeSong(const QString& title, const QString& words)
{
    QTest::mouseClick(m_dialog->newSongButton(), Qt::LeftButton);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::New);
    m_dialog->setMusicFile(m_song);
    m_dialog->titleEdit()->setText(title);
    if (words.isEmpty())
        m_dialog->listenChoice()->setChecked(true);
    else
        m_dialog->lyricsEdit()->setPlainText(words);
    QTest::mouseClick(m_dialog->startButton(), Qt::LeftButton);
}

void TestSongMakerDialog::withoutTheEngineNothingCanBeMade()
{
    QDir(QDir(m_data->path()).filePath(QStringLiteral("maker-engine"))).removeRecursively();
    m_dialog->refreshSongs();
    QVERIFY(!m_dialog->newSongButton()->isEnabled());
}

void TestSongMakerDialog::aTypedSongIsMadeReviewedAndSaved()
{
    const QByteArray original = readAll(m_song);
    makeSong(QStringLiteral("A Little Tune"), QStringLiteral("a little tune"));
    QCOMPARE(m_dialog->titleEdit()->text(), QStringLiteral("A Little Tune"));
    QCOMPARE(m_dialog->artistEdit()->text(), QStringLiteral("Test Band"));  // guessed from the file name
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    QCOMPARE(m_dialog->lineTable()->rowCount(), 1);
    QCOMPARE(m_dialog->lineTable()->item(0, 0)->text(), QStringLiteral("0:01.0"));
    QCOMPARE(m_dialog->lineTable()->item(0, 1)->text(), QStringLiteral("a little tune"));
    CLICK_SAVE(m_dialog);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Songs);
    QCOMPARE(m_dialog->songList()->count(), 1);
    QCOMPARE(m_dialog->songList()->item(0)->text(), QStringLiteral("Test Band – A Little Tune"));
    const QDir songs(QDir(m_dialog->songsFolder()).filePath(QStringLiteral("Test Band - A Little Tune")));
    QVERIFY(songs.exists(QStringLiteral("Test Band - A Little Tune.mp3")));
    QVERIFY(songs.exists(QStringLiteral("Test Band - A Little Tune.cdg")));
    QVERIFY(songs.exists(QStringLiteral("Test Band - A Little Tune.fksproj")));
    QVERIFY(resolveSongPair(songs.filePath(QStringLiteral("Test Band - A Little Tune.mp3"))).pair.isValid());
    QCOMPARE(savedSongProjects(m_dialog->songsFolder()).size(), 1);
    QTRY_VERIFY_WITH_TIMEOUT(QDir(m_dialog->workFolder()).entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty(), 5000);
    KaraokeProject project;
    QVERIFY(loadProject(songs.filePath(QStringLiteral("Test Band - A Little Tune.fksproj")), &project, nullptr));
    QCOMPARE(project.sourcePath, m_song);
    QCOMPARE(project.sourceSha256.size(), 32);
    QCOMPARE(readAll(m_song), original);
}

void TestSongMakerDialog::theOriginalKeyGoesWithANewSong()
{
    // Not set unless chosen; every key, major then minor, with its usual
    // spelling (and the other name of a black note).
    QTest::mouseClick(m_dialog->newSongButton(), Qt::LeftButton);
    QComboBox* keys = m_dialog->newKeyBox();
    QCOMPARE(keys->currentData().toInt(), -1);
    QCOMPARE(keys->currentText(), QStringLiteral("Not set"));
    QStringList labels;
    for (int i = 0; i < keys->count(); ++i) {
        if (keys->itemData(i).isValid())
            labels << keys->itemText(i);
    }
    QCOMPARE(labels.size(), 25);
    QCOMPARE(labels.mid(1, 12), (QStringList{"C major", "Db major (C#)", "D major", "Eb major (D#)", "E major",
                                             "F major", "F# major (Gb)", "G major", "Ab major (G#)", "A major",
                                             "Bb major (A#)", "B major"}));
    QCOMPARE(labels.mid(13), (QStringList{"C minor", "C# minor (Db)", "D minor", "Eb minor (D#)", "E minor",
                                          "F minor", "F# minor (Gb)", "G minor", "G# minor (Ab)", "A minor",
                                          "Bb minor (A#)", "B minor"}));
    keys->setCurrentIndex(keys->findData(18));  // F# minor
    m_dialog->setMusicFile(m_song);
    m_dialog->titleEdit()->setText(QStringLiteral("Keyed"));
    m_dialog->lyricsEdit()->setPlainText(QStringLiteral("a little tune"));
    QTest::mouseClick(m_dialog->startButton(), Qt::LeftButton);
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    CLICK_SAVE(m_dialog);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Songs);
    const QDir folder(QDir(m_dialog->songsFolder()).filePath(QStringLiteral("Test Band - Keyed")));
    KaraokeProject project;
    QVERIFY(loadProject(folder.filePath(QStringLiteral("Test Band - Keyed.fksproj")), &project, nullptr));
    QCOMPARE(project.originalKey, 18);
    QCOMPARE(parseId3v2(readAll(folder.filePath(QStringLiteral("Test Band - Keyed.mp3")))).initialKey,
             QStringLiteral("F#m"));
    // The next new song starts without one.
    QTest::mouseClick(m_dialog->newSongButton(), Qt::LeftButton);
    QCOMPARE(m_dialog->newKeyBox()->currentData().toInt(), -1);
}

void TestSongMakerDialog::theOpeningCanBeTurnedOffAndOnAgain()
{
    // New songs have the FKS opening; the editor keeps the music's own times.
    makeSong(QStringLiteral("Opening"), QStringLiteral("a little tune"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    QVERIFY(m_dialog->openingChoice()->isChecked());
    CLICK_SAVE(m_dialog);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Songs);
    const QDir folder(QDir(m_dialog->songsFolder()).filePath(QStringLiteral("Test Band - Opening")));
    const QString projectPath = folder.filePath(QStringLiteral("Test Band - Opening.fksproj"));
    const QString mp3 = folder.filePath(QStringLiteral("Test Band - Opening.mp3"));
    QVERIFY(folder.exists(QStringLiteral("Test Band - Opening.instrumental.mp3")));
    lyrics::ModernLyrics modern;
    QString why;
    QVERIFY2(lyrics::loadFor(mp3, &modern, &why), qPrintable(why));
    QCOMPARE(modern.introMs, lyrics::kFksIntroMs);
    QVERIFY(QDir(m_dialog->workFolder()).entryList({QStringLiteral("opening-*")}, QDir::Files).isEmpty());

    // Opened again, Play It plays the saved song's own MP3 with the opening
    // at once (it has today's opening, made from this music).
    QVERIFY(m_dialog->editSong(projectPath));
    QTest::mouseClick(m_dialog->previewButton(), Qt::LeftButton);
    QVERIFY(!m_dialog->makingOpening());
    QCOMPARE(m_previews.size(), 1);
    QCOMPARE(maker::musicSha256(m_previews.last()), maker::musicSha256(mp3));
    QVERIFY2(lyrics::loadFor(m_previews.last(), &modern, &why), qPrintable(why));
    QCOMPARE(modern.introMs, lyrics::kFksIntroMs);

    // Turned off (one undoable step), undone, then off and saved.
    QVERIFY(m_dialog->editSong(projectPath));
    QVERIFY(m_dialog->openingChoice()->isChecked());
    QCOMPARE(m_dialog->lineTable()->item(0, 0)->text(), QStringLiteral("0:01.0"));
    m_dialog->openingChoice()->click();
    QVERIFY(!m_dialog->project().fksIntro);
    m_dialog->editor()->undoStack()->undo();
    QVERIFY(m_dialog->project().fksIntro);
    QVERIFY(m_dialog->openingChoice()->isChecked());
    m_dialog->openingChoice()->click();
    CLICK_SAVE(m_dialog);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Songs);
    QVERIFY(!folder.exists(QStringLiteral("Test Band - Opening.instrumental.mp3")));
    QVERIFY2(lyrics::loadFor(mp3, &modern, &why), qPrintable(why));
    QCOMPARE(modern.introMs, qint64(0));

    // On again: made in the background, then saved by itself.
    QVERIFY(m_dialog->editSong(projectPath));
    m_dialog->openingChoice()->click();
    QTest::mouseClick(m_dialog->saveButton(), Qt::LeftButton);
    QVERIFY(m_dialog->makingOpening());
    QVERIFY(!m_dialog->saveButton()->isEnabled());
    QTRY_VERIFY_WITH_TIMEOUT(!m_dialog->makingOpening(), 60000);
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Songs, 10000);
    QVERIFY(folder.exists(QStringLiteral("Test Band - Opening.instrumental.mp3")));
    QVERIFY2(lyrics::loadFor(mp3, &modern, &why), qPrintable(why));
    QCOMPARE(modern.introMs, lyrics::kFksIntroMs);
    KaraokeProject project;
    QVERIFY(loadProject(projectPath, &project, nullptr));
    QCOMPARE(project.lyrics.lines[0].startMs, qint64(1000));  // the music's own time

    // Left while the opening is being made, the change not wanted: nothing
    // is saved later.
    QVERIFY(m_dialog->editSong(projectPath));
    m_dialog->openingChoice()->click();  // off
    CLICK_SAVE(m_dialog);
    QVERIFY(m_dialog->editSong(projectPath));
    m_dialog->openingChoice()->click();  // on again, then Save...
    QTest::mouseClick(m_dialog->saveButton(), Qt::LeftButton);
    QVERIFY(m_dialog->makingOpening());
    m_answer = QMessageBox::Discard;  // ...but Back, and the change thrown away
    QTest::mouseClick(m_dialog->backButton(), Qt::LeftButton);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Songs);
    QVERIFY(!m_dialog->makingOpening());
    QTest::qWait(3000);
    QVERIFY(loadProject(projectPath, &project, nullptr));
    QVERIFY(!project.fksIntro);
    QVERIFY(!folder.exists(QStringLiteral("Test Band - Opening.instrumental.mp3")));
    QVERIFY(QDir(m_dialog->workFolder()).entryList({QStringLiteral("opening-*")}, QDir::Files).isEmpty());

    // Left with Save: the opening is waited for, then the song is saved.
    QVERIFY(m_dialog->editSong(projectPath));
    m_dialog->openingChoice()->click();
    m_answer = QMessageBox::Save;
    QTest::mouseClick(m_dialog->backButton(), Qt::LeftButton);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Songs);
    QVERIFY(!m_dialog->makingOpening());
    QVERIFY(loadProject(projectPath, &project, nullptr));
    QVERIFY(project.fksIntro);
    QVERIFY(folder.exists(QStringLiteral("Test Band - Opening.instrumental.mp3")));
    QVERIFY2(lyrics::loadFor(mp3, &modern, &why), qPrintable(why));
    QCOMPARE(modern.introMs, lyrics::kFksIntroMs);

    // The window closed (destroyed) while the opening is being made: the
    // work stops, nothing is saved later, and no part-made file is left.
    QVERIFY(m_dialog->editSong(projectPath));
    m_dialog->openingChoice()->click();  // off, and saved
    CLICK_SAVE(m_dialog);
    QVERIFY(m_dialog->editSong(projectPath));
    m_dialog->openingChoice()->click();  // on again, then Save...
    QTest::mouseClick(m_dialog->saveButton(), Qt::LeftButton);
    QVERIFY(m_dialog->makingOpening());
    const QString work = m_dialog->workFolder();
    m_dialog.reset();  // ...and the window gone
    QTest::qWait(3000);
    QCoreApplication::processEvents();
    QVERIFY(loadProject(projectPath, &project, nullptr));
    QVERIFY(!project.fksIntro);
    QVERIFY(!folder.exists(QStringLiteral("Test Band - Opening.instrumental.mp3")));
    QVERIFY(QDir(work).entryList({QStringLiteral("opening-*")}, QDir::Files).isEmpty());
}

void TestSongMakerDialog::wordsWrittenByListening()
{
    makeSong(QStringLiteral("Heard Song"), QString());
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    QCOMPARE(m_dialog->lineTable()->rowCount(), 1);
    QCOMPARE(m_dialog->lineTable()->item(0, 1)->text(), QStringLiteral("a little tune"));
    QVERIFY(m_dialog->project().transcriptionModel.contains(QStringLiteral("draft")));
}

void TestSongMakerDialog::aLineNotHeardIsTimedByHand()
{
    makeSong(QStringLiteral("Two Lines"), QStringLiteral("a little tune\nnever heard at all today"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    QCOMPARE(m_dialog->lineTable()->item(1, 0)->text(), QStringLiteral("—"));
    CLICK_SAVE(m_dialog);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Review);  // not saved without a time
    QVERIFY(m_dialog->statusLabel()->text().contains(QStringLiteral("line 2")));
    m_dialog->lineTable()->item(1, 0)->setText(QStringLiteral("0:03"));
    QCOMPARE(m_dialog->project().lyrics.lines[1].startMs, qint64(3000));
    CLICK_SAVE(m_dialog);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Songs);
    QCOMPARE(m_dialog->songList()->count(), 1);
}

void TestSongMakerDialog::linesCanBeNudged()
{
    makeSong(QStringLiteral("Nudge"), QStringLiteral("a little tune"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    m_dialog->lineTable()->selectRow(0);
    QTest::mouseClick(m_dialog->laterButton(), Qt::LeftButton);
    QTest::mouseClick(m_dialog->laterButton(), Qt::LeftButton);
    QCOMPARE(m_dialog->project().lyrics.lines[0].startMs, qint64(1400));
    QCOMPARE(m_dialog->lineTable()->item(0, 0)->text(), QStringLiteral("0:01.4"));
    QTest::mouseClick(m_dialog->earlierButton(), Qt::LeftButton);
    QCOMPARE(m_dialog->project().lyrics.lines[0].startMs, qint64(1200));
    m_dialog->lineTable()->item(0, 1)->setText(QStringLiteral("a little song"));
    QCOMPARE(m_dialog->project().lyrics.lines[0].text(), QStringLiteral("a little song"));
}

void TestSongMakerDialog::playItUsesTheMainPlayer()
{
    makeSong(QStringLiteral("Preview"), QStringLiteral("a little tune"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    QVERIFY(m_dialog->project().fksIntro);
    // With the FKS opening (on by default) it plays as it will be saved: the
    // opening is added first, in the background, then it plays by itself.
    QTest::mouseClick(m_dialog->previewButton(), Qt::LeftButton);
    QVERIFY(m_dialog->makingOpening());
    QVERIFY(m_dialog->saveButton()->isEnabled());  // Save can still be chosen
    QCOMPARE(m_dialog->statusLabel()->text(), QStringLiteral("Adding the FKS opening: the song plays in a moment."));
    QTRY_COMPARE_WITH_TIMEOUT(m_previews.size(), 1, 30000);
    QVERIFY2(resolveSongPair(m_previews.first()).pair.isValid(), qPrintable(m_previews.first()));
    // The preview carries the modern lyrics, made for the previewed MP3 and
    // moved by the opening exactly as the saved song's will be.
    lyrics::ModernLyrics modern;
    QString why;
    QVERIFY2(lyrics::loadFor(m_previews.first(), &modern, &why), qPrintable(why));
    QCOMPARE(modern.lines.size(), 1);
    QCOMPARE(modern.introMs, lyrics::kFksIntroMs);
    QCOMPARE(modern.intro, QString::fromLatin1(lyrics::kFksIntroStyle));
    QCOMPARE(modern.lines[0].startMs,
             m_dialog->project().lyrics.lines[0].startMs + maker::kMp3LyricsOffsetMs + lyrics::kFksIntroMs);
    QCOMPARE(maker::musicSha256(m_previews.first()), maker::musicSha256(m_dialog->openingMp3ForTesting()));
    QVERIFY(m_dialog->statusLabel()->text().isEmpty());
    // Each time, the main window first lets go of the file if it is playing
    // it (on Windows it could not be replaced while open).
    QCOMPARE(m_released, QStringList{m_previews.first()});
    // Again: the opening is ready, so it plays at once.
    QTest::mouseClick(m_dialog->previewButton(), Qt::LeftButton);
    QVERIFY(!m_dialog->makingOpening());
    QCOMPARE(m_previews.size(), 2);
    QCOMPARE(m_released.size(), 2);
    // Without the opening: the music itself, at once, times not moved by it.
    m_dialog->openingChoice()->click();
    QVERIFY(!m_dialog->project().fksIntro);
    QTest::mouseClick(m_dialog->previewButton(), Qt::LeftButton);
    QCOMPARE(m_previews.size(), 3);
    QVERIFY2(lyrics::loadFor(m_previews.last(), &modern, &why), qPrintable(why));
    QCOMPARE(modern.introMs, qint64(0));
    QCOMPARE(modern.lines[0].startMs, m_dialog->project().lyrics.lines[0].startMs + maker::kMp3LyricsOffsetMs);
    m_dialog->openingChoice()->click();
    QVERIFY(m_dialog->project().fksIntro);
    QTest::mouseClick(m_dialog->previewButton(), Qt::LeftButton);  // the opening is still ready
    QCOMPARE(m_previews.size(), 4);
    QCOMPARE(m_released.size(), 4);
    // Saved: let go of again before the work folder (and it) is removed.
    const QString work = QFileInfo(m_previews.first()).absolutePath();
    CLICK_SAVE(m_dialog);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Songs);
    QCOMPARE(m_released.size(), 5);
    QCOMPARE(m_released.last(), m_previews.last());
    QVERIFY(!QFileInfo::exists(work));
}

// Save chosen while the opening is being made to play the song: the song is
// saved when it is ready (with that opening), and nothing plays.
void TestSongMakerDialog::saveTakesOverAnOpeningMadeToPlayIt()
{
    makeSong(QStringLiteral("Takeover"), QStringLiteral("a little tune"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    QTest::mouseClick(m_dialog->previewButton(), Qt::LeftButton);
    QVERIFY(m_dialog->makingOpening());
    QTest::mouseClick(m_dialog->saveButton(), Qt::LeftButton);
    QVERIFY(!m_dialog->saveButton()->isEnabled());
    QCOMPARE(m_dialog->statusLabel()->text(), QStringLiteral("Adding the FKS opening: the song is saved in a moment."));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Songs, 60000);
    QVERIFY(m_previews.isEmpty());
    const QString mp3 = QDir(m_dialog->songsFolder())
                            .filePath(QStringLiteral("Test Band - Takeover/Test Band - Takeover.mp3"));
    lyrics::ModernLyrics modern;
    QString why;
    QVERIFY2(lyrics::loadFor(mp3, &modern, &why), qPrintable(why));
    QCOMPARE(modern.introMs, lyrics::kFksIntroMs);
}

// Play It plays in the main window; the Song Maker's own Pause / Resume and
// Stop Playing work that very playing, and nothing else the main window plays.
void TestSongMakerDialog::playItIsPausedAndStoppedFromTheSongMaker()
{
    m_dialog.reset();
    QTemporaryDir temporary;
    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings);
    window.setSongMakerFolder(m_data->path());
    QPointer<SongMakerDialog> maker = window.openSongMaker();
    QVERIFY(maker);
    QTest::mouseClick(maker->newSongButton(), Qt::LeftButton);
    maker->setMusicFile(m_song);
    maker->titleEdit()->setText(QStringLiteral("Stop And Go"));
    maker->lyricsEdit()->setPlainText(QStringLiteral("a little tune"));
    QTest::mouseClick(maker->startButton(), Qt::LeftButton);
    QTRY_COMPARE_WITH_TIMEOUT(maker->page(), SongMakerDialog::Page::Review, 30000);
    QPushButton* playIt = maker->previewButton();
    QPushButton* pause = maker->pausePreviewButton();
    QPushButton* stop = maker->stopPreviewButton();
    using State = KaraokePlayer::State;

    // Nothing played yet: nothing to pause or stop.
    QVERIFY(pause->isVisible() && stop->isVisible());
    QVERIFY(!pause->isEnabled() && !stop->isEnabled());
    const KaraokeProject before = maker->project();

    QTest::mouseClick(playIt, Qt::LeftButton);
    QTRY_COMPARE_WITH_TIMEOUT(player.state(), State::Playing, 10000);
    QTRY_VERIFY(pause->isEnabled() && stop->isEnabled());
    QCOMPARE(pause->text(), QStringLiteral("Pause"));
    QTest::mouseClick(pause, Qt::LeftButton);
    QTRY_COMPARE_WITH_TIMEOUT(player.state(), State::Paused, 5000);
    QTRY_COMPARE(pause->text(), QStringLiteral("Resume"));
    QVERIFY(stop->isEnabled());
    QTest::mouseClick(pause, Qt::LeftButton);
    QTRY_COMPARE_WITH_TIMEOUT(player.state(), State::Playing, 5000);
    QTRY_COMPARE(pause->text(), QStringLiteral("Pause"));
    QTest::mouseClick(stop, Qt::LeftButton);
    QTRY_COMPARE_WITH_TIMEOUT(player.state(), State::Stopped, 5000);
    QTRY_VERIFY(!pause->isEnabled() && !stop->isEnabled());
    QCOMPARE(pause->text(), QStringLiteral("Pause"));

    // Played to its end: the buttons go back.
    QTest::mouseClick(playIt, Qt::LeftButton);
    QTRY_COMPARE_WITH_TIMEOUT(player.state(), State::Playing, 10000);
    QTRY_VERIFY(stop->isEnabled());
    QTRY_COMPARE_WITH_TIMEOUT(player.state(), State::Finished, 30000);
    QTRY_VERIFY(!pause->isEnabled() && !stop->isEnabled());

    // None of it touched the song's words or times.
    QCOMPARE(maker->project().lyrics.lines.size(), before.lyrics.lines.size());
    for (int i = 0; i < before.lyrics.lines.size(); ++i) {
        QCOMPARE(maker->project().lyrics.lines[i].startMs, before.lyrics.lines[i].startMs);
        QCOMPARE(maker->project().lyrics.lines[i].endMs, before.lyrics.lines[i].endMs);
        for (int w = 0; w < before.lyrics.lines[i].words.size(); ++w) {
            QCOMPARE(maker->project().lyrics.lines[i].words[w].text, before.lyrics.lines[i].words[w].text);
            QCOMPARE(maker->project().lyrics.lines[i].words[w].startMs, before.lyrics.lines[i].words[w].startMs);
            QCOMPARE(maker->project().lyrics.lines[i].words[w].endMs, before.lyrics.lines[i].words[w].endMs);
        }
    }

    // Saved, and opened again to play it from the Song Maker.
    CLICK_SAVE(maker);
    QCOMPARE(maker->page(), SongMakerDialog::Page::Songs);
    const QString projectPath = maker->songList()->item(0)->data(Qt::UserRole).toString();
    const QString savedMp3 = QFileInfo(projectPath).dir().filePath(QFileInfo(projectPath).completeBaseName()
                                                                   + QStringLiteral(".mp3"));
    QVERIFY2(QFile::exists(savedMp3), qPrintable(savedMp3));
    QVERIFY(maker->editSong(projectPath));

    // The main window moves on to another song: the Song Maker's buttons are
    // no longer for it, and leaving the Song Maker leaves that song playing.
    QTest::mouseClick(playIt, Qt::LeftButton);
    QTRY_COMPARE_WITH_TIMEOUT(player.state(), State::Playing, 10000);
    QTRY_VERIFY(stop->isEnabled());
    QVERIFY(window.playSongFile(savedMp3));
    QTRY_COMPARE_WITH_TIMEOUT(player.state(), State::Playing, 10000);
    QCOMPARE(QFileInfo(player.song().mp3Path), QFileInfo(savedMp3));
    QTRY_VERIFY(!pause->isEnabled() && !stop->isEnabled());
    stop->click();  // disabled: does nothing
    QCOMPARE(player.state(), State::Playing);
    maker->close();
    QTRY_VERIFY(!maker || !maker->isVisible());
    QCOMPARE(player.state(), State::Playing);
    QCOMPARE(QFileInfo(player.song().mp3Path), QFileInfo(savedMp3));
    player.stop();

    // Closing the Song Maker while its own song plays stops that playing.
    maker = window.openSongMaker();
    QVERIFY(maker && maker->editSong(projectPath));
    QTest::mouseClick(maker->previewButton(), Qt::LeftButton);
    QTRY_COMPARE_WITH_TIMEOUT(player.state(), State::Playing, 10000);
    QVERIFY(QFileInfo(player.song().mp3Path) != QFileInfo(savedMp3));
    maker->close();
    QTRY_COMPARE_WITH_TIMEOUT(player.state(), State::Stopped, 5000);
}

// Saving while the beat is still being found does not throw away what is
// found: it waits. Leaving asks first.
void TestSongMakerDialog::savingWaitsForTheBeatBeingFound()
{
    makeSong(QStringLiteral("Beat"), QStringLiteral("a little tune"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    SongEditor* editor = m_dialog->editor();
    editor->findTheBeatAgain();
    QVERIFY(editor->findingTheBeat());
    CLICK_SAVE(m_dialog);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Review);
    QVERIFY(m_dialog->statusLabel()->text().contains(QStringLiteral("beat")));
    QVERIFY(editor->findingTheBeat());  // not cancelled
    m_questions.clear();
    m_answer = QMessageBox::No;
    m_dialog->close();
    QCOMPARE(m_questions.size(), 1);
    QVERIFY(m_questions.first().contains(QStringLiteral("beat")));
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Review);
    QVERIFY(editor->findingTheBeat());
    // Found: now it saves.
    QTRY_VERIFY_WITH_TIMEOUT(!editor->findingTheBeat(), 30000);
    CLICK_SAVE(m_dialog);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Songs);
}

void TestSongMakerDialog::aSavedSongCanBeChanged()
{
    makeSong(QStringLiteral("Change Me"), QStringLiteral("a little tune"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    CLICK_SAVE(m_dialog);
    const QString projectPath = m_dialog->songList()->item(0)->data(Qt::UserRole).toString();
    const QString cdg = QDir(m_dialog->songsFolder()).filePath(QStringLiteral("Test Band - Change Me/Test Band - Change Me.cdg"));
    const QByteArray before = readAll(cdg);
    QVERIFY(m_dialog->editSong(projectPath));
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Review);
    m_dialog->lineTable()->selectRow(0);
    QTest::mouseClick(m_dialog->laterButton(), Qt::LeftButton);
    CLICK_SAVE(m_dialog);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Songs);
    QVERIFY(readAll(cdg) != before);  // the lyrics were written again
    KaraokeProject project;
    QVERIFY(loadProject(projectPath, &project, nullptr));
    QCOMPARE(project.lyrics.lines[0].startMs, qint64(1200));
    QCOMPARE(m_dialog->songList()->count(), 1);  // the same song, not a second one
}

void TestSongMakerDialog::severalSongsAreExported()
{
    for (const QString& title : {QStringLiteral("First"), QStringLiteral("Second")}) {
        makeSong(title, QStringLiteral("a little tune"));
        QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
        CLICK_SAVE(m_dialog);
    }
    QCOMPARE(m_dialog->songList()->count(), 2);
    QStringList projects;
    for (int i = 0; i < m_dialog->songList()->count(); ++i)
        projects << m_dialog->songList()->item(i)->data(Qt::UserRole).toString();
    QTemporaryDir drive;
    QString summary = m_dialog->exportTo(projects, drive.path());
    QVERIFY2(summary.startsWith(QStringLiteral("2 song(s)")), qPrintable(summary));
    QVERIFY(QFile::exists(drive.filePath(QStringLiteral("Test Band - First.mp3"))));
    QVERIFY(QFile::exists(drive.filePath(QStringLiteral("Test Band - Second.cdg"))));
    summary = m_dialog->exportTo(projects, drive.path());
    QVERIFY2(summary.contains(QStringLiteral("already there")), qPrintable(summary));
    // Three matching files per song: MP3, CD+G and the modern lyrics.
    QCOMPARE(QDir(drive.path()).entryList(QDir::Files).size(), 6);
    QVERIFY(QFile::exists(drive.filePath(QStringLiteral("Test Band - First.fkslyrics"))));
}

void TestSongMakerDialog::songDetailsAreEditedAfterSaving()
{
    makeSong(QStringLiteral("Diamonds & Roses (Radio Edit) (Clean) 8B 122"), QStringLiteral("a little\ntune"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    CLICK_SAVE(m_dialog);
    QVERIFY2(m_dialog->page() == SongMakerDialog::Page::Songs, qPrintable(m_dialog->statusLabel()->text()));
    const QString oldPath = m_dialog->songList()->item(0)->data(Qt::UserRole).toString();
    KaraokeProject before;
    QVERIFY(loadProject(oldPath, &before, nullptr));
    const QString oldBase = QFileInfo(oldPath).completeBaseName();
    QCOMPARE(oldBase, QStringLiteral("Test Band - Diamonds & Roses (Radio Edit) (Clean) 8B 122"));
    // Exported under its old name.
    QTemporaryDir drive;
    QVERIFY(m_dialog->setExportFolder(drive.path()));
    m_dialog->songList()->item(0)->setSelected(true);
    QVERIFY(m_dialog->exportSelectedSongs().startsWith(QStringLiteral("1 song(s) exported")));

    // The button: one saved song selected (not several, not unfinished).
    m_dialog->songList()->clearSelection();
    QVERIFY(!m_dialog->detailsButton()->isEnabled());
    m_dialog->songList()->item(0)->setSelected(true);
    QVERIFY(m_dialog->detailsButton()->isEnabled());
    SongMakerDialog::Context context = m_context;
    QStringList offered;
    int offeredKey = -2;
    context.askDetails = [&](QString* title, QString* artist, int* key) {
        offered << *title << *artist;
        offeredKey = *key;
        *title = QStringLiteral("Diamonds & Roses");
        *artist = QStringLiteral("Kingfishr");
        *key = 10;  // Bb major
        return true;
    };
    SongMakerDialog window(context);
    window.show();
    window.songList()->item(0)->setSelected(true);
    m_released.clear();
    QTest::mouseClick(window.detailsButton(), Qt::LeftButton);
    QCOMPARE(offered, (QStringList{before.lyrics.title, before.lyrics.artist}));
    QCOMPARE(offeredKey, -1);
    QVERIFY2(window.statusLabel()->text().contains(QStringLiteral("Its original key is now Bb major.")),
             qPrintable(window.statusLabel()->text()));
    QVERIFY2(window.statusLabel()->text().contains(QStringLiteral("is now \"Kingfishr – Diamonds & Roses\"")),
             qPrintable(window.statusLabel()->text()));
    QCOMPARE(m_released.size(), 1);  // the main window let go of it first
    QCOMPARE(window.songList()->count(), 1);
    QCOMPARE(window.songList()->item(0)->text(), QStringLiteral("Kingfishr – Diamonds & Roses"));
    QVERIFY(window.songList()->item(0)->isSelected());
    const QString newPath = window.songList()->item(0)->data(Qt::UserRole).toString();
    QCOMPARE(QFileInfo(newPath).fileName(), QStringLiteral("Kingfishr - Diamonds & Roses.fksproj"));
    QVERIFY(!QFileInfo::exists(oldPath));
    // Saved as it was (only the names): reopened, the same words and times,
    // the same way of making the music, the same opening.
    KaraokeProject after;
    QVERIFY(loadProject(newPath, &after, nullptr));
    QCOMPARE(timesOf(after.lyrics.lines), timesOf(before.lyrics.lines));
    QCOMPARE(wordsOf(after.lyrics.lines), wordsOf(before.lyrics.lines));
    QCOMPARE(after.instrumentalMethod, before.instrumentalMethod);
    QCOMPARE(after.introMadeFrom, before.introMadeFrom);
    QCOMPARE(after.countIns.size(), before.countIns.size());
    QCOMPARE(after.sourceSha256, before.sourceSha256);
    QVERIFY(window.editSong(newPath));
    QCOMPARE(timesOf(window.project().lyrics.lines), timesOf(before.lyrics.lines));
    QTest::mouseClick(window.backButton(), Qt::LeftButton);
    QCOMPARE(window.page(), SongMakerDialog::Page::Songs);
    // Played: the new MP3 with its CD+G.
    m_previews.clear();
    window.songList()->item(0)->setSelected(true);
    QTest::mouseClick(window.playButton(), Qt::LeftButton);
    QCOMPARE(m_previews.size(), 1);
    QCOMPARE(QFileInfo(m_previews.first()).fileName(), QStringLiteral("Kingfishr - Diamonds & Roses.mp3"));
    QVERIFY(resolveSongPair(m_previews.first()).pair.isValid());

    QCOMPARE(after.formerNames, QStringList{oldBase});
    // Another song made from the same recording, exported under another
    // name: never taken for this one.
    KaraokeProject twin = after;
    twin.lyrics.title = QStringLiteral("Diamonds & Roses (Acoustic)");
    twin.formerNames.clear();
    twin.songId.clear();  // (another song)
    SavedSong twinSaved;
    QString error;
    QVERIFY2(saveNewSong(twin, QFileInfo(newPath).dir().filePath(after.instrumentalFile), window.songsFolder(),
                         &twinSaved, &error),
             qPrintable(error));
    QVERIFY(window.exportTo({twinSaved.projectPath}, drive.path()).startsWith(QStringLiteral("1 song(s) exported")));
    // ...and one under this song's former name: never taken for this one,
    // nor this one's old copy for it (exported beside it, numbered).
    KaraokeProject namesake = before;
    namesake.created = before.created.addSecs(60);
    namesake.formerNames.clear();
    namesake.songId.clear();  // (another song)
    SavedSong namesakeSaved;
    QVERIFY2(saveNewSong(namesake, QFileInfo(newPath).dir().filePath(after.instrumentalFile), window.songsFolder(),
                         &namesakeSaved, &error),
             qPrintable(error));
    m_questions.clear();
    QVERIFY(window.exportTo({namesakeSaved.projectPath}, drive.path()).startsWith(QStringLiteral("1 song(s) exported")));
    QCOMPARE(m_questions.size(), 0);  // (nothing to replace, nothing to take out)
    QVERIFY(QFileInfo::exists(drive.filePath(oldBase + QStringLiteral(" (2).mp3"))));
    window.refreshSongs();
    for (int i = 0; i < window.songList()->count(); ++i)
        window.songList()->item(i)->setSelected(QFileInfo(window.songList()->item(i)->data(Qt::UserRole).toString())
                                                 == QFileInfo(newPath));

    // Exported again: under the new name; the copy under the old name is
    // taken out when asked (kept first), and asked about only once.
    m_questions.clear();
    m_answer = QMessageBox::No;
    QString summary = window.exportSelectedSongs();
    QVERIFY2(m_questions.size() == 2 && m_questions[0].contains(oldBase), qPrintable(m_questions.join("|")));
    QVERIFY(!m_questions[0].contains(QStringLiteral("Acoustic")));
    QVERIFY(summary.contains(QStringLiteral("still in the folder")));
    QCOMPARE(QDir(drive.path()).entryList(QDir::Files, QDir::Name).size(), 12);
    m_questions.clear();
    m_answer = QMessageBox::Yes;
    summary = window.exportSelectedSongs();
    QVERIFY2(summary.contains(QStringLiteral("1 old copy under another name taken out")), qPrintable(summary));
    const QString base = QStringLiteral("Kingfishr - Diamonds & Roses");
    const QString acoustic = QStringLiteral("Kingfishr - Diamonds & Roses (Acoustic)");
    const QString namesakeBase = oldBase + QStringLiteral(" (2)");
    QStringList there = QDir(drive.path()).entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot);
    QStringList wanted{base + ".cdg", base + ".fkslyrics", base + ".mp3", acoustic + ".cdg", acoustic + ".fkslyrics",
                       acoustic + ".mp3", namesakeBase + ".cdg", namesakeBase + ".fkslyrics", namesakeBase + ".mp3"};
    there.sort();
    wanted.sort();
    QCOMPARE(there, wanted);
    QCOMPARE(readId3Tags(drive.filePath(base + ".mp3")).artist, QStringLiteral("Kingfishr"));
    QDirIterator kept(QDir(m_data->path()).filePath(QStringLiteral("maker/replaced-exports")), {oldBase + ".mp3"},
                      QDir::Files, QDirIterator::Subdirectories);
    QVERIFY(kept.hasNext());
    m_questions.clear();
    QVERIFY(window.exportSelectedSongs().contains(QStringLiteral("already there")));
    QCOMPARE(m_questions.size(), 1);  // (only the summary)

    // The key alone: the same song, the same sound; its tag follows.
    {
        KaraokeProject keyed;
        QVERIFY(loadProject(newPath, &keyed, nullptr));
        QCOMPARE(keyed.originalKey, 10);
        const QString mp3 = QFileInfo(newPath).dir().filePath(playedMp3File(keyed));
        const QByteArray audio = mp3Audio(readAll(mp3));
        QVERIFY2(window.editSongDetails(newPath, keyed.lyrics.title, keyed.lyrics.artist, 3),
                 qPrintable(window.statusLabel()->text()));
        QVERIFY2(window.statusLabel()->text().startsWith(
                     QStringLiteral("The original key of \"Kingfishr – Diamonds & Roses\" is now Eb major.")),
                 qPrintable(window.statusLabel()->text()));
        QVERIFY(QFileInfo::exists(newPath));
        QCOMPARE(mp3Audio(readAll(mp3)), audio);
        QCOMPARE(parseId3v2(readAll(mp3)).initialKey, QStringLiteral("Eb"));
        QVERIFY(window.editSongDetails(newPath, keyed.lyrics.title, keyed.lyrics.artist, 3));
        QCOMPARE(window.statusLabel()->text(), QStringLiteral("Nothing was changed."));
    }

    // A song open in the editor: refused, nothing changed.
    QVERIFY(window.editSong(newPath));
    QVERIFY(!window.editSongDetails(newPath, QStringLiteral("Other"), QStringLiteral("Kingfishr")));
    QVERIFY(window.statusLabel()->text().contains(QStringLiteral("not saved")));
    QVERIFY(QFileInfo::exists(newPath));
}

void TestSongMakerDialog::exportsGoToOneRememberedFolder()
{
    // The usual folder: in this computer's Music folder (never written by
    // the tests); shown on the page.
    const QString usual = SongMakerDialog::defaultExportFolder();
    QCOMPARE(QFileInfo(usual).fileName(), QStringLiteral("Frankies Karaoke Songs"));
    QCOMPARE(QFileInfo(usual).path(), QStandardPaths::writableLocation(QStandardPaths::MusicLocation));
    QCOMPARE(m_dialog->exportFolder(), usual);
    QVERIFY(m_dialog->exportFolderLabel()->text().endsWith(QDir::toNativeSeparators(usual)));
    // Never inside the program's own data.
    QVERIFY(!m_dialog->setExportFolder(m_data->path()));
    QVERIFY(!m_dialog->setExportFolder(QDir(m_data->path()).filePath(QStringLiteral("My Karaoke Songs"))));
    QCOMPARE(m_dialog->exportFolder(), usual);
    // Another folder, remembered (also by the next window).
    QTemporaryDir drive;
    QVERIFY(m_dialog->setExportFolder(drive.path()));
    QCOMPARE(m_dialog->exportFolder(), QDir::cleanPath(drive.path()));
    QVERIFY(m_dialog->exportFolderLabel()->text().endsWith(QDir::toNativeSeparators(QDir::cleanPath(drive.path()))));
    QCOMPARE(SongMakerDialog(m_context).exportFolder(), QDir::cleanPath(drive.path()));

    for (const QString& title : {QStringLiteral("First"), QStringLiteral("Second")}) {
        makeSong(title, QStringLiteral("a little tune"));
        QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
        CLICK_SAVE(m_dialog);
    }
    // One or several selected songs, as the button exports them.
    m_dialog->songList()->clearSelection();
    m_dialog->songList()->item(0)->setSelected(true);
    m_dialog->songList()->item(1)->setSelected(true);
    QVERIFY(m_dialog->exportButton()->isEnabled());
    QString summary = m_dialog->exportSelectedSongs();
    QVERIFY2(summary.startsWith(QStringLiteral("2 song(s) exported to %1.").arg(QDir::toNativeSeparators(QDir::cleanPath(drive.path())))),
             qPrintable(summary));
    QVERIFY(summary.contains(QStringLiteral("checked")));
    QCOMPARE(m_questions.last(), summary);  // shown

    // Only the finished song: its MP3 (the chosen backing after the
    // 5-second opening), its CD+G and its modern lyrics. Never the original
    // recording, the voice, the backing alone or anything temporary.
    QStringList expected;
    for (const QString& title : {QStringLiteral("First"), QStringLiteral("Second")})
        for (const QString& ext : {QStringLiteral(".cdg"), QStringLiteral(".fkslyrics"), QStringLiteral(".mp3")})
            expected << QStringLiteral("Test Band - ") + title + ext;
    QCOMPARE(QDir(drive.path()).entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDir::Name), expected);
    QString projectPath;
    for (int i = 0; i < m_dialog->songList()->count(); ++i) {
        if (m_dialog->songList()->item(i)->text().contains(QStringLiteral("First")))
            projectPath = m_dialog->songList()->item(i)->data(Qt::UserRole).toString();
    }
    KaraokeProject saved;
    QVERIFY(loadProject(projectPath, &saved, nullptr));
    const QDir songDir = QFileInfo(projectPath).dir();
    QVERIFY(songDir.entryList(QDir::Files).size() > 3);  // (more there than is exported)
    const QByteArray exported = mp3Audio(readAll(drive.filePath(QStringLiteral("Test Band - First.mp3"))));
    QCOMPARE(exported, mp3Audio(readAll(songDir.filePath(playedMp3File(saved)))));
    QVERIFY(exported != mp3Audio(readAll(songDir.filePath(saved.instrumentalFile))));
    QCOMPARE(saved.introMadeMs, lyrics::kFksIntroMs);
    QCOMPARE(saved.introMadeFrom, musicSha256(songDir.filePath(saved.instrumentalFile)));
    // The exported MP3 says which recording it was made from.
    QVERIFY(!saved.sourceSha256.isEmpty());
    QCOMPARE(id3Source(readAll(drive.filePath(QStringLiteral("Test Band - First.mp3")))),
             QString::fromLatin1(saved.sourceSha256.toHex()));
#ifndef Q_OS_WIN
    // A folder that leads into the program's own data (by a link) is refused.
    const QString link = drive.filePath(QStringLiteral("looks outside"));
    QVERIFY(QFile::link(QDir(m_data->path()).filePath(QStringLiteral("My Karaoke Songs")), link));
    QVERIFY(!m_dialog->setExportFolder(link));
    QVERIFY(!m_dialog->setExportFolder(link + QStringLiteral("/not there yet")));
    QVERIFY(m_dialog->exportTo({projectPath}, link).contains(QStringLiteral("cannot be exported into")));
    QVERIFY(QFile::remove(link));
#endif

    // Changed since (the timing corrected): asked before anything is replaced.
    QVERIFY(m_dialog->editSong(projectPath));
    QVERIFY(m_dialog->editor()->edit(QStringLiteral("Placed by hand"), [](KaraokeProject& p) {
        LyricLine& line = p.lyrics.lines[0];
        line.manual = true;
        line.startMs += 300;
        line.endMs += 300;
        for (TimedWord& word : line.words) {
            word.startMs += 300;
            word.endMs += 300;
        }
        return true;
    }));
    CLICK_SAVE(m_dialog);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Songs);
    const QByteArray earlierCdg = readAll(drive.filePath(QStringLiteral("Test Band - First.cdg")));
    const QByteArray earlierModern = readAll(drive.filePath(QStringLiteral("Test Band - First.fkslyrics")));
    m_questions.clear();
    m_answer = QMessageBox::No;
    summary = m_dialog->exportTo({projectPath}, drive.path());
    QCOMPARE(m_questions.size(), 1);
    QVERIFY2(m_questions[0].contains(QStringLiteral("Test Band – First")), qPrintable(m_questions[0]));
    QVERIFY2(summary.contains(QStringLiteral("changed since were left as they are")), qPrintable(summary));
    QCOMPARE(readAll(drive.filePath(QStringLiteral("Test Band - First.cdg"))), earlierCdg);
    // Yes: replaced, checked, and the earlier files kept in the program's data.
    m_answer = QMessageBox::Yes;
    summary = m_dialog->exportTo({projectPath}, drive.path());
    QVERIFY2(summary.contains(QStringLiteral("replaced an earlier export")), qPrintable(summary));
    QVERIFY(readAll(drive.filePath(QStringLiteral("Test Band - First.cdg"))) != earlierCdg);
    QVERIFY(readAll(drive.filePath(QStringLiteral("Test Band - First.fkslyrics"))) != earlierModern);
    QVERIFY(resolveSongPair(drive.filePath(QStringLiteral("Test Band - First.mp3"))).pair.isValid());
    const QFileInfoList keptRuns = QDir(QDir(m_data->path()).filePath(QStringLiteral("maker/replaced-exports")))
                                       .entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
    QCOMPARE(keptRuns.size(), 1);
    QCOMPARE(readAll(QDir(keptRuns[0].filePath()).filePath(QStringLiteral("Test Band - First.cdg"))), earlierCdg);
    QCOMPARE(readAll(QDir(keptRuns[0].filePath()).filePath(QStringLiteral("Test Band - First.fkslyrics"))), earlierModern);
    QCOMPARE(QDir(drive.path()).entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDir::Name), expected);
    m_questions.clear();
    summary = m_dialog->exportTo({projectPath}, drive.path());
    QVERIFY(m_questions.isEmpty());  // up to date: nothing asked
    QVERIFY2(summary.contains(QStringLiteral("already there")), qPrintable(summary));

    // A song saved before today's opening is not exported until saved again.
    QJsonObject root = QJsonDocument::fromJson(readAll(projectPath)).object();
    root.insert(QStringLiteral("introMadeMs"), 3000);
    QVERIFY(testmedia::writeFile(projectPath, QJsonDocument(root).toJson()));
    summary = m_dialog->exportTo({projectPath}, drive.path());
    QVERIFY2(summary.startsWith(QStringLiteral("0 song(s)")) && summary.contains(QStringLiteral("5-second FKS opening")),
             qPrintable(summary));
    QCOMPARE(QDir(drive.path()).entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDir::Name), expected);

    // Saved files that do not match each other (here: the modern lyrics
    // gone): not exported until saved again.
    QString second;
    for (int i = 0; i < m_dialog->songList()->count(); ++i) {
        if (m_dialog->songList()->item(i)->text().contains(QStringLiteral("Second")))
            second = m_dialog->songList()->item(i)->data(Qt::UserRole).toString();
    }
    QVERIFY(QFile::remove(QFileInfo(second).dir().filePath(QStringLiteral("Test Band - Second.fkslyrics"))));
    QTemporaryDir other;
    summary = m_dialog->exportTo({second}, other.path());
    QVERIFY2(summary.contains(QStringLiteral("do not match each other")), qPrintable(summary));
    QVERIFY(QDir(other.path()).isEmpty());

    // A remembered folder that is not there (a drive not plugged in): said,
    // never made.
    const QString missing = drive.filePath(QStringLiteral("unplugged/Karaoke"));
    QVERIFY(m_dialog->setExportFolder(missing));
    m_dialog->songList()->item(0)->setSelected(true);
    summary = m_dialog->exportSelectedSongs();
    QVERIFY2(summary.contains(QStringLiteral("cannot be found")), qPrintable(summary));
    QVERIFY(!QFileInfo::exists(drive.filePath(QStringLiteral("unplugged"))));
}

void TestSongMakerDialog::cancellingKeepsNothing()
{
    qputenv("FKS_FAKE_ENGINE", "hang");
    makeSong(QStringLiteral("Cancel"), QStringLiteral("a little tune"));
    QTRY_VERIFY_WITH_TIMEOUT(m_dialog->job() && m_dialog->job()->stage() == MakeJob::Stage::Separating, 20000);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Working);
    QTest::mouseClick(m_dialog->cancelButton(), Qt::LeftButton);
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::New, 15000);
    QVERIFY(m_dialog->statusLabel()->text().contains(QStringLiteral("Cancelled")));
    QTRY_VERIFY_WITH_TIMEOUT(QDir(m_dialog->workFolder()).entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty(), 5000);
    QVERIFY(!QDir(m_dialog->songsFolder()).exists() || QDir(m_dialog->songsFolder()).isEmpty());
}

void TestSongMakerDialog::closingWhileMakingAsksThenStops()
{
    qputenv("FKS_FAKE_ENGINE", "hang");
    makeSong(QStringLiteral("Close"), QStringLiteral("a little tune"));
    QTRY_VERIFY_WITH_TIMEOUT(m_dialog->job() && m_dialog->job()->stage() == MakeJob::Stage::Separating, 20000);
    m_answer = QMessageBox::No;
    m_dialog->close();
    QCOMPARE(m_questions.size(), 1);
    QVERIFY(m_dialog->isVisible());  // "No": still making it
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Working);
    m_answer = QMessageBox::Yes;
    m_dialog->close();
    QTRY_VERIFY_WITH_TIMEOUT(!m_dialog->isVisible(), 15000);
    QTRY_VERIFY_WITH_TIMEOUT(QDir(m_dialog->workFolder()).entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty(), 5000);
}

void TestSongMakerDialog::anUnfinishedSongIsKeptAndFinishedLater()
{
    makeSong(QStringLiteral("Later"), QStringLiteral("a little tune"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    m_dialog->lineTable()->selectRow(0);
    QTest::mouseClick(m_dialog->laterButton(), Qt::LeftButton);
    m_dialog->close();  // or the program closes: nothing is lost
    QVERIFY(m_questions.isEmpty());
    // Next time (a new window, as after a restart).
    SongMakerDialog::Context context;
    context.dataFolder = m_data->path();
    context.ask = [](const QString&, QMessageBox::StandardButtons) { return QMessageBox::Yes; };
    SongMakerDialog again(context);
    again.show();
    QCOMPARE(again.songList()->count(), 1);
    QVERIFY(again.songList()->item(0)->text().startsWith(QStringLiteral("Unfinished")));
    QVERIFY(again.editSong(again.songList()->item(0)->data(Qt::UserRole).toString()));
    QCOMPARE(again.project().lyrics.lines[0].startMs, qint64(1200));  // the change was kept
    CLICK_SAVE((&again));
    QVERIFY2(again.page() == SongMakerDialog::Page::Songs, qPrintable(again.statusLabel()->text()));
    QCOMPARE(again.songList()->count(), 1);
    QVERIFY(!again.songList()->item(0)->text().startsWith(QStringLiteral("Unfinished")));
    // (On Windows a work file may be held a moment.)
    QTRY_VERIFY_WITH_TIMEOUT(QDir(again.workFolder()).entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty(), 5000);
}

void TestSongMakerDialog::wordsHeardThatCouldNotBeReadAreUsedLater()
{
    makeSong(QStringLiteral("Heard Later"), QStringLiteral("a little\ntune"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    QVERIFY(!m_dialog->project().heard.isEmpty());
    // A line placed by hand.
    QVERIFY(m_dialog->editor()->edit(QStringLiteral("Placed by hand"), [](KaraokeProject& p) {
        LyricLine& line = p.lyrics.lines[0];
        line.manual = true;
        line.startMs -= 90;
        line.endMs -= 90;
        for (TimedWord& word : line.words) {
            word.startMs -= 90;
            word.endMs -= 90;
        }
        return true;
    }));
    const LyricLine placed = m_dialog->project().lyrics.lines[0];
    m_dialog->close();  // (unfinished: kept)
    // As made when the words heard could not be read: nothing heard kept,
    // the other lines' times not from it.
    SongMakerDialog::Context context;
    context.dataFolder = m_data->path();
    QStringList asked;
    QMessageBox::StandardButton answer = QMessageBox::No;
    context.ask = [&](const QString& text, QMessageBox::StandardButtons) {
        asked << text;
        return answer;
    };
    SongMakerDialog again(context);
    again.show();
    const QString draft = again.songList()->item(0)->data(Qt::UserRole).toString();
    QJsonObject root = QJsonDocument::fromJson(readAll(draft)).object();
    QVERIFY(root.contains(QStringLiteral("heard")));
    root.insert(QStringLiteral("heard"), QJsonArray());
    QVERIFY(testmedia::writeFile(draft, QJsonDocument(root).toJson()));
    KaraokeProject asMade;
    QVERIFY(loadProject(draft, &asMade, nullptr));
    QVERIFY(asMade.heard.isEmpty());
    // ...and the second line not where it is sung (as when nothing heard
    // could check it).
    const qint64 sungAt = asMade.lyrics.lines[1].startMs;
    QVERIFY(sungAt >= 0);
    for (LyricLine* line : {&asMade.lyrics.lines[1]}) {
        line->startMs += 400;
        line->endMs += 400;
        for (TimedWord& word : line->words) {
            word.startMs += 400;
            word.endMs += 400;
        }
    }
    QVERIFY(saveProject(asMade, draft, nullptr));

    // No: nothing changes.
    QVERIFY(again.editSong(draft));
    QCOMPARE(asked.size(), 1);
    QVERIFY(asked[0].contains(QStringLiteral("could not be read")));
    QVERIFY(again.project().heard.isEmpty());
    QCOMPARE(timesOf(again.project().lyrics.lines), timesOf(asMade.lyrics.lines));
    QTest::mouseClick(again.backButton(), Qt::LeftButton);

    // Yes: what was heard is read and used; the line placed by hand is kept.
    answer = QMessageBox::Yes;
    QVERIFY(again.editSong(draft));
    QCOMPARE(asked.size(), 2);
    QVERIFY(!again.project().heard.isEmpty());
    QCOMPARE(again.project().lyrics.lines[0].startMs, placed.startMs);
    QCOMPARE(again.project().lyrics.lines[0].endMs, placed.endMs);
    QCOMPARE(timesOf({again.project().lyrics.lines[0]}), timesOf({placed}));
    QVERIFY(again.project().lyrics.lines[0].manual);
    QCOMPARE(again.project().lyrics.lines[1].startMs, sungAt);  // timed again: where it is sung
    QCOMPARE(wordsOf(again.project().lyrics.lines), wordsOf(asMade.lyrics.lines));
    QVERIFY2(again.statusLabel()->text().contains(QStringLiteral("timed again")), qPrintable(again.statusLabel()->text()));
    for (int l = 0; l < asMade.lyrics.lines.size(); ++l)
        QVERIFY(asMade.lyrics.lines[l].startMs < 0 || again.project().lyrics.lines[l].startMs >= 0);
    // Kept in the unfinished song (Time the Words Again can use it now).
    KaraokeProject kept;
    QVERIFY(loadProject(draft, &kept, nullptr));
    QCOMPARE(kept.heard.size(), again.project().heard.size());
    // Undo: as it was (on disk too).
    again.editor()->undoStack()->undo();
    QVERIFY(again.project().heard.isEmpty());
    QCOMPARE(timesOf(again.project().lyrics.lines), timesOf(asMade.lyrics.lines));
    KaraokeProject undone;
    QVERIFY(loadProject(draft, &undone, nullptr));
    QCOMPARE(timesOf(undone.lyrics.lines), timesOf(asMade.lyrics.lines));
    // Asked only while there is something to read: not for a song that has it.
    again.editor()->undoStack()->redo();
    QTest::mouseClick(again.backButton(), Qt::LeftButton);
    QVERIFY(again.editSong(draft));
    QCOMPARE(asked.size(), 2);
}

// Work files held a moment (as on Windows) after saving: the work is moved
// aside and removed when it can be; it is never offered as an unfinished
// song meanwhile.
void TestSongMakerDialog::workThatCannotBeRemovedAtOnceIsNeverListed()
{
#ifdef Q_OS_WIN
    QSKIP("a folder is held differently on Windows");
#else
    makeSong(QStringLiteral("Held"), QStringLiteral("a little tune"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    m_dialog->lineTable()->selectRow(0);
    QTest::mouseClick(m_dialog->laterButton(), Qt::LeftButton);
    m_dialog->close();
    SongMakerDialog::Context context;
    context.dataFolder = m_data->path();
    context.ask = [](const QString&, QMessageBox::StandardButtons) { return QMessageBox::Yes; };
    SongMakerDialog again(context);
    again.show();
    QCOMPARE(again.songList()->count(), 1);
    const QString draft = again.songList()->item(0)->data(Qt::UserRole).toString();
    const QString job = QFileInfo(draft).absolutePath();
    QVERIFY(again.editSong(draft));
    // A folder whose files cannot be removed (yet).
    const QString held = QDir(job).filePath(QStringLiteral("held"));
    QVERIFY(QDir().mkpath(held));
    QFile file(QDir(held).filePath(QStringLiteral("part.wav")));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("RIFF");
    file.close();
    QVERIFY(QFile::setPermissions(held, QFile::ReadOwner | QFile::ExeOwner));
    // Whatever happens below, the held folder is freed again (where it was,
    // or where it was moved), so the test's files can be removed.
    const QString workFolder = again.workFolder();
    const auto freeAll = qScopeGuard([workFolder] {
        QDirIterator it(workFolder, QDir::Dirs | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        while (it.hasNext())
            QFile::setPermissions(it.next(), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    });
    CLICK_SAVE((&again));
    QCOMPARE(again.page(), SongMakerDialog::Page::Songs);
    QVERIFY(!QFileInfo::exists(job));  // moved aside at once
    const QStringList aside = QDir(again.workFolder()).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    QCOMPARE(aside.size(), 1);
    QVERIFY(aside.first().startsWith(QStringLiteral("removing-")));
    QCOMPARE(again.songList()->count(), 1);  // the saved song only
    QVERIFY(!again.songList()->item(0)->text().startsWith(QStringLiteral("Unfinished")));
    // Freed: it is removed.
    QVERIFY(QFile::setPermissions(QDir(QDir(again.workFolder()).filePath(aside.first())).filePath(QStringLiteral("held")),
                                  QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    QTRY_VERIFY_WITH_TIMEOUT(QDir(again.workFolder()).entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty(), 5000);
#endif
}

void TestSongMakerDialog::unfinishedWorkCanBeDeleted()
{
    makeSong(QStringLiteral("Unwanted"), QStringLiteral("a little tune"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    QTest::mouseClick(m_dialog->backButton(), Qt::LeftButton);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Songs);
    QCOMPARE(m_dialog->songList()->count(), 1);
    m_dialog->songList()->item(0)->setSelected(true);
    QTest::mouseClick(m_dialog->deleteButton(), Qt::LeftButton);
    QCOMPARE(m_questions.size(), 1);
    QCOMPARE(m_dialog->songList()->count(), 0);
    QTRY_VERIFY_WITH_TIMEOUT(QDir(m_dialog->workFolder()).entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty(), 5000);
}

void TestSongMakerDialog::changesToASavedSongAreNotLostByClosing()
{
    makeSong(QStringLiteral("Keep"), QStringLiteral("a little tune"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    CLICK_SAVE(m_dialog);
    const QString projectPath = m_dialog->songList()->item(0)->data(Qt::UserRole).toString();
    QVERIFY(m_dialog->editSong(projectPath));
    m_dialog->lineTable()->selectRow(0);
    QTest::mouseClick(m_dialog->laterButton(), Qt::LeftButton);
    m_answer = QMessageBox::Cancel;
    m_dialog->close();
    QCOMPARE(m_questions.size(), 1);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Review);  // stayed
    m_answer = QMessageBox::Save;
    m_dialog->close();
    QVERIFY(!m_dialog->isVisible());
    KaraokeProject project;
    QVERIFY(loadProject(projectPath, &project, nullptr));
    QCOMPARE(project.lyrics.lines[0].startMs, qint64(1200));
}

void TestSongMakerDialog::aProblemIsExplained()
{
    qputenv("FKS_FAKE_ENGINE", "error");
    makeSong(QStringLiteral("Problem"), QStringLiteral("a little tune"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::New, 30000);
    QVERIFY2(m_dialog->statusLabel()->text().contains(QStringLiteral("out of memory")),
             qPrintable(m_dialog->statusLabel()->text()));
    QTRY_VERIFY_WITH_TIMEOUT(QDir(m_dialog->workFolder()).entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty(), 5000);
}

void TestSongMakerDialog::openedFromSettingsOnlyWhereSongsAreMade()
{
    m_dialog.reset();
    QTemporaryDir temporary;
    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings);
    // Where songs are made (the engine is installed): Settings > Song Maker,
    // between Metadata and Advanced; no button on the player's screen.
    window.setSongMakerFolder(m_data->path());
    QVERIFY(window.songMakerAvailable());
    for (QPushButton* button : window.findChildren<QPushButton*>())
        QVERIFY(!button->text().contains(QStringLiteral("Karaoke Song")));
    SettingsDialog* settingsDialog = window.openSettings();
    const QStringList pages = settingsDialog->pageNames();
    QCOMPARE(pages.indexOf(QStringLiteral("Song Maker")), pages.indexOf(QStringLiteral("Metadata")) + 1);
    QCOMPARE(pages.indexOf(QStringLiteral("Advanced")), pages.indexOf(QStringLiteral("Song Maker")) + 1);
    settingsDialog->showPage(QStringLiteral("Song Maker"));
    auto* open = settingsDialog->findChild<QPushButton*>(QStringLiteral("openSongMaker"));
    QVERIFY(open);
    QTest::mouseClick(open, Qt::LeftButton);
    QTRY_VERIFY(window.findChild<SongMakerDialog*>() && window.findChild<SongMakerDialog*>()->isVisible());
    QTRY_VERIFY(!window.findChild<SettingsDialog*>() || !window.findChild<SettingsDialog*>()->isVisible());
    window.findChild<SongMakerDialog*>()->close();

    // Where songs are only played (no engine, none made): no Song Maker page.
    QTemporaryDir playOnly;
    MainWindow laptop(&player, &settings);
    laptop.setSongMakerFolder(playOnly.path());
    QVERIFY(!laptop.songMakerAvailable());
    QVERIFY(!laptop.openSettings()->pageNames().contains(QStringLiteral("Song Maker")));

    // No engine (removed, or not there yet), but songs were made here: the
    // page stays, to play, change and export them.
    QTemporaryDir madeBefore;
    const QString songFolder = QDir(madeBefore.path()).filePath(QStringLiteral("My Karaoke Songs/Band - Song"));
    QVERIFY(QDir().mkpath(songFolder));
    QFile project(QDir(songFolder).filePath(QStringLiteral("Band - Song.fksproj")));
    QVERIFY(project.open(QIODevice::WriteOnly));
    project.close();
    MainWindow studio(&player, &settings);
    studio.setSongMakerFolder(madeBefore.path());
    QVERIFY(studio.songMakerAvailable());
    QVERIFY(studio.openSettings()->pageNames().contains(QStringLiteral("Song Maker")));
}

void TestSongMakerDialog::unsavedChangesComeBackAfterACrash()
{
    makeSong(QStringLiteral("Crash"), QStringLiteral("a little tune"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    CLICK_SAVE(m_dialog);
    const QString projectPath = m_dialog->songList()->item(0)->data(Qt::UserRole).toString();
    const QString autosave = m_dialog->autosavePath(projectPath);
    QVERIFY(m_dialog->editSong(projectPath));
    m_dialog->lineTable()->selectRow(0);
    QTest::mouseClick(m_dialog->laterButton(), Qt::LeftButton);
    m_dialog->autosaveNow();
    QVERIFY(QFile::exists(autosave));
    // Undone back to what was saved: nothing to keep.
    m_dialog->editor()->undoStack()->undo();
    QVERIFY(!QFile::exists(autosave));
    m_dialog->editor()->undoStack()->redo();
    m_dialog->autosaveNow();
    QVERIFY(QFile::exists(autosave));
    // The program stops without asking anything (a crash or power cut).
    m_dialog.reset();
    m_dialog = std::make_unique<SongMakerDialog>(m_context);
    m_questions.clear();
    m_answer = QMessageBox::Yes;
    QVERIFY(m_dialog->editSong(projectPath));
    QCOMPARE(m_questions.size(), 1);
    QVERIFY(m_questions.first().contains(QStringLiteral("not saved")));
    QCOMPARE(m_dialog->project().lyrics.lines[0].startMs, qint64(1200));
    // Leaving asks to save; dropping them removes the kept copy.
    m_answer = QMessageBox::Discard;
    QTest::mouseClick(m_dialog->backButton(), Qt::LeftButton);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Songs);
    QVERIFY(!QFile::exists(autosave));
    KaraokeProject saved;
    QVERIFY(loadProject(projectPath, &saved, nullptr));
    QCOMPARE(saved.lyrics.lines[0].startMs, qint64(1000));
    // Not wanted back: the kept copy goes, the song is as saved.
    QVERIFY(m_dialog->editSong(projectPath));
    QTest::mouseClick(m_dialog->laterButton(), Qt::LeftButton);  // nothing chosen: nothing moves
    m_dialog->lineTable()->selectRow(0);
    QTest::mouseClick(m_dialog->laterButton(), Qt::LeftButton);
    m_dialog->autosaveNow();
    m_dialog.reset();
    m_dialog = std::make_unique<SongMakerDialog>(m_context);
    m_answer = QMessageBox::No;
    QVERIFY(m_dialog->editSong(projectPath));
    QCOMPARE(m_dialog->project().lyrics.lines[0].startMs, qint64(1000));
    QVERIFY(!QFile::exists(autosave));
}

// Kept music, over and over: switched at once, undone and redone, saved,
// left unsaved, and brought back after a crash. The song always has exactly
// the music chosen, the other way is always kept whole (and only that one),
// nothing is left half made, and the times are never moved.
void TestSongMakerDialog::keptMusicSurvivesSwitchingSavingAndACrash()
{
    makeSong(QStringLiteral("Switching"), QStringLiteral("a little tune"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    QMap<QString, QByteArray> music;  // way -> its MPEG audio as made
    music.insert(QString(), mp3Audio(readAll(m_dialog->editor()->instrumental())));
    emit m_dialog->editor()->remakeMusicRequested(QStringLiteral("stems"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->project().instrumentalMethod, QStringLiteral("stems"), 30000);
    music.insert(QStringLiteral("stems"), mp3Audio(readAll(m_dialog->editor()->instrumental())));
    QVERIFY(!music.value(QString()).isEmpty() && music.value(QString()) != music.value(QStringLiteral("stems")));
    CLICK_SAVE(m_dialog);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Songs);
    const QString projectPath = m_dialog->songList()->item(0)->data(Qt::UserRole).toString();
    const QDir song = QFileInfo(projectPath).dir();
    KaraokeProject saved;
    QVERIFY(loadProject(projectPath, &saved, nullptr));
    const QByteArray recording = saved.sourceSha256;
    const QList<LyricLine> lines = saved.lyrics.lines;
    const QString data = m_data->path();
    const QDir keptFolder(QDir(keptMusicRoot(data)).filePath(QString::fromLatin1(recording.toHex())));
    QString way = QStringLiteral("stems");
    for (int round = 0; round < 6; ++round) {
        const QString other = way.isEmpty() ? QStringLiteral("stems") : QString();
        const QString at = QStringLiteral("round %1").arg(round);
        QVERIFY2(m_dialog->editSong(projectPath), qPrintable(at));
        const QString before = m_dialog->editor()->instrumental();
        emit m_dialog->editor()->remakeMusicRequested(other.isEmpty() ? QStringLiteral("difference") : other);
        QVERIFY2(!m_dialog->isRemakingMusic(), qPrintable(at));  // kept: at once
        QCOMPARE(m_dialog->project().instrumentalMethod, other);
        QCOMPARE(mp3Audio(readAll(m_dialog->editor()->instrumental())), music.value(other));
        for (int i = 0; i < 3; ++i) {
            m_dialog->editor()->undoStack()->undo();
            QCOMPARE(m_dialog->editor()->instrumental(), before);
            QCOMPARE(m_dialog->project().instrumentalMethod, way);
            m_dialog->editor()->undoStack()->redo();
            QCOMPARE(m_dialog->project().instrumentalMethod, other);
        }
        if (round % 3 == 2) {
            // Left without saving: nothing changes.
            m_answer = QMessageBox::Discard;
            QTest::mouseClick(m_dialog->backButton(), Qt::LeftButton);
        } else {
            if (round % 3 == 1) {
                // The program stops with the change unsaved; brought back.
                m_dialog->autosaveNow();
                QVERIFY(QFile::exists(m_dialog->autosavePath(projectPath)));
                m_dialog.reset();
                m_dialog = std::make_unique<SongMakerDialog>(m_context);
                m_answer = QMessageBox::Yes;
                QVERIFY2(m_dialog->editSong(projectPath), qPrintable(at));
                QCOMPARE(m_dialog->project().instrumentalMethod, other);
                QCOMPARE(mp3Audio(readAll(m_dialog->editor()->instrumental())), music.value(other));
            }
            CLICK_SAVE(m_dialog);
            way = other;
        }
        QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Songs);
        QVERIFY(loadProject(projectPath, &saved, nullptr));
        QCOMPARE(saved.instrumentalMethod, way);
        QCOMPARE(mp3Audio(readAll(song.filePath(saved.instrumentalFile))), music.value(way));
        QCOMPARE(saved.lyrics.lines.size(), lines.size());
        for (int i = 0; i < lines.size(); ++i) {
            QCOMPARE(saved.lyrics.lines[i].startMs, lines[i].startMs);
            QCOMPARE(saved.lyrics.lines[i].endMs, lines[i].endMs);
        }
        const QString keptWay = way.isEmpty() ? QStringLiteral("stems") : QString();
        QCOMPARE(keptMethods(data, recording), QStringList{keptWay});
        QCOMPARE(readAll(keptMusic(data, recording, keptWay)), music.value(keptWay));
        QCOMPARE(keptFolder.entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden).size(), 1);
        lyrics::ModernLyrics modern;
        QString why;
        QVERIFY2(lyrics::loadFor(song.filePath(playedMp3File(saved)), &modern, &why), qPrintable(why));
        QCOMPARE(modern.introMs, lyrics::kFksIntroMs);
        QCOMPARE(modern.lines[0].startMs, lines[0].startMs + kMp3LyricsOffsetMs + lyrics::kFksIntroMs);
        QVERIFY(resolveSongPair(song.filePath(playedMp3File(saved))).pair.isValid());
        QVERIFY(!QFile::exists(m_dialog->autosavePath(projectPath)));
        QVERIFY(QDir(m_dialog->workFolder()).entryList({QStringLiteral("remake-*")}, QDir::Dirs).isEmpty());
    }
}

void TestSongMakerDialog::theEditorFitsALaptopScreen()
{
    makeSong(QStringLiteral("Small Screen"), QStringLiteral("a little tune\nanother line of it\nand one more"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    const QString snapshots = qEnvironmentVariable("FKS_SNAPSHOT_DIR");
    SongEditor* editor = m_dialog->editor();
    for (const int percent : {80, 100, 125, 150}) {
        theme::setScalePercent(percent);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::ApplicationFontChange);
        QCoreApplication::processEvents();
        const QString at = QStringLiteral("at %1%").arg(percent);
        // A 1366x768 laptop, with room for the taskbar and title bar.
        const QSize least = m_dialog->minimumSizeHint().expandedTo(m_dialog->minimumSize());
        QVERIFY2(least.width() <= 1366 && least.height() <= 705,
                 qPrintable(at + QStringLiteral(" %1x%2").arg(least.width()).arg(least.height())));
        m_dialog->resize(1366, 705);
        QCoreApplication::processEvents();
        // Everything is there without scrolling.
        QWidget* page = editor->parentWidget();
        QVERIFY2(page->height() <= page->parentWidget()->height(),
                 qPrintable(at + QStringLiteral(" page %1, room %2").arg(page->height()).arg(page->parentWidget()->height())));
        // Nor sideways (a row of buttons too wide brings a scroll bar that
        // takes height: Windows CI, 150 %).
        const auto* scroll = qobject_cast<const QScrollArea*>(page->parentWidget()->parentWidget());
        QVERIFY(scroll);
        QVERIFY2(!scroll->horizontalScrollBar()->isVisible(),
                 qPrintable(at + QStringLiteral(" needs %1 of %2 wide").arg(page->minimumSizeHint().width())
                                     .arg(page->parentWidget()->width())));
        for (QWidget* w : std::initializer_list<QWidget*>{editor->playButton(), editor->timeline(), editor->lineTable(),
                                                          editor->preview(), m_dialog->saveButton(),
                                                          m_dialog->finishAndPushButton()}) {
            QVERIFY2(w->isVisible() && w->width() > 0 && w->height() > 0, qPrintable(at + QLatin1Char(' ') + w->objectName()));
        }
        QVERIFY2(editor->timeline()->height() >= editor->timeline()->sizeHint().height(), qPrintable(at));
        QVERIFY2(editor->lineTable()->height() >= theme::px(60), qPrintable(at));
        if (!snapshots.isEmpty())
            m_dialog->grab().save(QDir(snapshots).filePath(QStringLiteral("review-1366x705-%1.png").arg(percent)));
    }
    theme::setScalePercent(100);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::ApplicationFontChange);
    QCoreApplication::processEvents();
}

void TestSongMakerDialog::theCleanestMusicIsMadeWhenTheEngineCan()
{
    // An engine without the RoFormer weights: the first way, and asking for
    // the cleanest says what to do.
    makeSong(QStringLiteral("Clean"), QStringLiteral("a little tune"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    QVERIFY(m_dialog->project().instrumentalMethod.isEmpty());
    emit m_dialog->editor()->remakeMusicRequested(QStringLiteral("ensemble"));
    QVERIFY(m_dialog->project().instrumentalMethod.isEmpty());
    QVERIFY(!m_dialog->isRemakingMusic());

    // With them: new songs are made the cleanest way, said in the project;
    // the other ways can still be chosen (undoably).
    const QString engine = QDir(m_data->path()).filePath(QStringLiteral("maker-engine"));
    QFile json(QDir(engine).filePath(QStringLiteral("engine.json")));
    QVERIFY(json.open(QIODevice::ReadOnly));
    QByteArray text = json.readAll();
    json.close();
    text.replace("\"vadModel\"", "\"roformerModel\":\"roformer.ckpt\",\"vadModel\"");
    QVERIFY(json.open(QIODevice::WriteOnly | QIODevice::Truncate));
    json.write(text);
    json.close();
    touch(QDir(engine).filePath(QStringLiteral("roformer.ckpt")));
    m_answer = QMessageBox::Discard;  // leave the first song unsaved
    QTest::mouseClick(m_dialog->backButton(), Qt::LeftButton);
    QTRY_COMPARE(m_dialog->page(), SongMakerDialog::Page::Songs);
    makeSong(QStringLiteral("Cleaner"), QStringLiteral("a little tune"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    QCOMPARE(m_dialog->project().instrumentalMethod, QStringLiteral("ensemble"));
    QVERIFY(m_dialog->project().separationModel.contains(QStringLiteral("RoFormer")));
    const QString cleanest = m_dialog->editor()->instrumental();
    emit m_dialog->editor()->remakeMusicRequested(QStringLiteral("difference"));
    QTRY_VERIFY_WITH_TIMEOUT(m_dialog->project().instrumentalMethod.isEmpty(), 30000);
    QVERIFY(m_dialog->editor()->instrumental() != cleanest);
    m_dialog->editor()->undoStack()->undo();
    QCOMPARE(m_dialog->project().instrumentalMethod, QStringLiteral("ensemble"));
    QCOMPARE(m_dialog->editor()->instrumental(), cleanest);
    CLICK_SAVE(m_dialog);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Songs);
    KaraokeProject saved;
    QVERIFY(loadProject(m_dialog->songList()->item(0)->data(Qt::UserRole).toString(), &saved, nullptr));
    QCOMPARE(saved.instrumentalMethod, QStringLiteral("ensemble"));
}

void TestSongMakerDialog::olderRecordingsIsChosenFirstOrAfter()
{
    // The ways offered for a new song: the usual two first (Combined, the
    // default), the others under More Methods.
    QTest::mouseClick(m_dialog->newSongButton(), Qt::LeftButton);
    QComboBox* box = m_dialog->newMusicMethod();
    QCOMPARE(box->currentIndex(), 0);
    QCOMPARE(box->itemData(0).toString(), QStringLiteral("ensemble"));
    QCOMPARE(box->itemText(0), QStringLiteral("Combined (Two AI Models)"));
    QCOMPARE(box->itemData(1).toString(), QStringLiteral("roformer"));
    QCOMPARE(box->itemText(1), QStringLiteral("Older Recordings (RoFormer)"));
    for (const QString& more : {QStringLiteral("difference"), QStringLiteral("stems")}) {
        QVERIFY(box->findData(more) > 1);
        QVERIFY(box->itemText(box->findData(more)).startsWith(QStringLiteral("More Methods: ")));
    }
    QTest::mouseClick(m_dialog->newSongButton(), Qt::LeftButton);  // (Back is not needed: the page is reset)

    // An engine set up before RoFormer alone: a song made Combined (as
    // before); asking for Older Recordings, first or after, says what to do
    // and changes nothing.
    installFakeRoformerEngine(m_data->path(), {});
    makeSong(QStringLiteral("Combined First"), QStringLiteral("a little tune"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    QCOMPARE(m_dialog->project().instrumentalMethod, QStringLiteral("ensemble"));
    QCOMPARE(m_dialog->editor()->musicMethodTextForTesting(), QStringLiteral("Vocal removal: Combined (Two AI Models)"));
    emit m_dialog->editor()->remakeMusicRequested(QStringLiteral("roformer"));
    QVERIFY(!m_dialog->isRemakingMusic());
    QCOMPARE(m_dialog->project().instrumentalMethod, QStringLiteral("ensemble"));
    QVERIFY2(m_dialog->statusLabel()->text().contains(QStringLiteral("setting up again")),
             qPrintable(m_dialog->statusLabel()->text()));
    m_answer = QMessageBox::Discard;
    QTest::mouseClick(m_dialog->backButton(), Qt::LeftButton);
    QTRY_COMPARE(m_dialog->page(), SongMakerDialog::Page::Songs);
    QTest::mouseClick(m_dialog->newSongButton(), Qt::LeftButton);
    m_dialog->setMusicFile(m_song);
    m_dialog->titleEdit()->setText(QStringLiteral("Older"));
    m_dialog->lyricsEdit()->setPlainText(QStringLiteral("a little tune"));
    box->setCurrentIndex(box->findData(QStringLiteral("roformer")));
    QTest::mouseClick(m_dialog->startButton(), Qt::LeftButton);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::New);
    QVERIFY2(m_dialog->statusLabel()->text().contains(QStringLiteral("Older Recordings (RoFormer)")),
             qPrintable(m_dialog->statusLabel()->text()));

    // An engine that can: made that way from the start, said in the project
    // and shown in the editor.
    installFakeRoformerEngine(m_data->path(), R"(["difference","stems","ensemble","roformer"])");
    QTest::mouseClick(m_dialog->startButton(), Qt::LeftButton);
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    SongEditor* editor = m_dialog->editor();
    QCOMPARE(m_dialog->project().instrumentalMethod, QStringLiteral("roformer"));
    QVERIFY(m_dialog->project().separationModel.startsWith(QStringLiteral("Mel-Band RoFormer")));
    QCOMPARE(editor->musicMethodTextForTesting(), QStringLiteral("Vocal removal: Older Recordings (RoFormer)"));
    const QString older = editor->instrumental();
    const QByteArray olderMusic = mp3Audio(readAll(older));
    QVERIFY(!olderMusic.isEmpty());
    const double olderLoudness = m_dialog->project().level.loudnessDb;
    // Checked by hand: kept through every change of music.
    QVERIFY(editor->edit(QStringLiteral("Placed by hand"), [](KaraokeProject& p) {
        LyricLine& line = p.lyrics.lines[0];
        line.manual = true;
        line.startMs += 120;
        line.endMs += 120;
        for (TimedWord& word : line.words) {
            word.startMs += 120;
            word.endMs += 120;
        }
        return true;
    }));
    const QList<qint64> times = timesOf(m_dialog->project().lyrics.lines);

    // Combined after it (Again > Make the Music Again): the times are kept;
    // the menu ticks the way in use and says Older Recordings is ready.
    emit editor->remakeMusicRequested(QStringLiteral("ensemble"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->project().instrumentalMethod, QStringLiteral("ensemble"), 30000);
    QCOMPARE(timesOf(m_dialog->project().lyrics.lines), times);
    QVERIFY(m_dialog->project().level.loudnessDb > olderLoudness + 9.0);
    QCOMPARE(editor->musicMethodTextForTesting(), QStringLiteral("Vocal removal: Combined (Two AI Models)"));
    emit editor->remakeMenuForTesting()->aboutToShow();
    QCOMPARE(editor->remakeActionsForTesting().size(), 4);
    for (QAction* action : editor->remakeActionsForTesting()) {
        const QString method = action->data().toString();
        QCOMPARE(action->isChecked(), method == QStringLiteral("ensemble"));
        QCOMPARE(action->text().contains(QStringLiteral("Ready")), method == QStringLiteral("roformer"));
    }
    // One of More Methods in use: More Methods says so.
    emit editor->remakeMusicRequested(QStringLiteral("stems"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->project().instrumentalMethod, QStringLiteral("stems"), 30000);
    emit editor->remakeMenuForTesting()->aboutToShow();
    auto* more = editor->remakeMenuForTesting()->findChild<QMenu*>(QStringLiteral("editorMoreMethods"));
    QVERIFY(more);
    QCOMPARE(more->title(), QStringLiteral("More Methods (In Use)"));
    QCOMPARE(editor->musicMethodTextForTesting(),
             QStringLiteral("Vocal removal: The Model's Own Instruments (Demucs)"));

    // Back to Older Recordings: at once (it was kept), the same music.
    emit editor->remakeMusicRequested(QStringLiteral("roformer"));
    QVERIFY(!m_dialog->isRemakingMusic());
    QCOMPARE(m_dialog->project().instrumentalMethod, QStringLiteral("roformer"));
    QCOMPARE(editor->instrumental(), older);
    QCOMPARE(timesOf(m_dialog->project().lyrics.lines), times);
    emit editor->remakeMenuForTesting()->aboutToShow();
    QCOMPARE(more->title(), QStringLiteral("More Methods"));

    // Saved, and opened again: that way, with the same times; the other ways
    // are still ready.
    CLICK_SAVE(m_dialog);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Songs);
    const QString projectPath = m_dialog->songList()->item(0)->data(Qt::UserRole).toString();
    KaraokeProject saved;
    QVERIFY(loadProject(projectPath, &saved, nullptr));
    QCOMPARE(saved.instrumentalMethod, QStringLiteral("roformer"));
    QCOMPARE(timesOf(saved.lyrics.lines), times);
    QVERIFY(m_dialog->editSong(projectPath));
    QCOMPARE(m_dialog->project().instrumentalMethod, QStringLiteral("roformer"));
    QCOMPARE(m_dialog->editor()->musicMethodTextForTesting(),
             QStringLiteral("Vocal removal: Older Recordings (RoFormer)"));
    emit m_dialog->editor()->remakeMenuForTesting()->aboutToShow();
    for (QAction* action : m_dialog->editor()->remakeActionsForTesting()) {
        const QString method = action->data().toString();
        QCOMPARE(action->isChecked(), method == QStringLiteral("roformer"));
        QCOMPARE(action->text().contains(QStringLiteral("Ready")),
                 method == QStringLiteral("ensemble") || method == QStringLiteral("stems"));
    }

    // Saved Combined instead: the song's Older Recordings music is kept
    // first, and is there, unchanged, at once, when the song is opened again.
    emit m_dialog->editor()->remakeMusicRequested(QStringLiteral("ensemble"));
    QVERIFY(!m_dialog->isRemakingMusic());
    QCOMPARE(m_dialog->project().instrumentalMethod, QStringLiteral("ensemble"));
    CLICK_SAVE(m_dialog);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Songs);
    QVERIFY(loadProject(projectPath, &saved, nullptr));
    QCOMPARE(saved.instrumentalMethod, QStringLiteral("ensemble"));
    QCOMPARE(timesOf(saved.lyrics.lines), times);
    QCOMPARE(mp3Audio(readAll(keptMusic(m_data->path(), saved.sourceSha256, QStringLiteral("roformer")))), olderMusic);
    QVERIFY(m_dialog->editSong(projectPath));
    emit m_dialog->editor()->remakeMusicRequested(QStringLiteral("roformer"));
    QVERIFY(!m_dialog->isRemakingMusic());
    QCOMPARE(m_dialog->project().instrumentalMethod, QStringLiteral("roformer"));
    QVERIFY(m_dialog->editor()->instrumental().startsWith(keptMusicRoot(m_data->path())));
    QCOMPARE(mp3Audio(readAll(m_dialog->editor()->instrumental())), olderMusic);
    QCOMPARE(m_dialog->editor()->musicMethodTextForTesting(),
             QStringLiteral("Vocal removal: Older Recordings (RoFormer)"));
    QCOMPARE(timesOf(m_dialog->project().lyrics.lines), times);
}

void TestSongMakerDialog::theMusicCanBeMadeAgainTheOtherWay()
{
    makeSong(QStringLiteral("Again"), QStringLiteral("a little tune"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    SongEditor* editor = m_dialog->editor();
    const QString first = editor->instrumental();
    QVERIFY(QFile::exists(first));
    const QByteArray firstMusic = mp3Audio(readAll(first));
    QVERIFY(!firstMusic.isEmpty());
    // The voice alone can be listened to; the music's level was measured.
    QVERIFY(editor->recordingChoice()->findText(QStringLiteral("The voice alone")) >= 0);
    QVERIFY(m_dialog->project().level.measured);
    QVERIFY(m_dialog->project().instrumentalMethod.isEmpty());

    // What was said of the first music's sound is not taken for the other's.
    QVERIFY(editor->edit(QStringLiteral("Sound is right"), [](KaraokeProject& p) {
        p.checked << QStringLiteral("sound");
        return true;
    }));
    // Made again the other way (only the music: the words are kept).
    const auto lines = m_dialog->project().lyrics.lines;
    emit editor->remakeMusicRequested(QStringLiteral("stems"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->project().instrumentalMethod, QStringLiteral("stems"), 30000);
    QVERIFY(!m_dialog->project().checked.contains(QStringLiteral("sound")));
    const QString other = editor->instrumental();
    QVERIFY(other != first);
    QVERIFY(QFile::exists(other));
    QVERIFY(m_dialog->project().separationModel.contains(QStringLiteral("model's own")));
    QCOMPARE(m_dialog->project().lyrics.lines.size(), lines.size());
    QCOMPARE(m_dialog->project().lyrics.lines[0].startMs, lines[0].startMs);
    // Undo goes back to the first music, redo to the other.
    editor->undoStack()->undo();
    QVERIFY(m_dialog->project().instrumentalMethod.isEmpty());
    QVERIFY(m_dialog->project().checked.contains(QStringLiteral("sound")));
    QCOMPARE(editor->instrumental(), first);
    editor->undoStack()->redo();
    QCOMPARE(editor->instrumental(), other);
    // Asked again: back to the first way at once (nothing made again).
    emit editor->remakeMusicRequested(QStringLiteral("difference"));
    QVERIFY(m_dialog->project().instrumentalMethod.isEmpty());
    QCOMPARE(editor->instrumental(), first);
    editor->undoStack()->undo();
    QCOMPARE(editor->instrumental(), other);

    // The music it was first made with cannot be kept (something is in the
    // way): nothing is saved, and it says so.
    const QByteArray recordingSha = m_dialog->project().sourceSha256;
    const QString keptHere =
        QDir(keptMusicRoot(m_data->path())).filePath(QString::fromLatin1(recordingSha.toHex()));
    QCOMPARE(keptMethods(m_data->path(), recordingSha), QStringList{QStringLiteral("stems")});  // kept when made
    forgetKeptMusic(m_data->path(), recordingSha, QStringLiteral("stems"));  // (still in the work folder)
    QVERIFY(!QFileInfo::exists(keptHere));
    QVERIFY(testmedia::writeFile(keptHere, "in the way"));
    CLICK_SAVE(m_dialog);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Review);
    QVERIFY2(m_dialog->statusLabel()->text().contains(QStringLiteral("could not be kept")),
             qPrintable(m_dialog->statusLabel()->text()));
    QVERIFY(QDir(m_dialog->songsFolder()).entryList(QDir::Dirs | QDir::NoDotAndDotDot).isEmpty());
    QVERIFY(QFile::remove(keptHere));
    // Kept music gone while the song is open is not taken for there.
    QVERIFY(!m_dialog->editor()->instrumental().isEmpty());

    // Saved with the music made the other way, and its voice.
    CLICK_SAVE(m_dialog);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Songs);
    const QString projectPath = m_dialog->songList()->item(0)->data(Qt::UserRole).toString();
    KaraokeProject saved;
    QVERIFY(loadProject(projectPath, &saved, nullptr));
    QCOMPARE(saved.instrumentalMethod, QStringLiteral("stems"));
    QVERIFY(QFile::exists(QFileInfo(projectPath).dir().filePath(saved.voiceFile)));
    QVERIFY(saved.level.measured);
    // The first way's music is kept (exactly as made) to be chosen again;
    // the music the song uses is its own, not kept twice.
    const QString data = m_data->path();
    QCOMPARE(keptMethods(data, saved.sourceSha256), QStringList{QString()});
    QCOMPARE(readAll(keptMusic(data, saved.sourceSha256, QString())), firstMusic);
    const QByteArray stemsMusic = mp3Audio(readAll(QFileInfo(projectPath).dir().filePath(saved.instrumentalFile)));

    // A saved song, opened again: the first way is ready (said in the menu),
    // and chosen at once, nothing made again; saved, the music it had is
    // kept in its turn.
    QVERIFY(m_dialog->editSong(projectPath));
    const QString songMusic = m_dialog->editor()->instrumental();
    QMenu* menu = m_dialog->editor()->remakeMenuForTesting();
    emit menu->aboutToShow();
    for (QAction* action : m_dialog->editor()->remakeActionsForTesting()) {
        const QString method = action->data().toString();
        QCOMPARE(action->isChecked(), method == QStringLiteral("stems"));
        QCOMPARE(action->text().contains(QStringLiteral("Ready")), method == QStringLiteral("difference"));
    }
    emit m_dialog->editor()->remakeMusicRequested(QStringLiteral("difference"));
    QVERIFY(!m_dialog->isRemakingMusic());
    QVERIFY(m_dialog->project().instrumentalMethod.isEmpty());
    QVERIFY(m_dialog->editor()->instrumental() != songMusic);
    QVERIFY(m_dialog->editor()->instrumental().startsWith(keptMusicRoot(data)));
    QVERIFY(m_dialog->project().level.measured);
    m_dialog->editor()->undoStack()->undo();  // and back, undoably
    QCOMPARE(m_dialog->editor()->instrumental(), songMusic);
    m_dialog->editor()->undoStack()->redo();
    CLICK_SAVE(m_dialog);
    QVERIFY(loadProject(projectPath, &saved, nullptr));
    QVERIFY(saved.instrumentalMethod.isEmpty());
    QCOMPARE(mp3Audio(readAll(QFileInfo(projectPath).dir().filePath(saved.instrumentalFile))), firstMusic);
    QVERIFY(resolveSongPair(QFileInfo(projectPath).dir().filePath(playedMp3File(saved))).pair.isValid());
    QVERIFY(QDir(m_dialog->workFolder()).entryList({QStringLiteral("remake-*")}, QDir::Dirs).isEmpty());
    QCOMPARE(keptMethods(data, saved.sourceSha256), QStringList{QStringLiteral("stems")});
    QCOMPARE(readAll(keptMusic(data, saved.sourceSha256, QStringLiteral("stems"))), stemsMusic);
    // Kept music that is not whole is not used.
    const QString keptStems = keptMusic(data, saved.sourceSha256, QStringLiteral("stems"));
    QFile cut(keptStems);
    QVERIFY(cut.open(QIODevice::ReadWrite));
    QVERIFY(cut.resize(cut.size() / 2));
    cut.close();
    QVERIFY(keptMusic(data, saved.sourceSha256, QStringLiteral("stems")).isEmpty());
    forgetKeptMusic(data, saved.sourceSha256, QStringLiteral("stems"));
    QVERIFY(keptMethods(data, saved.sourceSha256).isEmpty());
    QVERIFY(!QFileInfo::exists(QDir(keptMusicRoot(data)).filePath(QString::fromLatin1(saved.sourceSha256.toHex()))));
    // Started and left (nothing kept to choose at once): the work goes,
    // nothing is changed.
    QVERIFY(m_dialog->editSong(projectPath));
    emit m_dialog->editor()->remakeMusicRequested(QStringLiteral("stems"));
    QTest::mouseClick(m_dialog->backButton(), Qt::LeftButton);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Songs);
    QVERIFY(QDir(m_dialog->workFolder()).entryList({QStringLiteral("remake-*")}, QDir::Dirs).isEmpty());
    QVERIFY(loadProject(projectPath, &saved, nullptr));
    QVERIFY(saved.instrumentalMethod.isEmpty());
}

// The whole way, as the owner does it: made, corrected by hand, saved,
// opened again (the correction is still there), exported as three files,
// and played by Frankie's player with its modern lyrics where they were put.
void TestSongMakerDialog::aSongGoesAllTheWayFromMakingToPlaying()
{
    makeSong(QStringLiteral("All The Way"), QStringLiteral("a little tune"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    SongEditor* editor = m_dialog->editor();
    const qint64 made = m_dialog->project().lyrics.lines[0].startMs;
    QVERIFY(made >= 0);
    // Corrected: the line put 0.4 s later, and its part named.
    QVERIFY(editor->edit(QStringLiteral("Move"), [made](KaraokeProject& p) { return moveLine(p.lyrics, 0, made + 400); }));
    QVERIFY(editor->nameSection(0, QStringLiteral("Verse")));
    const qint64 corrected = m_dialog->project().lyrics.lines[0].startMs;
    QCOMPARE(corrected, made + 400);
    CLICK_SAVE(m_dialog);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Songs);
    const QString projectPath = m_dialog->songList()->item(0)->data(Qt::UserRole).toString();

    // Opened again: the hand work is there, and kept as hand work.
    QVERIFY(m_dialog->editSong(projectPath));
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Review);
    QCOMPARE(m_dialog->project().lyrics.lines[0].startMs, corrected);
    QVERIFY(m_dialog->project().lyrics.lines[0].manual);
    QCOMPARE(m_dialog->project().lyrics.lines[0].section, QStringLiteral("Verse"));
    QTest::mouseClick(m_dialog->backButton(), Qt::LeftButton);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Songs);

    // Exported: the MP3, the CD+G and the modern lyrics, matching.
    QTemporaryDir drive;
    const QString summary = m_dialog->exportTo({projectPath}, drive.path());
    QVERIFY2(summary.startsWith(QStringLiteral("1 song(s)")), qPrintable(summary));
    const QString mp3 = drive.filePath(QStringLiteral("Test Band - All The Way.mp3"));
    QVERIFY(QFile::exists(drive.filePath(QStringLiteral("Test Band - All The Way.cdg"))));
    QVERIFY(QFile::exists(drive.filePath(QStringLiteral("Test Band - All The Way.fkslyrics"))));
    const SongPairResult pair = resolveSongPair(mp3);
    QVERIFY2(pair.pair.isValid(), qPrintable(pair.error));

    // Played as on Frankie's laptop: the modern lyrics are shown, the line
    // where it was put (in the MP3's own time), on the audio's clock.
    KaraokePlayer player(nullptr, QStringLiteral("fakesink"));
    QString failure;
    connect(&player, &KaraokePlayer::errorOccurred, this, [&failure](const QString& m) { failure = m; });
    QVERIFY(player.load(pair.pair));
    player.play();
    QTRY_VERIFY_WITH_TIMEOUT(player.positionMs() >= 1500, 15000);
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    const auto modern = player.modernLyrics();
    QVERIFY(modern);
    QCOMPARE(modern->lines.size(), 1);
    QCOMPARE(modern->lines[0].startMs, corrected + kMp3LyricsOffsetMs + lyrics::kFksIntroMs);  // with the FKS opening
    player.stop();
}

// The words are given by the user: the first thing on the page; letting the
// computer write them is an advanced choice, hidden until asked for.
void TestSongMakerDialog::theWordsGivenAreTheFirstChoice()
{
    QTest::mouseClick(m_dialog->newSongButton(), Qt::LeftButton);
    QVERIFY(m_dialog->lyricsEdit()->isVisibleTo(m_dialog.get()));
    QVERIFY(m_dialog->lyricsEdit()->isEnabled());
    QVERIFY(!m_dialog->listenChoice()->isVisibleTo(m_dialog.get()));
    QVERIFY(!m_dialog->listenChoice()->isChecked());
    m_dialog->advancedButton()->click();
    QVERIFY(m_dialog->listenChoice()->isVisibleTo(m_dialog.get()));
    m_dialog->listenChoice()->setChecked(true);
    QVERIFY(!m_dialog->lyricsEdit()->isEnabled());
    // Hidden again: back to the words given.
    m_dialog->advancedButton()->click();
    QVERIFY(!m_dialog->listenChoice()->isChecked());
    QVERIFY(m_dialog->lyricsEdit()->isEnabled());
    // Words from a file (any repeat kept, exactly as written).
    const QString file = m_media.filePath(QStringLiteral("words.txt"));
    testmedia::writeFile(file, QByteArray("[Chorus]\nA Little Tune\nA Little Tune\n"));
    QVERIFY(m_dialog->loadWordsFile(file));
    QCOMPARE(m_dialog->lyricsEdit()->toPlainText(), QStringLiteral("[Chorus]\nA Little Tune\nA Little Tune\n"));
    QVERIFY(!m_dialog->loadWordsFile(m_media.filePath(QStringLiteral("missing.txt"))));
    // The page fits a 1366x768 laptop at every text size, the advanced
    // choice open.
    m_dialog->advancedButton()->click();
    const QString snapshots = qEnvironmentVariable("FKS_SNAPSHOT_DIR");
    for (const int percent : {80, 100, 125, 150}) {
        theme::setScalePercent(percent);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::ApplicationFontChange);
        QCoreApplication::processEvents();
        const QString at = QStringLiteral("at %1%").arg(percent);
        const QSize least = m_dialog->minimumSizeHint().expandedTo(m_dialog->minimumSize());
        QVERIFY2(least.width() <= 1366 && least.height() <= 705,
                 qPrintable(at + QStringLiteral(" %1x%2").arg(least.width()).arg(least.height())));
        m_dialog->resize(1366, 705);
        QCoreApplication::processEvents();
        for (QWidget* w : std::initializer_list<QWidget*>{m_dialog->lyricsEdit(), m_dialog->listenChoice(),
                                                          m_dialog->wordsFileButton(), m_dialog->startButton()})
            QVERIFY2(w->isVisible() && w->width() > 0 && w->height() > 0, qPrintable(at));
        QVERIFY2(m_dialog->lyricsEdit()->height() >= theme::px(80), qPrintable(at));
        if (!snapshots.isEmpty())
            m_dialog->grab().save(QDir(snapshots).filePath(QStringLiteral("new-1366x705-%1.png").arg(percent)));
    }
    theme::setScalePercent(100);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::ApplicationFontChange);
    QCoreApplication::processEvents();
    m_dialog->advancedButton()->click();
    // Nothing to time: refused before anything is made.
    m_dialog->lyricsEdit()->clear();
    m_dialog->setMusicFile(m_song);
    QTest::mouseClick(m_dialog->startButton(), Qt::LeftButton);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::New);
    QVERIFY(m_dialog->statusLabel()->text().contains(QStringLiteral("words")));
}

// Regression: the listening heard "Jack", a word that is not sung (in the
// middle of the line and after it). The words given are the song: "Jack" is
// never in its lines, in what is saved, or in what Frankie's laptop shows,
// even when the words are timed again. (Letting the computer write the words,
// the advanced choice, does take it: the engine really did hear it.)
void TestSongMakerDialog::aWordHeardButNotGivenNeverReachesTheSong()
{
    qputenv("FKS_FAKE_ENGINE", "hallucinate");
    makeSong(QStringLiteral("Tune Only"), QStringLiteral("a little tune"));
    // What is typed after making started is not the song's either.
    m_dialog->lyricsEdit()->setPlainText(QStringLiteral("Jack"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    const auto words = [](const KaraokeProject& p) { return wordsOf(p.lyrics.lines); };
    const QStringList given = {QStringLiteral("a"), QStringLiteral("little"), QStringLiteral("tune"),
                               QStringLiteral("\n")};
    QCOMPARE(words(m_dialog->project()), given);
    QVERIFY(m_dialog->project().lyrics.lines[0].startMs >= 0);  // timed from what was heard
    bool heardJack = false;
    for (const HeardWord& h : m_dialog->project().heard)
        heardJack = heardJack || h.text.contains(QLatin1String("Jack"));
    QVERIFY(heardJack);  // kept to time the words again, never shown
    m_dialog->editor()->timeWordsAgain();  // whatever it finds, only times change
    QCOMPARE(words(m_dialog->project()), given);
    QVERIFY(!m_dialog->lineTable()->item(0, 1)->text().contains(QLatin1String("Jack")));

    CLICK_SAVE(m_dialog);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Songs);
    const QString projectPath = m_dialog->songList()->item(0)->data(Qt::UserRole).toString();
    KaraokeProject saved;
    QVERIFY(loadProject(projectPath, &saved, nullptr));
    QCOMPARE(words(saved), given);
    QTemporaryDir drive;
    m_dialog->exportTo({projectPath}, drive.path());
    lyrics::ModernLyrics modern;
    QString why;
    QVERIFY2(lyrics::loadFor(drive.filePath(QStringLiteral("Test Band - Tune Only.mp3")), &modern, &why), qPrintable(why));
    QStringList shown;
    for (const lyrics::Line& line : modern.lines) {
        for (const lyrics::Word& w : line.words)
            shown << w.text;
    }
    QCOMPARE(shown, QStringList({QStringLiteral("a"), QStringLiteral("little"), QStringLiteral("tune")}));
    QVERIFY(!readAll(drive.filePath(QStringLiteral("Test Band - Tune Only.fkslyrics"))).contains("Jack"));

    // The advanced choice (the computer writes the words) does take what it
    // heard, which is why it is advanced and asks for every line to be checked.
    makeSong(QStringLiteral("Written By Ear"), QString());
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    QVERIFY(words(m_dialog->project()).contains(QStringLiteral("Jack")));
    QVERIFY(m_dialog->project().transcriptionModel.contains(QStringLiteral("draft")));
}

// The first listening heard only the first line (as speech detection can
// miss sung passages): where the voice went on, it is listened to again on
// its own, and the second line is timed from that.
void TestSongMakerDialog::singingMissedIsListenedToAgain()
{
    qputenv("FKS_FAKE_PART_WORDS", "sing:500:800,it:800:1000,again:1000:1500");
    makeSong(QStringLiteral("Heard Again"), QStringLiteral("a little tune\nsing it again"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    const auto& lines = m_dialog->project().lyrics.lines;
    QCOMPARE(lines.size(), 2);
    QCOMPARE(lines[0].startMs, qint64(1000));
    QVERIFY2(lines[1].startMs > lines[0].startMs && lines[1].startMs < 4500, qPrintable(QString::number(lines[1].startMs)));
    QVERIFY(!lines[1].manual);
    QCOMPARE(wordsOf(lines), wordsOf(linesFromText(QStringLiteral("a little tune\nsing it again"))));
    QVERIFY(m_dialog->project().uncertainLines.isEmpty());
    QVERIFY2(m_dialog->reviewHintLabel()->text().contains(QStringLiteral("All 2 lines have a time")),
             qPrintable(m_dialog->reviewHintLabel()->text()));
    QVERIFY(!m_dialog->goToCheckButton()->isVisibleTo(m_dialog.get()));
}

// Listening again failed: the song is still made, the lines not heard are
// left without a time (never guessed), and the window says what to do.
void TestSongMakerDialog::whenListeningAgainFailsTheLinesWaitForTheUser()
{
    qputenv("FKS_FAKE_PART_WORDS", "error");
    makeSong(QStringLiteral("Not Heard Again"), QStringLiteral("a little tune\nsing it again"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    QCOMPARE(m_dialog->project().lyrics.lines[1].startMs, qint64(-1));
    const QString hint = m_dialog->reviewHintLabel()->text();
    QVERIFY2(hint.contains(QStringLiteral("1 of 2 lines have a time; 1 still need one")), qPrintable(hint));
    QVERIFY(hint.contains(QStringLiteral("Starts Here")));
    QVERIFY(hint.contains(QStringLiteral("Time the Words of the Lines Placed by Hand")));
    // Straight to the line without a time.
    QVERIFY(m_dialog->goToCheckButton()->isVisibleTo(m_dialog.get()));
    QVERIFY(m_dialog->goToCheckButton()->text().contains(QStringLiteral("Without a Time")));
    m_dialog->editor()->setCurrentLine(0);
    QTest::mouseClick(m_dialog->goToCheckButton(), Qt::LeftButton);
    QCOMPARE(m_dialog->editor()->currentLine(), 1);
}

// The owner's way: a line not heard is placed by hand, then its words are
// timed by listening from that start. The start stays exactly; the words
// follow the singing; it is one undoable step; it is saved, opened again,
// and exported in the MP3's own time in both kinds of lyrics.
void TestSongMakerDialog::wordsOfAPlacedLineAreTimedKeptAndExported()
{
    qputenv("FKS_FAKE_PART_WORDS", "error");
    makeSong(QStringLiteral("Placed By Hand"), QStringLiteral("a little tune\nsing it again"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    m_dialog->lineTable()->item(1, 0)->setText(QStringLiteral("0:03"));
    QCOMPARE(m_dialog->project().lyrics.lines[1].startMs, qint64(3000));
    QVERIFY(wordsNeedTiming(m_dialog->project().lyrics.lines[1]));
    QVERIFY(m_dialog->reviewHintLabel()->text().contains(QStringLiteral("only spread out evenly")));
    const KaraokeProject placed = m_dialog->project();

    // Heard (in the part's own time; the part starts 0.6 s before the line).
    qputenv("FKS_FAKE_PART_WORDS", "sing:600:900,it:900:1100,again:1300:1800");
    QVERIFY(m_dialog->editor()->timeWordsOfPlacedLines());
    QVERIFY(m_dialog->timingWords());
    QTRY_VERIFY_WITH_TIMEOUT(!m_dialog->timingWords(), 30000);
    const LyricLine line = m_dialog->project().lyrics.lines[1];
    QCOMPARE(line.startMs, qint64(3000));  // exactly where it was put
    QCOMPARE(line.words[1].startMs, qint64(3300));
    QCOMPARE(line.words[2].startMs, qint64(3700));
    QVERIFY(line.manual && line.wordsTimedByListening);
    QCOMPARE(wordsOf(m_dialog->project().lyrics.lines), wordsOf(placed.lyrics.lines));
    QCOMPARE(m_dialog->project().lyrics.lines[0].startMs, placed.lyrics.lines[0].startMs);
    QVERIFY2(m_dialog->statusLabel()->text().contains(QStringLiteral("kept the start you gave it")),
             qPrintable(m_dialog->statusLabel()->text()));
    // Its work files are removed (on Windows a file may be held a moment).
    QTRY_VERIFY_WITH_TIMEOUT(
        QDir(m_dialog->workFolder()).entryList({QStringLiteral("listening*")}, QDir::AllEntries | QDir::NoDotAndDotDot)
            .isEmpty(),
        5000);
    // One step: undone back to the placed line, redone.
    m_dialog->editor()->undoStack()->undo();
    QCOMPARE(m_dialog->project().lyrics.lines[1].words[1].startMs, placed.lyrics.lines[1].words[1].startMs);
    m_dialog->editor()->undoStack()->redo();
    QCOMPARE(m_dialog->project().lyrics.lines[1].words[1].startMs, qint64(3300));

    // Saved, and opened again: as it was.
    CLICK_SAVE(m_dialog);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Songs);
    const QString projectPath = m_dialog->songList()->item(0)->data(Qt::UserRole).toString();
    QVERIFY(m_dialog->editSong(projectPath));
    const LyricLine reopened = m_dialog->project().lyrics.lines[1];
    QCOMPARE(reopened.startMs, qint64(3000));
    QCOMPARE(reopened.words[1].startMs, qint64(3300));
    QCOMPARE(reopened.words[2].startMs, qint64(3700));
    QVERIFY(reopened.manual && reopened.wordsTimedByListening);
    QTest::mouseClick(m_dialog->backButton(), Qt::LeftButton);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Songs);

    // Exported: the modern lyrics and the CD+G carry those times (in the
    // MP3's own time).
    KaraokeProject saved;
    QVERIFY(loadProject(projectPath, &saved, nullptr));
    QTemporaryDir drive;
    const QString summary = m_dialog->exportTo({projectPath}, drive.path());
    QVERIFY2(summary.startsWith(QStringLiteral("1 song(s)")), qPrintable(summary));
    const QString mp3 = drive.filePath(QStringLiteral("Test Band - Placed By Hand.mp3"));
    QVERIFY(resolveSongPair(mp3).pair.isValid());
    lyrics::ModernLyrics modern;
    QString why;
    QVERIFY2(lyrics::loadFor(mp3, &modern, &why), qPrintable(why));
    QCOMPARE(modern.lines.size(), 2);
    QCOMPARE(modern.lines[1].startMs, 3000 + kMp3LyricsOffsetMs + lyrics::kFksIntroMs);
    QCOMPARE(modern.lines[1].words[1].startMs, 3300 + kMp3LyricsOffsetMs + lyrics::kFksIntroMs);
    QCOMPARE(modern.lines[1].words[2].startMs, 3700 + kMp3LyricsOffsetMs + lyrics::kFksIntroMs);
    QCOMPARE(readAll(drive.filePath(QStringLiteral("Test Band - Placed By Hand.cdg"))), cdgFor(saved, PlaybackIntro{lyrics::kFksIntroMs}));
}

void TestSongMakerDialog::leavingWhileTimingWordsAsksAndStops()
{
    qputenv("FKS_FAKE_PART_WORDS", "error");
    makeSong(QStringLiteral("Still Listening"), QStringLiteral("a little tune\nsing it again"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    m_dialog->lineTable()->item(1, 0)->setText(QStringLiteral("0:03"));
    const QByteArray placed = projectToJson(m_dialog->project());
    qputenv("FKS_FAKE_PART_WORDS", "hang");
    QVERIFY(m_dialog->editor()->timeWordsOfPlacedLines());
    QVERIFY(m_dialog->timingWords());
    QVERIFY(!m_dialog->editor()->timeWordsOfPlacedLines());  // one at a time
    // Saving waits.
    CLICK_SAVE(m_dialog);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Review);
    QVERIFY(m_dialog->statusLabel()->text().contains(QStringLiteral("Still timing the words")));
    // Leaving asks; "no" stays.
    m_answer = QMessageBox::No;
    m_questions.clear();
    QTest::mouseClick(m_dialog->backButton(), Qt::LeftButton);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Review);
    QCOMPARE(m_questions.size(), 1);
    QVERIFY(m_dialog->timingWords());
    // "Yes" stops it at once, and nothing was changed.
    m_answer = QMessageBox::Yes;
    QTest::mouseClick(m_dialog->backButton(), Qt::LeftButton);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Songs);
    QVERIFY(!m_dialog->timingWords());
    QCOMPARE(projectToJson(m_dialog->project()), placed);
}

// While the words are being listened to, the user goes on working: a line
// they check or change meanwhile is theirs, and a change to the lines
// themselves sets the whole result aside.
void TestSongMakerDialog::whatTheUserDoesWhileListeningIsKept()
{
    qputenv("FKS_FAKE_PART_WORDS", "error");
    makeSong(QStringLiteral("Busy User"), QStringLiteral("a little tune\nsing it again"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    m_dialog->lineTable()->item(1, 0)->setText(QStringLiteral("0:03"));
    SongEditor* editor = m_dialog->editor();
    qputenv("FKS_FAKE_PART_WORDS", "sing:600:900,it:900:1100,again:1300:1800");

    // "It Is Right" on the line while it is listened to.
    QVERIFY(editor->timeWordsOfPlacedLines());
    editor->setCurrentLine(1);
    QVERIFY(editor->looksRight());
    const QByteArray checked = projectToJson(m_dialog->project());
    QTRY_VERIFY_WITH_TIMEOUT(!m_dialog->timingWords(), 30000);
    QCOMPARE(projectToJson(m_dialog->project()), checked);
    QVERIFY2(m_dialog->statusLabel()->text().contains(QStringLiteral("changed while listening")),
             qPrintable(m_dialog->statusLabel()->text()));

    // Only the line's "spread" mark changed meanwhile (as setting a word
    // by hand where it already was does): still the user's.
    editor->undoStack()->undo();
    QVERIFY(wordsNeedTiming(m_dialog->project().lyrics.lines[1]));
    QVERIFY(editor->timeWordsOfPlacedLines());
    QVERIFY(editor->edit(QStringLiteral("Word"), [](KaraokeProject& p) {
        p.lyrics.lines[1].wordsSpread = false;
        return true;
    }));
    const QByteArray unmarked = projectToJson(m_dialog->project());
    QTRY_VERIFY_WITH_TIMEOUT(!m_dialog->timingWords(), 30000);
    QCOMPARE(projectToJson(m_dialog->project()), unmarked);

    // A line added meanwhile: nothing is applied.
    editor->undoStack()->undo();  // the line waits again
    QVERIFY(wordsNeedTiming(m_dialog->project().lyrics.lines[1]));
    QVERIFY(editor->timeWordsOfPlacedLines());
    QVERIFY(editor->edit(QStringLiteral("Copy"), [](KaraokeProject& p) { return duplicateLine(p.lyrics, 0) >= 0; }));
    const QByteArray copied = projectToJson(m_dialog->project());
    QTRY_VERIFY_WITH_TIMEOUT(!m_dialog->timingWords(), 30000);
    QCOMPARE(projectToJson(m_dialog->project()), copied);
    QVERIFY(m_dialog->statusLabel()->text().contains(QStringLiteral("nothing was changed")));
}


// With the engine's word timer, the typed words are timed to the singing
// when the song is made: a line nothing was heard of is placed where it is
// sung (the fake word timer: line l at 1 + 3 l s, words 0.4 s apart).
void TestSongMakerDialog::typedWordsAreTimedToTheSinging()
{
    installFakeAligner(m_data->path());
    makeSong(QStringLiteral("Timed To The Singing"), QStringLiteral("a little tune\nsing it again"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    const auto& lines = m_dialog->project().lyrics.lines;
    QCOMPARE(lines[0].startMs, qint64(1000));
    QCOMPARE(lines[0].words[1].startMs, qint64(1400));  // heard at 1.2 s; sung at 1.4 s
    QCOMPARE(lines[1].startMs, qint64(4000));
    QCOMPARE(lines[1].words[2].startMs, qint64(4800));
    QVERIFY(!lines[0].manual && !lines[1].manual);
    QCOMPARE(wordsOf(lines), wordsOf(linesFromText(QStringLiteral("a little tune\nsing it again"))));
}

// Again > Refine Timing Automatically: the song is timed to the singing
// again and what would change is shown first; a line set by hand is offered
// but not ticked; only what is ticked changes, in one step that Undo puts
// back; nothing is saved.
void TestSongMakerDialog::timingIsRefinedOnlyAsChosenAndUndone()
{
    installFakeAligner(m_data->path());
    makeSong(QStringLiteral("Refined"), QStringLiteral("a little tune\nsing it again"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    m_dialog->lineTable()->item(0, 0)->setText(QStringLiteral("0:01.1"));  // set by hand
    QVERIFY(m_dialog->project().lyrics.lines[0].manual);
    const KaraokeProject before = m_dialog->project();
    const QString songs = m_dialog->songsFolder();
    // The singing is now found 0.2 s later (and the song's voice MP3 plays
    // 26 ms late).
    qputenv("FKS_FAKE_ALIGN_SHIFT", QByteArray::number(200 + kMp3LyricsOffsetMs));

    // "Keep the timing as it is": nothing changes.
    m_refineAnswer = false;
    QVERIFY(m_dialog->editor()->refineTiming());
    QVERIFY(m_dialog->timingWords());
    QVERIFY(!m_dialog->editor()->refineTiming());  // one at a time
    QTRY_VERIFY_WITH_TIMEOUT(!m_dialog->timingWords(), 30000);
    QCOMPARE(m_refineShownCount, 1);
    QCOMPARE(m_refineShown.size(), 2);
    QCOMPARE(m_refineShown[0].kind, RefinedLine::Kind::HandSet);
    QVERIFY(!m_refineShown[0].chosen);
    QCOMPARE(m_refineShown[0].after.startMs, qint64(1200));
    QCOMPARE(m_refineShown[1].kind, RefinedLine::Kind::Better);
    QVERIFY(m_refineShown[1].chosen);
    QCOMPARE(m_refineShown[1].after.startMs, qint64(4200));
    QCOMPARE(projectToJson(m_dialog->project()), projectToJson(before));
    QVERIFY(m_dialog->statusLabel()->text().contains(QStringLiteral("kept as it is")));

    // Used as offered: only the line not set by hand moves.
    m_refineAnswer = true;
    QVERIFY(m_dialog->editor()->refineTiming());
    QTRY_VERIFY_WITH_TIMEOUT(!m_dialog->timingWords(), 30000);
    QCOMPARE(m_refineShownCount, 2);
    const auto& lines = m_dialog->project().lyrics.lines;
    QCOMPARE(lines[0].startMs, before.lyrics.lines[0].startMs);
    QCOMPARE(lines[1].startMs, qint64(4200));
    QCOMPARE(lines[1].words[1].startMs, qint64(4600));
    QCOMPARE(wordsOf(lines), wordsOf(before.lyrics.lines));
    QVERIFY2(m_dialog->statusLabel()->text().contains(QStringLiteral("Undo puts it back")),
             qPrintable(m_dialog->statusLabel()->text()));
    QTRY_VERIFY_WITH_TIMEOUT(
        QDir(m_dialog->workFolder()).entryList({QStringLiteral("refining*")}, QDir::AllEntries | QDir::NoDotAndDotDot)
            .isEmpty(),
        5000);
    // One step.
    m_dialog->editor()->undoStack()->undo();
    QCOMPARE(projectToJson(m_dialog->project()), projectToJson(before));
    m_dialog->editor()->undoStack()->redo();
    QCOMPARE(m_dialog->project().lyrics.lines[1].startMs, qint64(4200));
    m_dialog->editor()->undoStack()->undo();

    // The hand-set line too, when asked.
    m_refineTicks = [](RefineTimingDialog& dialog) { dialog.handSetChoice()->setChecked(true); };
    QVERIFY(m_dialog->editor()->refineTiming());
    QTRY_VERIFY_WITH_TIMEOUT(!m_dialog->timingWords(), 30000);
    QCOMPARE(m_dialog->project().lyrics.lines[0].startMs, qint64(1200));
    QCOMPARE(m_dialog->project().lyrics.lines[1].startMs, qint64(4200));
    m_dialog->editor()->undoStack()->undo();
    QCOMPARE(projectToJson(m_dialog->project()), projectToJson(before));
    // Nothing was saved by refining.
    QVERIFY(savedSongProjects(songs).isEmpty());
}

// An engine set up before the word timer existed: said plainly.
void TestSongMakerDialog::refiningNeedsTheWordTimer()
{
    makeSong(QStringLiteral("No Word Timer"), QStringLiteral("a little tune"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    const QByteArray before = projectToJson(m_dialog->project());
    QVERIFY(m_dialog->editor()->refineTiming());
    QVERIFY(!m_dialog->timingWords());
    QVERIFY2(m_dialog->statusLabel()->text().contains(QStringLiteral("Set the engine up again")),
             qPrintable(m_dialog->statusLabel()->text()));
    QCOMPARE(m_refineShownCount, 0);
    QCOMPARE(projectToJson(m_dialog->project()), before);
}

void TestSongMakerDialog::refiningCanBeLeftAndFailsPlainly()
{
    installFakeAligner(m_data->path());
    makeSong(QStringLiteral("Refining Problems"), QStringLiteral("a little tune\nsing it again"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    const QByteArray before = projectToJson(m_dialog->project());
    // The word timer fails: said, nothing changed.
    qputenv("FKS_FAKE_ALIGN", "error");
    QVERIFY(m_dialog->editor()->refineTiming());
    QTRY_VERIFY_WITH_TIMEOUT(!m_dialog->timingWords(), 30000);
    QVERIFY2(m_dialog->statusLabel()->text().contains(QStringLiteral("could not be refined")),
             qPrintable(m_dialog->statusLabel()->text()));
    QCOMPARE(m_refineShownCount, 0);
    QCOMPARE(projectToJson(m_dialog->project()), before);
    // Not sure of anything: nothing offered, nothing changed.
    qputenv("FKS_FAKE_ALIGN", "unsure");
    QVERIFY(m_dialog->editor()->refineTiming());
    QTRY_VERIFY_WITH_TIMEOUT(!m_dialog->timingWords(), 30000);
    QCOMPARE(m_refineShownCount, 0);
    QVERIFY2(m_dialog->statusLabel()->text().contains(QStringLiteral("No better timing")),
             qPrintable(m_dialog->statusLabel()->text()));
    QCOMPARE(projectToJson(m_dialog->project()), before);
    // Still working: saving waits, leaving asks and stops it at once.
    qputenv("FKS_FAKE_ALIGN", "hang");
    QVERIFY(m_dialog->editor()->refineTiming());
    QVERIFY(m_dialog->timingWords());
    QVERIFY(!m_dialog->editor()->timeWordsOfChosenLines());  // nothing else meanwhile
    CLICK_SAVE(m_dialog);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Review);
    m_answer = QMessageBox::Yes;
    QTest::mouseClick(m_dialog->backButton(), Qt::LeftButton);
    QCOMPARE(m_dialog->page(), SongMakerDialog::Page::Songs);
    QVERIFY(!m_dialog->timingWords());
    QCOMPARE(m_refineShownCount, 0);
    QCOMPARE(projectToJson(m_dialog->project()), before);
    // The window closed for good while it runs: stopped, its work folder gone.
    qunsetenv("FKS_FAKE_ALIGN");
    makeSong(QStringLiteral("Refining When Closed"), QStringLiteral("a little tune"));
    QTRY_COMPARE_WITH_TIMEOUT(m_dialog->page(), SongMakerDialog::Page::Review, 30000);
    qputenv("FKS_FAKE_ALIGN", "hang");
    QVERIFY(m_dialog->editor()->refineTiming());
    QVERIFY(m_dialog->timingWords());
    const QString work = m_dialog->workFolder();
    QVERIFY(!QDir(work).entryList({QStringLiteral("refining*")}, QDir::Dirs | QDir::NoDotAndDotDot).isEmpty());
    QElapsedTimer clock;
    clock.start();
    m_dialog.reset();
    QVERIFY(clock.elapsed() < 10000);
    QTRY_VERIFY_WITH_TIMEOUT(
        QDir(work).entryList({QStringLiteral("refining*")}, QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty(), 5000);
}

// The preview itself: better lines ticked, hand-set lines only when asked,
// lines already right or not sure never; "only the chosen lines".
void TestSongMakerDialog::theRefinePreviewOffersOnlyWhatCanChange()
{
    const QList<LyricLine> typed = linesFromText(QStringLiteral("one\ntwo\nthree\nfour"));
    QList<RefinedLine> proposal;
    const RefinedLine::Kind kinds[] = {RefinedLine::Kind::Better, RefinedLine::Kind::HandSet,
                                       RefinedLine::Kind::Same, RefinedLine::Kind::NotSure};
    for (int l = 0; l < 4; ++l) {
        RefinedLine r;
        r.line = l;
        r.kind = kinds[l];
        r.before = typed[l];
        r.before.startMs = 1000 * (l + 1);
        r.before.endMs = r.before.startMs + 500;
        r.after = r.before;
        r.after.startMs += 300;
        r.moveMs = 300;
        r.chosen = r.kind == RefinedLine::Kind::Better;
        proposal.append(r);
    }
    RefineTimingDialog dialog(proposal, {1, 2});
    QVERIFY(dialog.onlyChosenChoice()->isChecked());  // two lines were chosen: only those
    QCOMPARE(dialog.tickedCount(), 0);                 // line 2 was set by hand; line 3 is right
    QVERIFY(!dialog.useButton()->isEnabled());
    QVERIFY(!dialog.setTicked(0, true));
    dialog.onlyChosenChoice()->setChecked(false);
    QCOMPARE(dialog.tickedCount(), 1);
    QVERIFY(dialog.proposal()[0].chosen);
    QVERIFY(dialog.useButton()->isEnabled());
    dialog.handSetChoice()->setChecked(true);
    QCOMPARE(dialog.tickedCount(), 2);
    QVERIFY(!dialog.setTicked(2, true));
    QVERIFY(!dialog.setTicked(3, true));
    QVERIFY(dialog.setTicked(0, false));
    QCOMPARE(dialog.tickedCount(), 1);
    QVERIFY(dialog.proposal()[1].chosen);
    QCOMPARE(dialog.table()->rowCount(), 4);
    QCOMPARE(RefineTimingDialog::timeText(68580), QStringLiteral("1:08.58"));
    QVERIFY(dialog.summaryLabel()->text().contains(QStringLiteral("1 line(s) could not be timed")));
}

QTEST_MAIN(TestSongMakerDialog)
#include "tst_songmakerdialog.moc"
