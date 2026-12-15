// The Song Maker's job runner with a stand-in engine (fks-fake-engine): the
// stages, progress, results, failures and cancelling, without AI models.
#include "GstMp3Startup.h"
#include "TestMedia.h"
#include "maker/LyricsAlignment.h"
#include "maker/BeatTracker.h"
#include "maker/MakerEngine.h"
#include "maker/ReviewFlags.h"
#include <QProcess>
#include "maker/PartListener.h"
#include "maker/SoundLevel.h"
#include "maker/VoiceTimer.h"
#include "maker/VoiceTiming.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

using namespace maker;

namespace {

QByteArray readAll(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

bool touch(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write("x") == 1;
}

// An engine folder whose processes are the stand-in.
QString makeEngineFolder(const QString& root)
{
    const QString folder = QDir(root).filePath(QStringLiteral("maker-engine"));
    QDir().mkpath(folder);
    touch(QDir(folder).filePath(QStringLiteral("fks_separate.py")));
    touch(QDir(folder).filePath(QStringLiteral("model.bin")));
    touch(QDir(folder).filePath(QStringLiteral("vad.bin")));
    const QString fake = QStringLiteral(FKS_FAKE_ENGINE);
    QFile json(QDir(folder).filePath(QStringLiteral("engine.json")));
    if (!json.open(QIODevice::WriteOnly))
        qFatal("cannot write engine.json");
    json.write(QStringLiteral(R"({"format":1,"python":"%1","separateScript":"fks_separate.py",
        "whisperCli":"%1","whisperModel":"model.bin","vadModel":"vad.bin","torchHome":"torch"})")
                   .arg(fake).toUtf8());
    return folder;
}

struct Run {
    MakeJob::Stage stage;
    QList<double> progress;
    QStringList stages;
    qint64 ms = 0;
};

Run runJob(MakeJob& job, std::function<void(MakeJob&)> during = {})
{
    Run run;
    QObject::connect(&job, &MakeJob::changed, &job, [&] {
        run.progress.append(job.progress());
        if (run.stages.isEmpty() || run.stages.last() != job.stageText())
            run.stages.append(job.stageText());
        if (during)
            during(job);
    });
    QSignalSpy finished(&job, &MakeJob::finished);
    QElapsedTimer timer;
    timer.start();
    job.start();
    if (finished.isEmpty())
        finished.wait(60000);
    run.ms = timer.elapsed();
    run.stage = job.stage();
    return run;
}

} // namespace

class TestSongMakerEngine : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void init()
    {
        qputenv("FKS_FAKE_ENGINE", "ok");
        qunsetenv("FKS_FAKE_PART_WORDS");
        qunsetenv("FKS_FAKE_ALIGN");
        qunsetenv("FKS_FAKE_ALIGN_SHIFT");
        qunsetenv("FKS_FAKE_CHECK_WORDS");
    }
    void engineSettingsAreChecked();
    void aSongIsMadeStageByStage();
    void separationProblemIsReportedPlainly();
    void crashedEngineIsAFailureNotAHang();
    void cancelWhileSeparating();
    void cancelWhileListening();
    void listeningProblemIsReported();
    void theWholeVoiceIsListenedTo();
    void theComputerWritingListensTwice();
    void theSecondListeningCanBeStopped();
    void partsAreListenedToOnTheirOwn();
    void theMusicIsMadeAgainOnItsOwn();
    void theCleanestMusicNeedsItsWeights();
    void olderRecordingsNeedsAnEngineThatKnowsIt();
    void wordsMissedAreListenedForAgain();
    void theToolListensAgainToo();
    void aPartTheEngineIsStuckOnIsGivenUp();
    void wordsAreTimedToTheSinging();
    void wordTimerProblemsAreNotTheSongFailing();
    void wordTimerCanBeStoppedAndGivenUp();

private:
    QTemporaryDir m_dir;
    QString m_song;
    QString m_engine;
};

void TestSongMakerEngine::initTestCase()
{
    gst_init(nullptr, nullptr);
    QVERIFY(gstmp3::serialiseDecoderStartup());  // as the program does
    m_song = m_dir.filePath(QStringLiteral("My Song.mp3"));
    QVERIFY(testmedia::writeMp3(m_song, 4000));
    m_engine = makeEngineFolder(m_dir.path());
}

void TestSongMakerEngine::engineSettingsAreChecked()
{
    QString why;
    QVERIFY(!EngineSetup::load(m_dir.filePath(QStringLiteral("nowhere")), &why));
    QVERIFY(why.contains(QStringLiteral("not installed")));
    const auto setup = EngineSetup::load(m_engine, &why);
    QVERIFY2(setup, qPrintable(why));
    QCOMPARE(setup->separationModel, QStringLiteral("htdemucs_ft"));
    QCOMPARE(setup->language, QStringLiteral("en"));
    QVERIFY(setup->whisperModel.endsWith(QStringLiteral("model.bin")));
    QFile::rename(QDir(m_engine).filePath(QStringLiteral("vad.bin")), QDir(m_engine).filePath(QStringLiteral("vad.moved")));
    QVERIFY(!EngineSetup::load(m_engine, &why));
    QVERIFY(why.contains(QStringLiteral("vad.bin")));
    QFile::rename(QDir(m_engine).filePath(QStringLiteral("vad.moved")), QDir(m_engine).filePath(QStringLiteral("vad.bin")));
}

