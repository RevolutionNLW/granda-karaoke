#pragma once

#include "maker/MakerEngine.h"
#include "maker/SongLyrics.h"
#include "maker/VoiceTiming.h"

#include <QList>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QString>
#include <QThread>

#include <atomic>
#include <memory>

// Runs the Song Maker engine's word timer (fks_align.py) on a song's voice:
// the typed words are timed to the singing itself (see VoiceTiming.h).
// Everything is written inside workFolder; the voice is only read.
namespace maker {

class VoiceTimer : public QObject {
    Q_OBJECT

public:
    // voice: the separated voice (a WAV is used as it is; anything else, such
    // as the MP3 a song keeps, is converted first). lateMs: how much later
    // than the song that recording plays (an MP3's start-up delay): taken off
    // every time found. durationMs: the song's length.
    VoiceTimer(EngineSetup setup, QString voice, QList<LyricLine> lines, qint64 durationMs, QString workFolder,
               qint64 lateMs = 0, QObject* parent = nullptr);
    ~VoiceTimer() override;

    // Where the engine's result is written (default: voice-timing.json in
    // the work folder); kept after the timer is gone.
    void setResultFile(const QString& path) { m_result = path; }
    QString resultFile() const;
    // How long it may take, converting the voice included, before it is
    // stopped (default: two minutes plus the song's length, at most twenty
    // minutes).
    void setDeadlineMs(qint64 ms) { m_deadlineMs = ms; }

    void start();
    // Stops at once; finished() follows (wasCancelled()).
    void cancel();

    bool isRunning() const { return m_running; }
    bool wasCancelled() const { return m_cancelled->load(); }
    double progress() const { return m_progress; }  // 0..1
    // Why the words could not be timed (empty when they were).
    QString error() const { return m_error; }
    VoiceTiming timing() const { return m_timing; }

signals:
    void changed();
    void finished();

private:
    void run(const QString& wav);
    void end(const QString& error = {});

    EngineSetup m_setup;
    QString m_voice;
    QList<LyricLine> m_lines;
    qint64 m_durationMs = 0;
    QString m_work;
    QString m_result;
    qint64 m_lateMs = 0;
    qint64 m_deadlineMs = -1;
    bool m_running = false;
    double m_progress = 0;
    QString m_error;
    VoiceTiming m_timing;
    QByteArray m_stdout;
    QString m_engineError;
    bool m_engineDone = false;
    QPointer<QProcess> m_process;
    QPointer<QThread> m_thread;
    std::shared_ptr<std::atomic_bool> m_cancelled = std::make_shared<std::atomic_bool>(false);
    std::shared_ptr<std::atomic_bool> m_timedOut = std::make_shared<std::atomic_bool>(false);
};

} // namespace maker
