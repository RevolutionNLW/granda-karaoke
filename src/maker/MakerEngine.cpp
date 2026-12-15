#include "maker/MakerEngine.h"

#include "maker/MusicMethods.h"

#include "maker/AudioConvert.h"
#include "maker/BeatTracker.h"
#include "maker/LyricsAlignment.h"
#include "maker/PartListener.h"
#include "maker/SoundLevel.h"
#include "maker/VoiceTimer.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QDebug>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QThread>
#include <QTimer>

namespace maker {

namespace {

// Rough processing seconds per minute of music on the reference Mac (M5,
// Apple GPU), used for estimates before a stage has measured itself.
double expectedSecondsPerMinute(MakeJob::Stage stage, const QString& method = {})
{
    // Both models (measured: 37 s + 114 s for a 3 min 20 s song).
    if (stage == MakeJob::Stage::Separating && musicMethodNeedsRoformer(method))
        return 46.0;
    switch (stage) {
    case MakeJob::Stage::Reading:
        return 1.0;
    case MakeJob::Stage::Separating:
        return 12.0;
    case MakeJob::Stage::Listening:
        return 6.0;
    case MakeJob::Stage::ListeningAgain:
        return 1.0;
    case MakeJob::Stage::TimingToVoice:
        return 1.5;
    case MakeJob::Stage::Encoding:
        return 2.0;
    case MakeJob::Stage::Analysing:
        return 0.5;
    default:
        return 0.0;
    }
}

const MakeJob::Stage kOrder[] = {MakeJob::Stage::Reading,        MakeJob::Stage::Separating,
                                 MakeJob::Stage::Listening,      MakeJob::Stage::ListeningAgain,
                                 MakeJob::Stage::TimingToVoice,  MakeJob::Stage::Encoding,
                                 MakeJob::Stage::Analysing};

} // namespace

QString EngineSetup::defaultFolder(const QString& dataFolder)
{
    return QDir(dataFolder).filePath(QStringLiteral("maker-engine"));
}

std::optional<EngineSetup> EngineSetup::load(const QString& folder, QString* why)
{
    const auto fail = [why](const QString& text) -> std::optional<EngineSetup> {
        if (why)
            *why = text;
        return std::nullopt;
    };
    QFile file(QDir(folder).filePath(QStringLiteral("engine.json")));
    if (!file.open(QIODevice::ReadOnly))
        return fail(QStringLiteral("the Song Maker engine is not installed on this computer"));
    const QJsonObject o = QJsonDocument::fromJson(file.readAll()).object();
    if (o.value(QStringLiteral("format")).toInt() != 1)
        return fail(QStringLiteral("the Song Maker engine's settings cannot be read"));
    const QDir base(folder);
    const auto path = [&](const char* key) {
        const QString value = o.value(QLatin1String(key)).toString();
        return value.isEmpty() ? QString() : base.absoluteFilePath(value);
    };
    EngineSetup s;
    s.folder = folder;
    s.python = path("python");
    s.separateScript = path("separateScript");
    s.alignScript = path("alignScript");
    s.torchHome = path("torchHome");
    s.whisperCli = path("whisperCli");
    s.whisperModel = path("whisperModel");
    s.vadModel = path("vadModel");
    s.roformerModel = path("roformerModel");
    if (o.contains(QStringLiteral("musicWays"))) {
        const QJsonValue ways = o.value(QStringLiteral("musicWays"));
        if (!ways.isArray())
            return fail(QStringLiteral("the Song Maker engine's settings cannot be read"));
        for (const QJsonValue& way : ways.toArray()) {
            if (!way.isString() || way.toString().isEmpty())
                return fail(QStringLiteral("the Song Maker engine's settings cannot be read"));
            s.musicWays << way.toString();
        }
        if (s.musicWays.isEmpty())
            return fail(QStringLiteral("the Song Maker engine's settings cannot be read"));
    } else {
        s.musicWays = {QStringLiteral("difference"), QStringLiteral("stems"), QStringLiteral("ensemble")};
    }
    if (o.contains(QStringLiteral("separationModel")))
        s.separationModel = o.value(QStringLiteral("separationModel")).toString();
    if (o.contains(QStringLiteral("whisperDtw")))
        s.whisperDtw = o.value(QStringLiteral("whisperDtw")).toString();
    if (o.contains(QStringLiteral("language")))
        s.language = o.value(QStringLiteral("language")).toString();
    for (const QString& required : {s.python, s.separateScript, s.whisperCli, s.whisperModel, s.vadModel}) {
        if (required.isEmpty() || !QFileInfo::exists(required))
            return fail(QStringLiteral("part of the Song Maker engine is missing (%1)")
                            .arg(required.isEmpty() ? QStringLiteral("not set") : QFileInfo(required).fileName()));
    }
    // (Optional: named, it must be there.)
    for (const QString& optional : {s.alignScript, s.roformerModel}) {
        if (!optional.isEmpty() && !QFileInfo::exists(optional))
            return fail(QStringLiteral("part of the Song Maker engine is missing (%1)").arg(QFileInfo(optional).fileName()));
    }
    return s;
}

bool EngineSetup::canMake(const QString& method) const
{
    const QString way = engineMusicMethod(method);
    if (!isMusicMethod(method.isEmpty() ? QStringLiteral("difference") : method) || !musicWays.contains(way))
        return false;
    return !musicMethodNeedsRoformer(way) || !roformerModel.isEmpty();
}

MakeJob::MakeJob(EngineSetup setup, QString source, QString workFolder, QObject* parent)
    : QObject(parent)
    , m_setup(std::move(setup))
    , m_source(std::move(source))
    , m_work(std::move(workFolder))
    , m_cancelled(std::make_shared<std::atomic_bool>(false))
{
}

MakeJob::~MakeJob()
{
    m_cancelled->store(true);
    // A conversion sees the flag within a fraction of a second; it must be
    // over before the job (and the application) goes away.
    if (m_thread)
        m_thread->wait();
    if (m_process) {
        m_process->disconnect(this);
        m_process->kill();
        m_process->waitForFinished(3000);
    }
    delete m_listener;  // waits for its work and ends its process
    delete m_voiceTimer;
}

double MakeJob::stageWeight(Stage stage)
{
    switch (stage) {
    case Stage::Reading:
        return 0.03;
    case Stage::Separating:
        return 0.62;
    case Stage::Listening:
        return 0.22;
    case Stage::ListeningAgain:
        return 0.03;
    case Stage::TimingToVoice:
        return 0.03;
    case Stage::Encoding:
        return 0.05;
    case Stage::Analysing:
        return 0.02;
    default:
        return 0.0;
    }
}

QString MakeJob::stageText() const
{
    switch (m_stage) {
    case Stage::Waiting:
        return QStringLiteral("Getting ready");
    case Stage::Reading:
        return QStringLiteral("Reading the music");
    case Stage::Separating:
        return QStringLiteral("Separating the voice from the music");
    case Stage::Listening:
        return QStringLiteral("Listening to the words");
    case Stage::ListeningAgain:
        return QStringLiteral("Listening again where the words were missed");
    case Stage::TimingToVoice:
        return QStringLiteral("Timing the words to the singing");
    case Stage::Encoding:
        return QStringLiteral("Saving the music without the voice");
    case Stage::Analysing:
        return QStringLiteral("Finding the beat");
    case Stage::Done:
        return QStringLiteral("Finished");
    case Stage::Failed:
        return QStringLiteral("Stopped by a problem");
    case Stage::Cancelled:
        return QStringLiteral("Cancelled");
    }
    return {};
}

double MakeJob::expectedSeconds(Stage stage) const
{
    // (Only the music: nothing is listened to. The computer writing the
    // words: listened to twice.)
    if (m_musicOnly
        && (stage == Stage::Listening || stage == Stage::ListeningAgain || stage == Stage::TimingToVoice))
        return 0;
    const double times = stage == Stage::Listening && m_wordsToTime.isEmpty() ? 2.0 : 1.0;
    return times * expectedSecondsPerMinute(stage, m_method) * m_durationMs / 60000.0;
}

int MakeJob::secondsLeft() const
{
    if (m_durationMs <= 0 || m_stage == Stage::Done || m_stage == Stage::Failed || m_stage == Stage::Cancelled)
        return -1;
    double left = 0;
    bool after = false;
    for (const Stage s : kOrder) {
        if (s == m_stage) {
            const double elapsed = m_stageClock.isValid() ? m_stageClock.elapsed() / 1000.0 : 0.0;
            const double expected = expectedSeconds(s);
            left += m_stageFraction > 0.05 ? elapsed * (1 - m_stageFraction) / m_stageFraction
                                           : std::max(0.0, expected - elapsed);
            after = true;
        } else if (after) {
            left += expectedSeconds(s);
        }
    }
    return int(left + 0.5);
}

QString MakeJob::instrumentalMp3() const { return QDir(m_work).filePath(QStringLiteral("instrumental.mp3")); }
QString MakeJob::vocalsWav() const { return QDir(m_work).filePath(QStringLiteral("sep/vocals.wav")); }
QString MakeJob::voiceMp3() const { return QDir(m_work).filePath(QStringLiteral("voice.mp3")); }
QString MakeJob::levelJson() const { return QDir(m_work).filePath(QStringLiteral("level.json")); }

void MakeJob::setInstrumentalMethod(const QString& method, bool musicOnly)
{
    m_method = engineMusicMethod(method);
    m_musicOnly = musicOnly;
}
QString MakeJob::heardJson() const { return QDir(m_work).filePath(QStringLiteral("heard.json")); }
QString MakeJob::heardCheckJson() const { return QDir(m_work).filePath(QStringLiteral("heard-check.json")); }
QString MakeJob::heardAgainJson() const { return QDir(m_work).filePath(QStringLiteral("heard-again.json")); }
QString MakeJob::analysisJson() const { return QDir(m_work).filePath(QStringLiteral("analysis.json")); }
QString MakeJob::voiceTimingJson() const { return QDir(m_work).filePath(QStringLiteral("voice-timing.json")); }

void MakeJob::setStage(Stage stage)
{
    m_stage = stage;
    m_stageFraction = 0;
    m_partFrom = 0;
    m_partSpan = 1;
    m_stageClock.restart();
    double before = 0;
    for (const Stage s : kOrder) {
        if (s == stage)
            break;
        before += stageWeight(s);
    }
    if (stage == Stage::Done)
        before = 1.0;
    if (stage != Stage::Failed && stage != Stage::Cancelled)
        m_progress = before;
    emit changed();
}

void MakeJob::setStageProgress(double fraction)
{
    fraction = m_partFrom + qBound(0.0, fraction, 1.0) * m_partSpan;
    if (fraction < m_stageFraction)
        return;  // never backwards
    m_stageFraction = fraction;
    double before = 0;
    for (const Stage s : kOrder) {
        if (s == m_stage)
            break;
        before += stageWeight(s);
    }
    m_progress = before + stageWeight(m_stage) * fraction;
    emit changed();
}

void MakeJob::fail(const QString& why)
{
    if (m_stage == Stage::Failed || m_stage == Stage::Cancelled || m_stage == Stage::Done)
        return;
    m_message = why;
    setStage(Stage::Failed);
    emit finished();
}

void MakeJob::start()
{
    if (m_stage != Stage::Waiting)
        return;
    m_clock.start();
    // Before anything is read or written: an engine that cannot make the
    // music this way.
    if (!m_setup.canMake(m_method)) {
        fail(QStringLiteral("the Song Maker engine needs setting up again to make the music with %1")
                 .arg(musicMethodLabel(m_method)));
        return;
    }
    if (!QDir().mkpath(QDir(m_work).filePath(QStringLiteral("sep")))) {
        fail(QStringLiteral("there is no room to work in (%1)").arg(QDir::toNativeSeparators(m_work)));
        return;
    }
    read();
}

void MakeJob::cancel()
{
    if (m_stage == Stage::Done || m_stage == Stage::Failed || m_stage == Stage::Cancelled)
        return;
    m_cancelled->store(true);
    if (m_listener && m_listener->isRunning()) {
        m_listener->cancel();  // finished when it has stopped
        return;
    }
    if (m_voiceTimer && m_voiceTimer->isRunning()) {
        m_voiceTimer->cancel();  // finished when it has stopped
        return;
    }
    if (m_process && m_process->state() != QProcess::NotRunning) {
        m_process->terminate();
        const QPointer<QProcess> process = m_process;
        QTimer::singleShot(3000, this, [process] {
            if (process && process->state() != QProcess::NotRunning)
                process->kill();
        });
        return;  // finished when the process has ended
    }
    if (m_stage == Stage::Waiting) {
        setStage(Stage::Cancelled);
        emit finished();
    }
    // A conversion in progress sees the flag and reports back.
}

void MakeJob::runConversion(Stage stage, const QString& input, const QString& output, int target,
                            void (MakeJob::*next)(), double partFrom, double partSpan)
{
    if (partFrom <= 0 || stage != m_stage)
        setStage(stage);
    m_partFrom = partFrom;
    m_partSpan = partSpan;
    const QPointer<MakeJob> self(this);
    const auto cancelled = m_cancelled;
    const bool measure = stage == Stage::Reading;
    // Preparing the vocal for listening is quick; its progress would only
    // make the listening bar run ahead and stop.
    const bool report = stage != Stage::Listening;
    QThread* thread = QThread::create([self, cancelled, input, output, target, next, measure, report] {
        QString error;
        ConvertControl control;
        control.stop = [cancelled] { return cancelled->load(); };
        if (report) {
            control.progress = [self](double p) {
                QMetaObject::invokeMethod(qApp, [self, p] {
                    if (self)
                        self->setStageProgress(p);
                });
            };
        }
        bool ok = convertAudio(input, output, AudioTarget(target), &error, control);
        qint64 duration = -1;
        if (ok && measure)
            duration = audioDurationMs(output, &error);
        if (ok && measure && duration <= 0)
            ok = false;
        QMetaObject::invokeMethod(qApp, [self, ok, error, duration, next] {
            if (!self)
                return;
            if (self->m_cancelled->load()) {
                self->setStage(Stage::Cancelled);
                emit self->finished();
                return;
            }
            if (!ok) {
                self->fail(error.isEmpty() ? QStringLiteral("the music could not be read") : error);
                return;
            }
            if (duration > 0)
                self->m_durationMs = duration;
            (self->*next)();
        });
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    m_thread = thread;
    thread->start(QThread::LowPriority);
}

void MakeJob::read()
{
    runConversion(Stage::Reading, m_source, QDir(m_work).filePath(QStringLiteral("mix.wav")),
                  int(AudioTarget::Wav44kStereo), &MakeJob::separate);
}

void MakeJob::separate()
{
    setStage(Stage::Separating);
    QStringList arguments = {QStringLiteral("-I"), m_setup.separateScript, QStringLiteral("--mix"),
                             QDir(m_work).filePath(QStringLiteral("mix.wav")), QStringLiteral("--out"),
                             QDir(m_work).filePath(QStringLiteral("sep")), QStringLiteral("--model"),
                             m_setup.separationModel};
    // (Only asked for when wanted: engines set up before it knew no other way.)
    if (!m_setup.canMake(m_method)) {
        fail(QStringLiteral("the Song Maker engine needs setting up again to make the music with %1")
                 .arg(musicMethodLabel(m_method)));
        return;
    }
    if (m_method != QLatin1String("difference"))
        arguments << QStringLiteral("--instrumental") << m_method;
    if (musicMethodNeedsRoformer(m_method))
        arguments << QStringLiteral("--roformer") << m_setup.roformerModel;
    startProcess(m_setup.python, arguments);
}

void MakeJob::prepareListening()
{
    QFile::remove(QDir(m_work).filePath(QStringLiteral("mix.wav")));  // not needed any more
    runConversion(Stage::Listening, vocalsWav(), QDir(m_work).filePath(QStringLiteral("vocals16k.wav")),
                  int(AudioTarget::Wav16kMono), &MakeJob::listen);
}

void MakeJob::listen()
{
    m_stageClock.restart();
    m_stageFraction = 0;
    // When the computer writes the words, this is the first half of the
    // stage; the second listening (listenToCheck) is the other.
    m_partFrom = 0;
    m_partSpan = m_wordsToTime.isEmpty() ? 0.5 : 1.0;
    startListening(QStringLiteral("heard"), {});
}

void MakeJob::listenToCheck()
{
    // Only to point out words to check, never to choose the words: a wider
    // search heard 62 % of the words the two listenings disagree on wrongly
    // in the first (and a third of all its wrong words), against a third of
    // the words whisper itself was unsure of (docs/design/
    // song-maker-transcription.md).
    m_listeningToCheck = true;
    m_partFrom = 0.5;
    m_partSpan = 0.5;
    QFile::remove(heardCheckJson());
    startListening(QStringLiteral("heard-check"), {QStringLiteral("-bs"), QStringLiteral("8"), QStringLiteral("-bo"),
                                                   QStringLiteral("8")});
}

void MakeJob::startListening(const QString& output, const QStringList& settings)
{
    QStringList arguments = {QStringLiteral("-m"), m_setup.whisperModel,
                             QStringLiteral("-f"), QDir(m_work).filePath(QStringLiteral("vocals16k.wav")),
                             QStringLiteral("-ojf"), QStringLiteral("-of"), QDir(m_work).filePath(output),
                             QStringLiteral("-nfa"), QStringLiteral("-dtw"), m_setup.whisperDtw,
                             QStringLiteral("-mc"), QStringLiteral("0"),
                             QStringLiteral("-pp"), QStringLiteral("-np")};
    arguments << settings;
    // The whole separated voice, without voice detection, and each part of
    // it heard on its own (-mc 0: not led by the words heard before).
    // Measured on five songs against their owner's typed words (docs/design/
    // song-maker-transcription.md): voice detection dropped quiet or breathy
    // singing (most of the missed words), and being led by the words before
    // repeated mishearings and made up repeats; together 23 % of the words
    // were wrong, 8.5 % without either. Times are the song's own then too.
    if (!m_setup.language.isEmpty())
        arguments << QStringLiteral("-l") << m_setup.language;
    startProcess(m_setup.whisperCli, arguments);
    // whisper.cpp reports its progress unevenly: estimate from the expected
    // time until it says it is done (each listening on its own part of the
    // stage).
    auto* ticker = new QTimer(m_process);
    QElapsedTimer clock;
    clock.start();
    connect(ticker, &QTimer::timeout, this, [this, clock] {
        const double expected = std::max(5.0, expectedSecondsPerMinute(Stage::Listening) * m_durationMs / 60000.0);
        setStageProgress(std::min(0.95, clock.elapsed() / 1000.0 / expected));
    });
    ticker->start(500);
}

void MakeJob::listenAgain()
{
    // Where the first listening missed the singing (found in the background:
    // reading the voice takes a moment).
    const QPointer<MakeJob> self(this);
    const auto cancelled = m_cancelled;
    const QString voice = QDir(m_work).filePath(QStringLiteral("vocals16k.wav"));
    const QString heardPath = heardJson();
    const QList<LyricLine> words = m_wordsToTime;
    const qint64 duration = m_durationMs;
    QThread* thread = QThread::create([self, cancelled, voice, heardPath, words, duration] {
        QList<TimeSpan> parts;
        QFile file(heardPath);
        AudioSamples samples;
        const bool read = file.open(QIODevice::ReadOnly)
                          && readWavMono(voice, 16000, &samples, nullptr, kMaxAnalysedMs,
                                         [cancelled] { return cancelled->load(); });
        if (read) {
            const QList<HeardWord> heard = heardWordsFromWhisperJson(file.readAll());
            QList<LyricLine> timed = words;
            if (!timed.isEmpty() && alignLyrics(timed, heard).tooLong)
                timed.clear();
            parts = partsToListenAgain(timed, voiceActivity(samples), heard, duration);
        }
        const bool failed = !read && !words.isEmpty();
        QMetaObject::invokeMethod(qApp, [self, parts, failed] {
            if (!self)
                return;
            if (self->m_cancelled->load()) {
                self->setStage(Stage::Cancelled);
                emit self->finished();
                return;
            }
            if (parts.isEmpty()) {
                if (failed) {
                    self->m_again = Again::Failed;
                    qWarning("Song Maker: listening again: the voice could not be read");
                }
                self->timeToVoice();
                return;
            }
            self->setStage(Stage::ListeningAgain);
            auto* listener = new PartListener(self->m_setup, QDir(self->m_work).filePath(QStringLiteral("vocals16k.wav")),
                                              parts, QDir(self->m_work).filePath(QStringLiteral("again")), 0);
            self->m_listener = listener;
            connect(listener, &PartListener::changed, self, [self, listener] {
                if (self)
                    self->setStageProgress(listener->progress());
            });
            connect(listener, &PartListener::finished, self, [self, listener] {
                if (!self)
                    return;
                if (self->m_cancelled->load()) {
                    self->setStage(Stage::Cancelled);
                    emit self->finished();
                    return;
                }
                // Not needed to make the song: what the first listening heard
                // is used as it is.
                self->m_again = Again::Failed;
                if (!listener->error().isEmpty())
                    qWarning().noquote() << "Song Maker: listening again:" << listener->error();
                else if (!writeHeardAgain(self->heardAgainJson(), listener->parts(), listener->heard()))
                    qWarning().noquote() << "Song Maker: what was heard again could not be kept";
                else
                    self->m_again = Again::Done;
                QDir(QDir(self->m_work).filePath(QStringLiteral("again"))).removeRecursively();
                self->timeToVoice();
            });
            listener->start();
        });
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    m_thread = thread;
    thread->start(QThread::LowPriority);
}

void MakeJob::timeToVoice()
{
    // The typed words timed to the singing itself (the separated voice, in
    // song time). Not needed to make the song: without it, the words are
    // timed from what was heard.
    if (m_wordsToTime.isEmpty() || m_setup.alignScript.isEmpty()) {
        encode();
        return;
    }
    setStage(Stage::TimingToVoice);
    auto* timer = new VoiceTimer(m_setup, vocalsWav(), m_wordsToTime, m_durationMs,
                                 QDir(m_work).filePath(QStringLiteral("timing")), 0);
    timer->setResultFile(voiceTimingJson());
    m_voiceTimer = timer;
    connect(timer, &VoiceTimer::changed, this, [this, timer] {
        if (timer == m_voiceTimer)
            setStageProgress(timer->progress());
    });
    connect(timer, &VoiceTimer::finished, this, [this, timer] {
        if (timer != m_voiceTimer)
            return;
        if (m_cancelled->load()) {
            setStage(Stage::Cancelled);
            emit finished();
            return;
        }
        if (timer->error().isEmpty()) {
            m_voiceTimed = VoiceTimed::Done;
        } else {
            m_voiceTimed = VoiceTimed::Failed;
            QFile::remove(voiceTimingJson());
            qWarning().noquote() << "Song Maker: timing the words to the singing:" << timer->error();
        }
        QDir(QDir(m_work).filePath(QStringLiteral("timing"))).removeRecursively();
        encode();
    });
    timer->start();
}

void MakeJob::encode()
{
    QFile::remove(QDir(m_work).filePath(QStringLiteral("vocals16k.wav")));
    const bool voiceToo = !m_musicOnly && QFileInfo::exists(vocalsWav());
    runConversion(Stage::Encoding, QDir(m_work).filePath(QStringLiteral("sep/instrumental.wav")), instrumentalMp3(),
                  int(AudioTarget::Mp3), &MakeJob::encodeVoice, 0, voiceToo ? 0.6 : 1);
}

void MakeJob::encodeVoice()
{
    // The voice alone, to listen to when checking (encoded like the music,
    // so it plays as early or late as the music does).
    if (m_musicOnly || !QFileInfo::exists(vocalsWav())) {
        analyse();
        return;
    }
    runConversion(Stage::Encoding, vocalsWav(), voiceMp3(), int(AudioTarget::Mp3), &MakeJob::analyse, 0.6, 0.4);
}

void MakeJob::analyse()
{
    setStage(Stage::Analysing);
    const QPointer<MakeJob> self(this);
    const QString instrumental = QDir(m_work).filePath(QStringLiteral("sep/instrumental.wav"));
    const QString vocals = vocalsWav();
    const QString output = analysisJson();
    const QString levelOutput = levelJson();
    const auto cancelled = m_cancelled;
    QThread* thread = QThread::create([self, cancelled, instrumental, vocals, output, levelOutput] {
        QString error;
        // How loud the music is, and whether it is clipped.
        SoundLevel level;
        if (measureLevel(instrumental, &level, &error, [cancelled] { return cancelled->load(); }))
            writeLevelFile(level, levelOutput);
        const bool ok = analyseSongFiles(instrumental, QFileInfo::exists(vocals) ? vocals : QString(), output, &error,
                                         [cancelled] { return cancelled->load(); });
        QMetaObject::invokeMethod(qApp, [self, ok, error] {
            if (!self)
                return;
            if (self->m_cancelled->load()) {
                self->setStage(Stage::Cancelled);
                emit self->finished();
                return;
            }
            // Not needed to make the song: the beat can be tapped instead.
            if (!ok)
                qWarning().noquote() << "Song Maker: the beat could not be found:" << error;
            self->finish();
        });
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    m_thread = thread;
    thread->start(QThread::LowPriority);
}

void MakeJob::finish()
{
    QFile::remove(QDir(m_work).filePath(QStringLiteral("sep/instrumental.wav")));
    setStage(Stage::Done);
    emit finished();
}

void MakeJob::startProcess(const QString& program, const QStringList& arguments)
{
    m_stdout.clear();
    m_stderrTail.clear();
    m_processError.clear();
    m_processDone = false;
    auto* process = new QProcess(this);
    m_process = process;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    if (!m_setup.torchHome.isEmpty())
        environment.insert(QStringLiteral("TORCH_HOME"), m_setup.torchHome);
    environment.insert(QStringLiteral("PYTHONNOUSERSITE"), QStringLiteral("1"));
    environment.insert(QStringLiteral("PYTORCH_ENABLE_MPS_FALLBACK"), QStringLiteral("1"));
    process->setProcessEnvironment(environment);
    process->setWorkingDirectory(m_work);
    connect(process, &QProcess::readyReadStandardOutput, this, &MakeJob::onProcessOutput);
    connect(process, &QProcess::readyReadStandardError, this, &MakeJob::onProcessOutput);
    connect(process, &QProcess::finished, this, &MakeJob::onProcessFinished);
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart && process == m_process) {
            m_process = nullptr;
            process->deleteLater();
            if (m_cancelled->load()) {
                setStage(Stage::Cancelled);
                emit finished();
            } else if (m_stage == Stage::Listening && m_listeningToCheck) {
                // The second listening is not needed to make the song.
                m_listeningToCheck = false;
                QFile::remove(heardCheckJson());
                qWarning("Song Maker: the second listening, to check the words, could not be started");
                listenAgain();
            } else {
                fail(QStringLiteral("part of the Song Maker engine could not be started"));
            }
        }
    });
    process->start(program, arguments);
}

void MakeJob::onProcessOutput()
{
    if (!m_process)
        return;
    m_stdout += m_process->readAllStandardOutput();
    const QByteArray err = m_process->readAllStandardError();
    m_stderrTail = (m_stderrTail + err).right(4096);
    // whisper.cpp: "progress = 45%"
    static const QRegularExpression percent(QStringLiteral("progress =\\s*(\\d+)%"));
    for (auto it = percent.globalMatch(QString::fromUtf8(err)); it.hasNext();)
        setStageProgress(it.next().captured(1).toInt() / 100.0 * 0.99);
    // The separation engine: one JSON object per line.
    qsizetype newline;
    while ((newline = m_stdout.indexOf('\n')) >= 0) {
        const QByteArray line = m_stdout.left(newline).trimmed();
        m_stdout.remove(0, newline + 1);
        const QJsonObject o = QJsonDocument::fromJson(line).object();
        if (o.contains(QStringLiteral("progress")))
            setStageProgress(o.value(QStringLiteral("progress")).toDouble());
        if (o.contains(QStringLiteral("error")))
            m_processError = o.value(QStringLiteral("error")).toString().left(300);
        if (o.value(QStringLiteral("done")).toBool())
            m_processDone = true;
    }
}

void MakeJob::onProcessFinished(int exitCode, QProcess::ExitStatus status)
{
    QProcess* process = m_process;
    if (!process)
        return;
    onProcessOutput();
    m_process = nullptr;
    process->deleteLater();
    if (m_cancelled->load()) {
        setStage(Stage::Cancelled);
        emit finished();
        return;
    }
    const bool ok = status == QProcess::NormalExit && exitCode == 0;
    if (m_stage == Stage::Separating) {
        if (!ok || !m_processDone || !QFileInfo::exists(vocalsWav())
            || !QFileInfo::exists(QDir(m_work).filePath(QStringLiteral("sep/instrumental.wav")))) {
            if (m_method != QLatin1String("difference") && (m_stderrTail.contains("unrecognized arguments")
                                                      || m_stderrTail.contains("--instrumental"))) {
                fail(QStringLiteral("the Song Maker engine needs setting up again to make the music the other way"));
                return;
            }
            fail(m_processError.isEmpty() ? QStringLiteral("separating the voice stopped unexpectedly")
                                          : m_processError);
            return;
        }
        if (m_musicOnly)
            encode();
        else
            prepareListening();
    } else if (m_stage == Stage::Listening) {
        if (m_listeningToCheck) {
            // Not needed to make the song: without it, nothing is pointed out.
            m_listeningToCheck = false;
            if (!ok || !QFileInfo::exists(heardCheckJson())) {
                QFile::remove(heardCheckJson());
                qWarning("Song Maker: the second listening, to check the words, failed");
            }
            listenAgain();
            return;
        }
        if (!ok || !QFileInfo::exists(heardJson())) {
            fail(QStringLiteral("listening to the words stopped unexpectedly"));
            return;
        }
        if (m_wordsToTime.isEmpty())
            listenToCheck();
        else
            listenAgain();
    }
}

QList<HeardWord> heardWithListeningAgain(const MakeJob& job, const QList<HeardWord>& first, int* parts,
                                         QString* error)
{
    QString problem;
    const QList<HeardWord> heard = withHeardAgain(first, job.heardAgainJson(), parts, &problem);
    if (job.listenedAgain() == MakeJob::Again::Failed && problem.isEmpty())
        problem = QStringLiteral("listening again where words were missed failed");
    if (error)
        *error = problem;
    return problem.isEmpty() ? heard : first;
}

} // namespace maker