void TestSongMakerEngine::aSongIsMadeStageByStage()
{
    const QByteArray original = readAll(m_song);
    QTemporaryDir work;
    MakeJob job(*EngineSetup::load(m_engine, nullptr), m_song, work.filePath(QStringLiteral("job")));
    bool estimated = false;
    const Run run = runJob(job, [&](MakeJob& j) { estimated = estimated || j.secondsLeft() >= 0; });
    QCOMPARE(run.stage, MakeJob::Stage::Done);
    QCOMPARE(run.stages, (QStringList{QStringLiteral("Reading the music"),
                                       QStringLiteral("Separating the voice from the music"),
                                       QStringLiteral("Listening to the words"),
                                       QStringLiteral("Saving the music without the voice"),
                                       QStringLiteral("Finding the beat"), QStringLiteral("Finished")}));
    QCOMPARE(job.listenedAgain(), MakeJob::Again::NotNeeded);
    for (int i = 1; i < run.progress.size(); ++i)
        QVERIFY2(run.progress[i] >= run.progress[i - 1], "progress went backwards");
    QCOMPARE(run.progress.last(), 1.0);
    QVERIFY(estimated);
    QVERIFY(qAbs(job.durationMs() - 4000) < 200);
    QVERIFY(readAll(job.instrumentalMp3()).size() > 10000);
    QVERIFY(QFile::exists(job.vocalsWav()));
    // The voice alone, to listen to, and how loud the music is.
    QVERIFY(readAll(job.voiceMp3()).size() > 10000);
    const SoundLevel level = readLevelFile(job.levelJson());
    QVERIFY(level.measured);
    QVERIFY(level.peakDb <= 0 && level.peakDb > -40);
    // The beat was looked for (what was found depends on the fake music).
    QFile analysis(job.analysisJson());
    QVERIFY(analysis.open(QIODevice::ReadOnly));
    BeatAnalysis found;
    QVERIFY(analysisFromJson(analysis.readAll(), &found, nullptr));
    QCOMPARE(heardWordsFromWhisperJson(readAll(job.heardJson())).size(), 3);
    // Working files that are no longer needed are gone; the song is untouched.
    QVERIFY(!QFile::exists(work.filePath(QStringLiteral("job/mix.wav"))));
    QVERIFY(!QFile::exists(work.filePath(QStringLiteral("job/vocals16k.wav"))));
    QCOMPARE(readAll(m_song), original);
}

void TestSongMakerEngine::separationProblemIsReportedPlainly()
{
    qputenv("FKS_FAKE_ENGINE", "error");
    QTemporaryDir work;
    MakeJob job(*EngineSetup::load(m_engine, nullptr), m_song, work.filePath(QStringLiteral("job")));
    const Run run = runJob(job);
    QCOMPARE(run.stage, MakeJob::Stage::Failed);
    QVERIFY2(job.message().contains(QStringLiteral("out of memory")), qPrintable(job.message()));
    QVERIFY(!QFile::exists(job.instrumentalMp3()));
}

void TestSongMakerEngine::crashedEngineIsAFailureNotAHang()
{
    qputenv("FKS_FAKE_ENGINE", "crash");
    QTemporaryDir work;
    MakeJob job(*EngineSetup::load(m_engine, nullptr), m_song, work.filePath(QStringLiteral("job")));
    const Run run = runJob(job);
    QCOMPARE(run.stage, MakeJob::Stage::Failed);
    QVERIFY(job.message().contains(QStringLiteral("stopped unexpectedly")));
}

void TestSongMakerEngine::cancelWhileSeparating()
{
    qputenv("FKS_FAKE_ENGINE", "hang");
    QTemporaryDir work;
    MakeJob job(*EngineSetup::load(m_engine, nullptr), m_song, work.filePath(QStringLiteral("job")));
    bool asked = false;
    const Run run = runJob(job, [&](MakeJob& j) {
        if (!asked && j.stage() == MakeJob::Stage::Separating && j.progress() > 0.03) {
            asked = true;
            QTimer::singleShot(200, &j, &MakeJob::cancel);
        }
    });
    QCOMPARE(run.stage, MakeJob::Stage::Cancelled);
    QVERIFY2(run.ms < 15000, qPrintable(QString::number(run.ms)));  // not the engine's 120 s
}

void TestSongMakerEngine::cancelWhileListening()
{
    qputenv("FKS_FAKE_ENGINE", "whisper-hang");
    QTemporaryDir work;
    MakeJob job(*EngineSetup::load(m_engine, nullptr), m_song, work.filePath(QStringLiteral("job")));
    bool asked = false;
    const Run run = runJob(job, [&](MakeJob& j) {
        if (!asked && j.stage() == MakeJob::Stage::Listening) {
            asked = true;
            QTimer::singleShot(300, &j, &MakeJob::cancel);
        }
    });
    QCOMPARE(run.stage, MakeJob::Stage::Cancelled);
    QVERIFY(run.ms < 15000);
    QVERIFY(!QFile::exists(job.instrumentalMp3()));
}

