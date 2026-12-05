// The Song Maker's job runner with a stand-in engine (fks-fake-engine): the
// stages, progress, results, failures and cancelling, without AI models.
#include "TestMedia.h"
#include "maker/LyricsAlignment.h"
#include "maker/BeatTracker.h"
#include "maker/MakerEngine.h"
#include <QProcess>
#include "maker/PartListener.h"
#include "maker/SoundLevel.h"

#include <QDir>
#include <QElapsedTimer>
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
    }
    void engineSettingsAreChecked();
    void aSongIsMadeStageByStage();
    void separationProblemIsReportedPlainly();
    void crashedEngineIsAFailureNotAHang();
    void cancelWhileSeparating();
    void cancelWhileListening();
    void listeningProblemIsReported();
    void theMusicIsMadeAgainOnItsOwn();
    void wordsMissedAreListenedForAgain();
    void theToolListensAgainToo();
    void aPartTheEngineIsStuckOnIsGivenUp();

private:
    QTemporaryDir m_dir;
    QString m_song;
    QString m_engine;
};

void TestSongMakerEngine::initTestCase()
{
    gst_init(nullptr, nullptr);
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

void TestSongMakerEngine::listeningProblemIsReported()
{
    qputenv("FKS_FAKE_ENGINE", "whisper-error");
    QTemporaryDir work;
    MakeJob job(*EngineSetup::load(m_engine, nullptr), m_song, work.filePath(QStringLiteral("job")));
    const Run run = runJob(job);
    QCOMPARE(run.stage, MakeJob::Stage::Failed);
    QVERIFY(job.message().contains(QStringLiteral("listening")));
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

QTEST_GUILESS_MAIN(TestSongMakerEngine)
#include "tst_songmakerengine.moc"
