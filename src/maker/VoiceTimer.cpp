#include "maker/VoiceTimer.h"

#include "maker/AudioConvert.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcessEnvironment>
#include <QSaveFile>
#include <QTimer>

#include <algorithm>

namespace maker {

VoiceTimer::VoiceTimer(EngineSetup setup, QString voice, QList<LyricLine> lines, qint64 durationMs,
                       QString workFolder, qint64 lateMs, QObject* parent)
    : QObject(parent)
    , m_setup(std::move(setup))
    , m_voice(std::move(voice))
    , m_lines(std::move(lines))
    , m_durationMs(durationMs)
    , m_work(std::move(workFolder))
    , m_lateMs(lateMs)
{
}

VoiceTimer::~VoiceTimer()
{
    m_cancelled->store(true);
    if (m_thread)
        m_thread->wait();
    if (m_process) {
        m_process->disconnect(this);
        m_process->kill();
        m_process->waitForFinished(3000);
    }
}

QString VoiceTimer::resultFile() const
{
    return m_result.isEmpty() ? QDir(m_work).filePath(QStringLiteral("voice-timing.json")) : m_result;
}

void VoiceTimer::start()
{
    if (m_running)
        return;
    m_running = true;
    if (m_setup.alignScript.isEmpty()) {
        end(QStringLiteral("the Song Maker engine needs setting up again to time words to the singing"));
        return;
    }
    if (!QDir().mkpath(m_work)) {
        end(QStringLiteral("there is no room to work in"));
        return;
    }
    QSaveFile words(QDir(m_work).filePath(QStringLiteral("words.json")));
    const QByteArray json = wordsForVoiceTiming(m_lines);
    if (!words.open(QIODevice::WriteOnly) || words.write(json) != json.size() || !words.commit()) {
        end(QStringLiteral("there is no room to work in"));
        return;
    }
    // The deadline covers everything from here, converting the voice too.
    const qint64 deadline = m_deadlineMs > 0 ? m_deadlineMs : std::min<qint64>(120000 + m_durationMs, 1200000);
    auto* timer = new QTimer(this);
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, this, [this] {
        if (!m_running)
            return;
        m_engineError = QStringLiteral("timing the words to the singing took too long");
        m_timedOut->store(true);  // converting: it stops within a moment and reports back
        if (m_process && m_process->state() != QProcess::NotRunning) {
            m_engineDone = false;
            m_process->kill();  // finished follows
        }
    });
    timer->start(int(deadline));
    if (m_voice.endsWith(QLatin1String(".wav"), Qt::CaseInsensitive)) {
        run(m_voice);
        return;
    }
    // The voice as a WAV first (in the background: a few seconds a song).
    const QPointer<VoiceTimer> self(this);
    const auto cancelled = m_cancelled;
    const auto timedOut = m_timedOut;
    const QString voice = m_voice;
    const QString wav = QDir(m_work).filePath(QStringLiteral("voice.wav"));
    QThread* thread = QThread::create([self, cancelled, timedOut, voice, wav] {
        QString error;
        ConvertControl control;
        control.stop = [cancelled, timedOut] { return cancelled->load() || timedOut->load(); };
        const bool ok = convertAudio(voice, wav, AudioTarget::Wav44kStereo, &error, control);
        QMetaObject::invokeMethod(qApp, [self, ok, error, wav] {
            if (!self)
                return;
            if (self->m_cancelled->load()) {
                self->end();
                return;
            }
            if (self->m_timedOut->load()) {
                self->end(self->m_engineError);
                return;
            }
            if (!ok) {
                self->end(error.isEmpty() ? QStringLiteral("the voice could not be read") : error);
                return;
            }
            self->m_progress = 0.1;
            emit self->changed();
            self->run(wav);
        });
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    m_thread = thread;
    thread->start(QThread::LowPriority);
}

void VoiceTimer::cancel()
{
    if (!m_running)
        return;
    m_cancelled->store(true);
    if (m_process && m_process->state() != QProcess::NotRunning) {
        m_process->kill();  // finished follows when it has ended
        return;
    }
    // Converting the voice: it sees the flag and reports back.
}

void VoiceTimer::run(const QString& wav)
{
    QFile::remove(resultFile());
    auto* process = new QProcess(this);
    m_process = process;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    if (!m_setup.torchHome.isEmpty())
        environment.insert(QStringLiteral("TORCH_HOME"), m_setup.torchHome);
    environment.insert(QStringLiteral("PYTHONNOUSERSITE"), QStringLiteral("1"));
    environment.insert(QStringLiteral("PYTORCH_ENABLE_MPS_FALLBACK"), QStringLiteral("1"));
    process->setProcessEnvironment(environment);
    process->setWorkingDirectory(m_work);
    connect(process, &QProcess::readyReadStandardOutput, this, [this, process] {
        if (process != m_process)
            return;
        m_stdout += process->readAllStandardOutput();
        qsizetype newline;
        while ((newline = m_stdout.indexOf('\n')) >= 0) {
            const QJsonObject o = QJsonDocument::fromJson(m_stdout.left(newline).trimmed()).object();
            m_stdout.remove(0, newline + 1);
            if (o.contains(QStringLiteral("progress"))) {
                m_progress = std::max(m_progress, 0.1 + 0.9 * std::clamp(o.value(QStringLiteral("progress")).toDouble(), 0.0, 1.0));
                emit changed();
            }
            if (o.contains(QStringLiteral("error")))
                m_engineError = o.value(QStringLiteral("error")).toString().left(300);
            if (o.value(QStringLiteral("done")).toBool())
                m_engineDone = true;
        }
    });
    connect(process, &QProcess::readyReadStandardError, process, [process] { process->readAllStandardError(); });
    connect(process, &QProcess::finished, this, [this, process](int exitCode, QProcess::ExitStatus status) {
        if (process != m_process)
            return;
        m_process = nullptr;
        process->deleteLater();
        if (m_cancelled->load()) {
            end();
            return;
        }
        if (status != QProcess::NormalExit || exitCode != 0 || !m_engineDone) {
            end(m_engineError.isEmpty() ? QStringLiteral("timing the words to the singing stopped unexpectedly")
                                        : m_engineError);
            return;
        }
        QFile file(resultFile());
        QString error;
        VoiceTiming timing;
        if (!file.open(QIODevice::ReadOnly)
            || !readVoiceTiming(file.read(64 * 1024 * 1024), m_lines, m_durationMs, m_lateMs, &timing, &error)) {
            end(error.isEmpty() ? QStringLiteral("the word timing could not be read") : error);
            return;
        }
        m_timing = timing;
        end();
    });
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart || process != m_process)
            return;
        m_process = nullptr;
        process->deleteLater();
        end(m_cancelled->load() ? QString() : QStringLiteral("part of the Song Maker engine could not be started"));
    });
    process->start(m_setup.python, {QStringLiteral("-I"), m_setup.alignScript, QStringLiteral("--vocals"), wav,
                                    QStringLiteral("--words"), QDir(m_work).filePath(QStringLiteral("words.json")),
                                    QStringLiteral("--out"), resultFile()});
}

void VoiceTimer::end(const QString& error)
{
    if (!m_running)
        return;
    m_running = false;
    if (!m_cancelled->load())
        m_error = error;
    QFile::remove(QDir(m_work).filePath(QStringLiteral("voice.wav")));
    m_progress = 1;
    emit changed();
    emit finished();
}

} // namespace maker