// Whisper hears the whole voice, not only where voice detection hears it,
// and is not led by the words it heard before (both measured: see
// docs/design/song-maker-transcription.md).
void TestSongMakerEngine::theWholeVoiceIsListenedTo()
{
    QTemporaryDir work;
    MakeJob job(*EngineSetup::load(m_engine, nullptr), m_song, work.filePath(QStringLiteral("job")));
    job.setWordsToTime(linesFromText(QStringLiteral("a little tune")));
    QCOMPARE(runJob(job).stage, MakeJob::Stage::Done);
    const QStringList asked = QString::fromUtf8(readAll(work.filePath(QStringLiteral("job/heard.args.txt"))))
                                  .split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    QVERIFY(!asked.isEmpty());
    QVERIFY(!asked.contains(QStringLiteral("--vad")));
    const qsizetype mc = asked.indexOf(QStringLiteral("-mc"));
    QVERIFY(mc >= 0 && mc + 1 < asked.size());
    QCOMPARE(asked[mc + 1], QStringLiteral("0"));
    // Typed words: listened to once (they are the words; nothing to check).
    QVERIFY(!QFile::exists(job.heardCheckJson()));
}

// When the computer writes the words, a second listening with other
// settings points out the words it heard differently; never the words.
void TestSongMakerEngine::theComputerWritingListensTwice()
{
    qputenv("FKS_FAKE_CHECK_WORDS", "a:1000:1200,brittle:1200:1600,tune:1600:2000");
    QTemporaryDir work;
    MakeJob job(*EngineSetup::load(m_engine, nullptr), m_song, work.filePath(QStringLiteral("job")));
    const Run run = runJob(job);
    QCOMPARE(run.stage, MakeJob::Stage::Done);
    QVERIFY(!run.stages.contains(QStringLiteral("Listening again")));
    for (int i = 1; i < run.progress.size(); ++i)
        QVERIFY2(run.progress[i] >= run.progress[i - 1], "progress went backwards");
    const QStringList asked = QString::fromUtf8(readAll(work.filePath(QStringLiteral("job/heard-check.args.txt"))))
                                  .split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    const auto valueOf = [&asked](const QString& option) {
        const qsizetype at = asked.indexOf(option);
        return at >= 0 && at + 1 < asked.size() ? asked[at + 1] : QString();
    };
    QCOMPARE(valueOf(QStringLiteral("-bs")), QStringLiteral("8"));
    QCOMPARE(valueOf(QStringLiteral("-bo")), QStringLiteral("8"));
    QCOMPARE(valueOf(QStringLiteral("-mc")), QStringLiteral("0"));
    QVERIFY(!asked.contains(QStringLiteral("--vad")));
    const QList<HeardWord> heard = heardWordsFromWhisperJson(readAll(job.heardJson()));
    const QList<HeardWord> check = heardWordsFromWhisperJson(readAll(job.heardCheckJson()));
    QCOMPARE(check.size(), 3);
    QList<LyricLine> lines = draftLinesFromHeard(heard);
    QCOMPARE(markWordsHeardDifferently(lines, check), 1);
    QCOMPARE(lines.first().text(), QStringLiteral("a little tune"));  // the words are kept
    QVERIFY(lines.first().words[1].confidence < kNotSureConfidence);

    // The second listening failing is not the song failing: nothing to point out.
    qputenv("FKS_FAKE_CHECK_WORDS", "error");
    QTemporaryDir work2;
    MakeJob failing(*EngineSetup::load(m_engine, nullptr), m_song, work2.filePath(QStringLiteral("job")));
    QCOMPARE(runJob(failing).stage, MakeJob::Stage::Done);
    QVERIFY(!QFile::exists(failing.heardCheckJson()));
    QCOMPARE(heardWordsFromWhisperJson(readAll(failing.heardJson())).size(), 3);
}

