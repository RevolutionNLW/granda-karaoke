#include "maker/PartListener.h"

#include "maker/AudioConvert.h"
#include "maker/BeatTracker.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QTimer>
#include <QtEndian>

#include <algorithm>
#include <cmath>

namespace maker {

namespace {

constexpr int kRate = 16000;  // what whisper.cpp listens to

QString partPath(const QString& work, int index, const char* ext)
{
    return QDir(work).filePath(QStringLiteral("part-%1.%2").arg(index).arg(QLatin1String(ext)));
}

// 16-bit PCM, 16 kHz, mono.
bool writeWav(const QString& path, const float* samples, qint64 count)
{
    QByteArray data;
    data.resize(count * 2);
    for (qint64 i = 0; i < count; ++i) {
        const float v = std::isfinite(samples[i]) ? std::clamp(samples[i], -1.0f, 1.0f) : 0.0f;
        qToLittleEndian<qint16>(qint16(std::lround(v * 32767.0f)), data.data() + i * 2);
    }
    QByteArray head(44, '\0');
    char* h = head.data();
    memcpy(h, "RIFF", 4);
    qToLittleEndian<quint32>(quint32(36 + data.size()), h + 4);
    memcpy(h + 8, "WAVEfmt ", 8);
    qToLittleEndian<quint32>(16, h + 16);
    qToLittleEndian<quint16>(1, h + 20);  // PCM
    qToLittleEndian<quint16>(1, h + 22);  // mono
    qToLittleEndian<quint32>(kRate, h + 24);
    qToLittleEndian<quint32>(kRate * 2, h + 28);
    qToLittleEndian<quint16>(2, h + 32);
    qToLittleEndian<quint16>(16, h + 34);
    memcpy(h + 36, "data", 4);
    qToLittleEndian<quint32>(quint32(data.size()), h + 40);
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(head) == head.size() && file.write(data) == data.size()
           && file.commit();
}

} // namespace

PartListener::PartListener(EngineSetup setup, QString audio, QList<TimeSpan> parts, QString workFolder, qint64 lateMs,
                           QObject* parent)
    : QObject(parent)
    , m_setup(std::move(setup))
    , m_audio(std::move(audio))
    , m_parts(std::move(parts))
    , m_work(std::move(workFolder))
    , m_lateMs(lateMs)
{
}

PartListener::~PartListener()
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

double PartListener::progress() const
{
    if (m_parts.isEmpty())
        return m_running ? 0.0 : 1.0;
    return std::clamp(double(std::max(0, m_current)) / double(m_parts.size()), 0.0, 1.0);
}

QList<HeardWord> PartListener::heard() const
{
    QList<HeardWord> all;
    for (const QList<HeardWord>& part : m_heardByPart)
        all += part;
    std::stable_sort(all.begin(), all.end(),
                     [](const HeardWord& a, const HeardWord& b) { return a.startMs < b.startMs; });
    return all;
}

void PartListener::start()
{
    if (m_running)
        return;
    m_running = true;
    m_heardByPart = QList<QList<HeardWord>>(m_parts.size());
    if (m_parts.isEmpty()) {
        end();
        return;
    }
    if (!QDir().mkpath(m_work)) {
        end(QStringLiteral("there is no room to work in"));
        return;
    }
    // The voice at 16 kHz, then each part cut from it (in the background:
    // a few seconds for a song).
    const QPointer<PartListener> self(this);
    const auto cancelled = m_cancelled;
    const QString audio = m_audio;
    const QString work = m_work;
    const QList<TimeSpan> parts = m_parts;
    const qint64 late = m_lateMs;
    QThread* thread = QThread::create([self, cancelled, audio, work, parts, late] {
        QString error;
        const auto stopped = [cancelled] { return cancelled->load(); };
        AudioSamples voice;
        bool ok = audio.endsWith(QLatin1String(".wav"), Qt::CaseInsensitive)
                  && readWavMono(audio, kRate, &voice, nullptr, kMaxAnalysedMs, stopped) && voice.rate == kRate;
        if (!ok && !stopped()) {
            const QString converted = QDir(work).filePath(QStringLiteral("voice16k.wav"));
            ConvertControl control;
            control.stop = stopped;
            ok = convertAudio(audio, converted, AudioTarget::Wav16kMono, &error, control)
                 && readWavMono(converted, kRate, &voice, &error, kMaxAnalysedMs, stopped) && voice.rate == kRate;
            QFile::remove(converted);
        }
        for (int i = 0; ok && i < parts.size() && !stopped(); ++i) {
            const qint64 from = std::clamp<qint64>((parts[i].first + late) * kRate / 1000, 0, qint64(voice.mono.size()));
            const qint64 to = std::clamp<qint64>((parts[i].second + late) * kRate / 1000, from, qint64(voice.mono.size()));
            ok = writeWav(partPath(work, i, "wav"), voice.mono.data() + from, to - from);
        }
        if (!ok && error.isEmpty())
            error = QStringLiteral("the voice could not be read");
        QMetaObject::invokeMethod(qApp, [self, ok, error] {
            if (!self)
                return;
            if (self->m_cancelled->load()) {
                self->end();
                return;
            }
            if (!ok) {
                self->end(error);
                return;
            }
            self->listenTo(0);
        });
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    m_thread = thread;
    thread->start(QThread::LowPriority);
}

void PartListener::cancel()
{
    if (!m_running)
        return;
    m_cancelled->store(true);
    if (m_process && m_process->state() != QProcess::NotRunning) {
        m_process->kill();  // finished follows when it has ended
        return;
    }
    // Cutting the parts: it sees the flag and reports back.
}

void PartListener::listenTo(int index)
{
    m_current = index;
    emit changed();
    if (index >= m_parts.size()) {
        end();
        return;
    }
    QStringList arguments = {QStringLiteral("-m"), m_setup.whisperModel,
                             QStringLiteral("-f"), partPath(m_work, index, "wav"),
                             QStringLiteral("-ojf"), QStringLiteral("-of"),
                             QDir(m_work).filePath(QStringLiteral("part-%1").arg(index)),
                             QStringLiteral("-nfa"), QStringLiteral("-dtw"), m_setup.whisperDtw,
                             QStringLiteral("-mc"), QStringLiteral("0"),  // as MakeJob::listen
                             QStringLiteral("-pp"), QStringLiteral("-np")};
    if (!m_setup.language.isEmpty())
        arguments << QStringLiteral("-l") << m_setup.language;
    auto* process = new QProcess(this);
    m_process = process;
    process->setWorkingDirectory(m_work);
    process->setProcessChannelMode(QProcess::MergedChannels);
    connect(process, &QProcess::readyRead, process, [process] { process->readAll(); });
    connect(process, &QProcess::finished, this, [this, process, index](int exitCode, QProcess::ExitStatus status) {
        if (process != m_process)
            return;
        m_process = nullptr;
        process->deleteLater();
        if (m_cancelled->load()) {
            end();
            return;
        }
        QFile json(partPath(m_work, index, "json"));
        if (status == QProcess::NormalExit && exitCode == 0 && json.open(QIODevice::ReadOnly)) {
            QString error;
            const TimeSpan part = m_parts[index];
            m_heardByPart[index] = heardInPart(json.readAll(), part.first, part.first, part.second, &error);
            if (error.isEmpty())
                ++m_listened;
        }
        listenTo(index + 1);
    });
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart || process != m_process)
            return;
        m_process = nullptr;
        process->deleteLater();
        end(m_cancelled->load() ? QString() : QStringLiteral("part of the Song Maker engine could not be started"));
    });
    // A part the engine gets stuck on is given up (the rest still count).
    const qint64 length = m_parts[index].second - m_parts[index].first;
    const qint64 deadline = m_deadlineMs > 0 ? m_deadlineMs : std::min<qint64>(60000 + 4 * length, 600000);
    auto* timer = new QTimer(process);
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, this, [this, process] {
        if (process != m_process || process->state() == QProcess::NotRunning)
            return;
        ++m_timedOut;
        qWarning("Song Maker: listening to a part took too long; it was stopped");
        process->kill();  // finished follows: no words from this part
    });
    timer->start(int(deadline));
    process->start(m_setup.whisperCli, arguments);
}

void PartListener::end(const QString& error)
{
    if (!m_running)
        return;
    m_running = false;
    if (!m_cancelled->load() && m_listened == 0 && !m_parts.isEmpty())
        m_error = error.isEmpty() ? QStringLiteral("the engine could not listen to the voice") : error;
    m_current = int(m_parts.size());
    emit changed();
    emit finished();
}

} // namespace maker