// The second listening is half of the Listening stage: when it starts the
// job is not shown as nearly done, time is still left, and stopping it stops
// the job.
void TestSongMakerEngine::theSecondListeningCanBeStopped()
{
    // Where the Listening stage begins and ends, from a finished run.
    double listeningFrom = -1, listeningTo = -1;
    {
        QTemporaryDir work;
        MakeJob job(*EngineSetup::load(m_engine, nullptr), m_song, work.filePath(QStringLiteral("job")));
        QCOMPARE(runJob(job, [&](MakeJob& j) {
                     if (j.stage() == MakeJob::Stage::Listening) {
                         if (listeningFrom < 0)
                             listeningFrom = j.progress();
                         listeningTo = j.progress();
                     } else if (j.stage() > MakeJob::Stage::Listening && listeningFrom >= 0 && listeningTo < 0) {
                         listeningTo = j.progress();
                     }
                 }).stage,
                 MakeJob::Stage::Done);
    }
    qputenv("FKS_FAKE_CHECK_WORDS", "hang");
    QTemporaryDir work;
    MakeJob job(*EngineSetup::load(m_engine, nullptr), m_song, work.filePath(QStringLiteral("job")));
    const QString checkArgs = work.filePath(QStringLiteral("job/heard-check.args.txt"));
    bool stopping = false;
    int secondsLeft = -1;
    double progressThen = -1;
    QTimer poll;
    connect(&poll, &QTimer::timeout, &job, [&] {
        if (!stopping && QFile::exists(checkArgs)) {
            stopping = true;
            QTimer::singleShot(600, &job, [&] {
                progressThen = job.progress();
                secondsLeft = job.secondsLeft();
                job.cancel();
            });
        }
    });
    poll.start(50);
    const Run run = runJob(job);
    QVERIFY(stopping);
    QCOMPARE(run.stage, MakeJob::Stage::Cancelled);
    QVERIFY(run.ms < 20000);
    QVERIFY(!QFile::exists(job.instrumentalMp3()));
    QVERIFY(!QFile::exists(job.heardCheckJson()));
    QVERIFY(secondsLeft > 0);
    QVERIFY(listeningFrom >= 0 && listeningTo > listeningFrom);
    const double halfway = listeningFrom + (listeningTo - listeningFrom) / 2;
    QVERIFY2(progressThen >= listeningFrom && progressThen < halfway + (listeningTo - listeningFrom) * 0.4,
             qPrintable(QStringLiteral("%1 in %2..%3").arg(progressThen).arg(listeningFrom).arg(listeningTo)));
}

void TestSongMakerEngine::partsAreListenedToOnTheirOwn()
{
    qputenv("FKS_FAKE_PART_WORDS", "la:100:400");
    QTemporaryDir work;
    PartListener listener(*EngineSetup::load(m_engine, nullptr), m_song, {{0, 1500}},
                          work.filePath(QStringLiteral("parts")));
    QSignalSpy finished(&listener, &PartListener::finished);
    listener.start();
    QVERIFY(finished.wait(30000));
    QCOMPARE(listener.heard().size(), 1);
    const QStringList asked = QString::fromUtf8(readAll(work.filePath(QStringLiteral("parts/part-0.args.txt"))))
                                  .split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    const qsizetype mc = asked.indexOf(QStringLiteral("-mc"));
    QVERIFY(mc >= 0 && mc + 1 < asked.size());
    QCOMPARE(asked[mc + 1], QStringLiteral("0"));
    QVERIFY(!asked.contains(QStringLiteral("--vad")));
}

void TestSongMakerEngine::listeningProblemIsReported()
{
    qputenv("FKS_FAKE_ENGINE", "whisper-error");
    QTemporaryDir work;
    MakeJob job(*EngineSetup::load(m_engine, nullptr), m_song, work.filePath(QStringLiteral("job")));
    const Run run = runJob(job);
    QCOMPARE(run.stage, MakeJob::Stage::Failed);
    QVERIFY(job.message().contains(QStringLiteral("listening")));
}

void TestSongMakerEngine::theCleanestMusicNeedsItsWeights()
{
    // An engine set up before the cleaner way: refused with plain words,
    // before anything runs.
    QTemporaryDir work;
    {
        MakeJob job(*EngineSetup::load(m_engine, nullptr), m_song, work.filePath(QStringLiteral("old")));
        job.setInstrumentalMethod(QStringLiteral("ensemble"), true);
        QCOMPARE(job.instrumentalMethod(), QStringLiteral("ensemble"));
        const Run run = runJob(job, {});
        QCOMPARE(run.stage, MakeJob::Stage::Failed);
        QVERIFY2(job.message().contains(QStringLiteral("setting up again")), qPrintable(job.message()));
    }
    // Named in engine.json, the weights must be there.
    QTemporaryDir root;
    const QString engine = makeEngineFolder(root.path());
    QFile json(QDir(engine).filePath(QStringLiteral("engine.json")));
    QVERIFY(json.open(QIODevice::ReadOnly));
    QByteArray text = json.readAll();
    json.close();
    text.replace("\"torchHome\"", "\"roformerModel\":\"roformer.ckpt\",\"torchHome\"");
    QVERIFY(json.open(QIODevice::WriteOnly | QIODevice::Truncate));
    json.write(text);
    json.close();
    QString why;
    QVERIFY(!EngineSetup::load(engine, &why));
    QVERIFY2(why.contains(QStringLiteral("roformer.ckpt")), qPrintable(why));
    touch(QDir(engine).filePath(QStringLiteral("roformer.ckpt")));
    const auto setup = EngineSetup::load(engine, &why);
    QVERIFY2(setup, qPrintable(why));
    QCOMPARE(setup->roformerModel, QDir(engine).absoluteFilePath(QStringLiteral("roformer.ckpt")));
    // With them: made (the engine is given the weights; the fake refuses
    // the ensemble without them).
    MakeJob job(*setup, m_song, work.filePath(QStringLiteral("new")));
    job.setInstrumentalMethod(QStringLiteral("ensemble"), true);
    const Run run = runJob(job, {});
    QCOMPARE(run.stage, MakeJob::Stage::Done);
    QVERIFY(readAll(job.instrumentalMp3()).size() > 10000);
    // Anything else is the first way.
    job.setInstrumentalMethod(QStringLiteral("cleanest"));
    QCOMPARE(job.instrumentalMethod(), QStringLiteral("difference"));
}

void TestSongMakerEngine::olderRecordingsNeedsAnEngineThatKnowsIt()
{
    // engine.json written with extra fields (the RoFormer weights, and the
    // ways it says it makes).
    QTemporaryDir root;
    const QString engine = makeEngineFolder(root.path());
    touch(QDir(engine).filePath(QStringLiteral("roformer.ckpt")));
    const auto withFields = [&](const QByteArray& fields) {
        QFile json(QDir(engine).filePath(QStringLiteral("engine.json")));
        QVERIFY(json.open(QIODevice::ReadOnly));
        QByteArray text = json.readAll();
        json.close();
        text.replace("\"torchHome\"", fields + ",\"torchHome\"");
        QVERIFY(json.open(QIODevice::WriteOnly | QIODevice::Truncate));
        json.write(text);
        json.close();
    };
    const QByteArray original = [&] {
        QFile json(QDir(engine).filePath(QStringLiteral("engine.json")));
        return json.open(QIODevice::ReadOnly) ? json.readAll() : QByteArray();
    }();
    const auto reset = [&] {
        QFile json(QDir(engine).filePath(QStringLiteral("engine.json")));
        QVERIFY(json.open(QIODevice::WriteOnly | QIODevice::Truncate));
        json.write(original);
    };

    // Set up before RoFormer alone (no "musicWays"): Combined, not RoFormer
    // alone, which is refused with plain words before anything runs.
    withFields("\"roformerModel\":\"roformer.ckpt\"");
    QString why;
    auto setup = EngineSetup::load(engine, &why);
    QVERIFY2(setup, qPrintable(why));
    QVERIFY(setup->canMake(QStringLiteral("ensemble")));
    QVERIFY(setup->canMake(QStringLiteral("difference")));
    QVERIFY(setup->canMake(QString()));
    QVERIFY(setup->canMake(QStringLiteral("stems")));
    QVERIFY(!setup->canMake(QStringLiteral("roformer")));
    QVERIFY(!setup->canMake(QStringLiteral("cleanest")));
    QTemporaryDir work;
    {
        MakeJob job(*setup, m_song, work.filePath(QStringLiteral("old")));
        job.setInstrumentalMethod(QStringLiteral("roformer"), true);
        QCOMPARE(job.instrumentalMethod(), QStringLiteral("roformer"));
        const Run run = runJob(job, {});
        QCOMPARE(run.stage, MakeJob::Stage::Failed);
        QVERIFY2(job.message().contains(QStringLiteral("setting up again"))
                     && job.message().contains(QStringLiteral("Older Recordings (RoFormer)")),
                 qPrintable(job.message()));
        QVERIFY(!QFile::exists(job.instrumentalMp3()));
        // Refused before anything was read or written.
        QVERIFY(!QFileInfo::exists(work.filePath(QStringLiteral("old"))));
    }

    // Saying so but without the weights: still not.
    reset();
    withFields("\"musicWays\":[\"difference\",\"stems\",\"ensemble\",\"roformer\"]");
    setup = EngineSetup::load(engine, &why);
    QVERIFY2(setup, qPrintable(why));
    QVERIFY(!setup->canMake(QStringLiteral("roformer")));
    QVERIFY(!setup->canMake(QStringLiteral("ensemble")));

    // Settings that cannot be read are refused.
    for (const QByteArray& ways : {QByteArray("\"roformer\""), QByteArray("[]"), QByteArray("[\"difference\",null]"),
                                   QByteArray("[\"difference\",42]"), QByteArray("[\"\"]")}) {
        reset();
        withFields("\"roformerModel\":\"roformer.ckpt\",\"musicWays\":" + ways);
        QVERIFY2(!EngineSetup::load(engine, &why), ways.constData());
    }

    // Both: made, from RoFormer's voice alone (the fake makes that music at a
    // quarter of the level, so it is told from Combined's).
    reset();
    withFields("\"roformerModel\":\"roformer.ckpt\",\"musicWays\":[\"difference\",\"stems\",\"ensemble\","
               "\"roformer\"]");
    setup = EngineSetup::load(engine, &why);
    QVERIFY2(setup, qPrintable(why));
    QVERIFY(setup->canMake(QStringLiteral("roformer")));
    QCOMPARE(setup->musicWays.size(), 4);
    MakeJob older(*setup, m_song, work.filePath(QStringLiteral("older")));
    older.setInstrumentalMethod(QStringLiteral("roformer"), true);
    QCOMPARE(runJob(older, {}).stage, MakeJob::Stage::Done);
    MakeJob combined(*setup, m_song, work.filePath(QStringLiteral("combined")));
    combined.setInstrumentalMethod(QStringLiteral("ensemble"), true);
    QCOMPARE(runJob(combined, {}).stage, MakeJob::Stage::Done);
    const SoundLevel a = readLevelFile(older.levelJson());
    const SoundLevel b = readLevelFile(combined.levelJson());
    QVERIFY(a.measured && b.measured);
    QVERIFY2(b.loudnessDb - a.loudnessDb > 9.0, qPrintable(QStringLiteral("%1 %2").arg(a.loudnessDb).arg(b.loudnessDb)));
}

void TestSongMakerEngine::theMusicIsMadeAgainOnItsOwn()
{
    // Only the music, the other way: nothing is listened to.
    QTemporaryDir work;
    MakeJob job(*EngineSetup::load(m_engine, nullptr), m_song, work.filePath(QStringLiteral("job")));
    job.setInstrumentalMethod(QStringLiteral("stems"), true);
    const Run run = runJob(job, {});
    QCOMPARE(run.stage, MakeJob::Stage::Done);
    QVERIFY(!run.stages.contains(QStringLiteral("Listening to the words")));
    QCOMPARE(run.progress.last(), 1.0);
    QVERIFY(readAll(job.instrumentalMp3()).size() > 10000);
    QVERIFY(!QFile::exists(job.heardJson()));
    QVERIFY(!QFile::exists(job.voiceMp3()));
    QVERIFY(readLevelFile(job.levelJson()).measured);
}

// Words given that the first listening did not hear: where the voice goes
// on, it is listened to again (without speech detection) before saving,
// and what is heard is kept for the window. Nothing to listen to again: no
// extra stage (aSongIsMadeStageByStage).
void TestSongMakerEngine::wordsMissedAreListenedForAgain()
{
    qputenv("FKS_FAKE_PART_WORDS", "sing:300:600,it:600:800,again:800:1200");
    QTemporaryDir work;
    MakeJob job(*EngineSetup::load(m_engine, nullptr), m_song, work.filePath(QStringLiteral("job")));
    job.setWordsToTime(linesFromText(QStringLiteral("a little tune\nsing it again")));
    const Run run = runJob(job);
    QCOMPARE(run.stage, MakeJob::Stage::Done);
    QCOMPARE(run.stages, (QStringList{QStringLiteral("Reading the music"),
                                       QStringLiteral("Separating the voice from the music"),
                                       QStringLiteral("Listening to the words"),
                                       QStringLiteral("Listening again where the words were missed"),
                                       QStringLiteral("Saving the music without the voice"),
                                       QStringLiteral("Finding the beat"), QStringLiteral("Finished")}));
    for (int i = 1; i < run.progress.size(); ++i)
        QVERIFY2(run.progress[i] >= run.progress[i - 1], "progress went backwards");
    QCOMPARE(job.listenedAgain(), MakeJob::Again::Done);
    QString againError;
    int againParts = 0;
    QCOMPARE(heardWithListeningAgain(job, {}, &againParts, &againError).size(), 3);
    QVERIFY(againError.isEmpty());
    QCOMPARE(againParts, 1);
    QList<TimeSpan> parts;
    QList<HeardWord> heard;
    QVERIFY(readHeardAgain(job.heardAgainJson(), &parts, &heard));
    QCOMPARE(parts.size(), 1);
    QCOMPARE(heard.size(), 3);
    QCOMPARE(heard[0].text, QStringLiteral("sing"));
    QCOMPARE(heard[0].startMs, parts[0].first + 300);  // in song time
    QVERIFY(!QDir(QDir(work.filePath(QStringLiteral("job"))).filePath(QStringLiteral("work/again"))).exists());
    // Listening again failing is not the song failing.
    qputenv("FKS_FAKE_PART_WORDS", "error");
    QTemporaryDir work2;
    MakeJob failing(*EngineSetup::load(m_engine, nullptr), m_song, work2.filePath(QStringLiteral("job")));
    failing.setWordsToTime(linesFromText(QStringLiteral("a little tune\nsing it again")));
    QCOMPARE(runJob(failing).stage, MakeJob::Stage::Done);
    QCOMPARE(failing.listenedAgain(), MakeJob::Again::Failed);
    // The packaged check takes this as a failure.
    const QList<HeardWord> firstHeard = {HeardWord{QStringLiteral("a"), 1000, 1200, 0.9}};
    QCOMPARE(heardWithListeningAgain(failing, firstHeard, nullptr, &againError).size(), 1);
    QVERIFY(!againError.isEmpty());
    QVERIFY(!readHeardAgain(failing.heardAgainJson(), &parts, &heard) || heard.isEmpty());
}

// fks-make-song makes songs the way the program does: words it gives that
// the first listening missed are listened for again.
void TestSongMakerEngine::theToolListensAgainToo()
{
    QTemporaryDir out;
    const QString lyrics = out.filePath(QStringLiteral("words.txt"));
    {
        QFile f(lyrics);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("a little tune\nsing it again\n");
    }
    const auto run = [&](const QByteArray& partWords, QString* output) {
        QProcess tool;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("FKS_FAKE_ENGINE"), QStringLiteral("ok"));
        env.insert(QStringLiteral("FKS_FAKE_PART_WORDS"), QString::fromUtf8(partWords));
        tool.setProcessEnvironment(env);
        tool.setProcessChannelMode(QProcess::MergedChannels);
        tool.start(QStringLiteral(FKS_MAKE_SONG),
                   {QStringLiteral("--engine"), m_engine, QStringLiteral("--lyrics"), lyrics, QStringLiteral("--title"),
                    QStringLiteral("Tool Song"), QStringLiteral("--artist"), QStringLiteral("Test Band"),
                    QStringLiteral("--out"), out.filePath(QStringLiteral("songs")), m_song});
        if (!tool.waitForFinished(120000))
            tool.kill();
        *output = QString::fromUtf8(tool.readAll());
        return tool.exitStatus() == QProcess::NormalExit ? tool.exitCode() : -1;
    };
    QString output;
    QCOMPARE(run("sing:300:600,it:600:800,again:800:1200", &output), 0);
    QVERIFY2(output.contains(QStringLiteral("Listened again to 1 part(s)")), qPrintable(output));
    QVERIFY2(output.contains(QStringLiteral("0 line(s) to check by hand")), qPrintable(output));
    // Not heard even then: the line is never guessed, and nothing is saved.
    QCOMPARE(run("error", &output), 3);
    QVERIFY2(output.contains(QStringLiteral("1 line(s) to check by hand")), qPrintable(output));
}

// The engine stuck on a part is stopped after a while; the rest still runs.
void TestSongMakerEngine::aPartTheEngineIsStuckOnIsGivenUp()
{
    qputenv("FKS_FAKE_PART_WORDS", "hang");
    QTemporaryDir work;
    PartListener listener(*EngineSetup::load(m_engine, nullptr), m_song, {{0, 1500}, {2000, 3500}},
                          work.filePath(QStringLiteral("parts")));
    listener.setPartDeadlineMs(800);
    QSignalSpy finished(&listener, &PartListener::finished);
    QElapsedTimer clock;
    clock.start();
    listener.start();
    QVERIFY(finished.wait(30000));
    QVERIFY(clock.elapsed() < 20000);
    QCOMPARE(listener.partsTimedOut(), 2);
    QVERIFY(listener.heard().isEmpty());
    QVERIFY(!listener.error().isEmpty());  // said plainly, nothing changed
}


namespace {

// An engine folder that can also time the words to the singing.
QString makeAligningEngine(const QString& root)
{
    const QString folder = makeEngineFolder(root);
    touch(QDir(folder).filePath(QStringLiteral("fks_align.py")));
    QFile json(QDir(folder).filePath(QStringLiteral("engine.json")));
    if (!json.open(QIODevice::WriteOnly))
        qFatal("cannot write engine.json");
    json.write(QStringLiteral(R"({"format":1,"python":"%1","separateScript":"fks_separate.py",
        "whisperCli":"%1","whisperModel":"model.bin","vadModel":"vad.bin","torchHome":"torch",
        "alignScript":"fks_align.py"})")
                   .arg(QStringLiteral(FKS_FAKE_ENGINE)).toUtf8());
    return folder;
}

} // namespace

// With the engine's word timer, the typed words are timed to the singing
// itself, as a stage of their own, before saving.
void TestSongMakerEngine::wordsAreTimedToTheSinging()
{
    QTemporaryDir root;
    const QString engine = makeAligningEngine(root.path());
    QString why;
    const auto setup = EngineSetup::load(engine, &why);
    QVERIFY2(setup, qPrintable(why));
    QVERIFY(setup->alignScript.endsWith(QStringLiteral("fks_align.py")));
    QTemporaryDir work;
    MakeJob job(*setup, m_song, work.filePath(QStringLiteral("job")));
    const QList<LyricLine> typed = linesFromText(QStringLiteral("a little tune"));
    job.setWordsToTime(typed);
    const Run run = runJob(job);
    QCOMPARE(run.stage, MakeJob::Stage::Done);
    QCOMPARE(run.stages, (QStringList{QStringLiteral("Reading the music"),
                                       QStringLiteral("Separating the voice from the music"),
                                       QStringLiteral("Listening to the words"),
                                       QStringLiteral("Timing the words to the singing"),
                                       QStringLiteral("Saving the music without the voice"),
                                       QStringLiteral("Finding the beat"), QStringLiteral("Finished")}));
    for (int i = 1; i < run.progress.size(); ++i)
        QVERIFY2(run.progress[i] >= run.progress[i - 1], "progress went backwards");
    QCOMPARE(job.timedToVoice(), MakeJob::VoiceTimed::Done);
    // Heard: 1000, 1200, 1600; the word timer: 1000, 1400, 1800.
    QList<LyricLine> lines = typed;
    alignLyrics(lines, heardWordsFromWhisperJson(readAll(job.heardJson())));
    VoiceTimingReport report;
    QString error;
    QVERIFY2(timeFromVoiceFile(lines, job.voiceTimingJson(), job.durationMs(), &report, &error), qPrintable(error));
    QCOMPARE(report.timed, QList<int>{0});
    QCOMPARE(lines[0].words[1].startMs, 1400);
    QCOMPARE(lines[0].words[2].startMs, 1800);
    QVERIFY(!QDir(work.filePath(QStringLiteral("job/work/timing"))).exists());
    // No words to time (the computer writes them): no stage.
    QTemporaryDir work2;
    MakeJob listening(*setup, m_song, work2.filePath(QStringLiteral("job")));
    QVERIFY(!runJob(listening).stages.contains(QStringLiteral("Timing the words to the singing")));
    QCOMPARE(listening.timedToVoice(), MakeJob::VoiceTimed::NotAvailable);
    // The word timer named but missing: the engine is not set up.
    QFile::remove(QDir(engine).filePath(QStringLiteral("fks_align.py")));
    QVERIFY(!EngineSetup::load(engine, &why));
    QVERIFY(why.contains(QStringLiteral("fks_align.py")));
}

// The word timer failing, or giving something that cannot be used, is not
// the song failing: the words keep the timing heard.
void TestSongMakerEngine::wordTimerProblemsAreNotTheSongFailing()
{
    QTemporaryDir root;
    const auto setup = EngineSetup::load(makeAligningEngine(root.path()), nullptr);
    QVERIFY(setup);
    for (const QByteArray mode : {QByteArray("error"), QByteArray("missing")}) {
        qputenv("FKS_FAKE_ALIGN", mode);
        QTemporaryDir work;
        MakeJob job(*setup, m_song, work.filePath(QStringLiteral("job")));
        job.setWordsToTime(linesFromText(QStringLiteral("a little tune")));
        QCOMPARE(runJob(job).stage, MakeJob::Stage::Done);
        QCOMPARE(job.timedToVoice(), MakeJob::VoiceTimed::Failed);
        QVERIFY(!QFile::exists(job.voiceTimingJson()));
        QList<LyricLine> lines = linesFromText(QStringLiteral("a little tune"));
        QString error;
        QVERIFY(!timeFromVoiceFile(lines, job.voiceTimingJson(), job.durationMs(), nullptr, &error));
        QVERIFY(error.isEmpty());
    }
}

// The word timer on a song's kept voice (an MP3, converted first): stopped
// at once when asked, and given up when it takes too long.
void TestSongMakerEngine::wordTimerCanBeStoppedAndGivenUp()
{
    QTemporaryDir root;
    const auto setup = EngineSetup::load(makeAligningEngine(root.path()), nullptr);
    QVERIFY(setup);
    const QList<LyricLine> lines = linesFromText(QStringLiteral("a little tune"));
    {
        QTemporaryDir work;
        VoiceTimer timer(*setup, m_song, lines, 4000, work.path(), 26);
        QSignalSpy finished(&timer, &VoiceTimer::finished);
        timer.start();
        QVERIFY(timer.isRunning());
        QVERIFY(finished.wait(30000));
        QVERIFY2(timer.error().isEmpty(), qPrintable(timer.error()));
        QCOMPARE(timer.timing().lines.size(), 1);
        QCOMPARE(timer.timing().lines[0][1].startMs, 1400 - 26);  // the MP3's delay taken off
        QVERIFY(!QFile::exists(QDir(work.path()).filePath(QStringLiteral("voice.wav"))));
    }
    qputenv("FKS_FAKE_ALIGN", "hang");
    {
        QTemporaryDir work;
        VoiceTimer timer(*setup, m_song, lines, 4000, work.path(), 26);
        QSignalSpy finished(&timer, &VoiceTimer::finished);
        connect(&timer, &VoiceTimer::changed, &timer, [&timer] {
            if (timer.isRunning() && timer.progress() > 0.1)
                timer.cancel();
        });
        QElapsedTimer clock;
        clock.start();
        timer.start();
        QVERIFY(finished.wait(30000));
        QVERIFY(timer.wasCancelled());
        QVERIFY(timer.error().isEmpty());
        QVERIFY(clock.elapsed() < 20000);
    }
    // The deadline counts from the start, converting the voice included (the
    // word timer itself would finish at once).
    qunsetenv("FKS_FAKE_ALIGN");
    {
        QTemporaryDir work;
        VoiceTimer timer(*setup, m_song, lines, 4000, work.path(), 26);
        timer.setDeadlineMs(1);
        QSignalSpy finished(&timer, &VoiceTimer::finished);
        timer.start();
        QVERIFY(finished.wait(30000));
        QVERIFY(timer.error().contains(QStringLiteral("too long")));
        QTRY_VERIFY_WITH_TIMEOUT(!QFile::exists(QDir(work.path()).filePath(QStringLiteral("voice.wav"))), 5000);
        QVERIFY(!QFile::exists(timer.resultFile()));
    }
    qputenv("FKS_FAKE_ALIGN", "hang");
    {
        QTemporaryDir work;
        VoiceTimer timer(*setup, m_song, lines, 4000, work.path());
        timer.setDeadlineMs(1500);
        QSignalSpy finished(&timer, &VoiceTimer::finished);
        timer.start();
        QVERIFY(finished.wait(30000));
        QVERIFY(!timer.wasCancelled());
        QVERIFY(timer.error().contains(QStringLiteral("too long")));
    }
}

QTEST_GUILESS_MAIN(TestSongMakerEngine)
#include "tst_songmakerengine.moc"
