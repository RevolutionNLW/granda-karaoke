#pragma once

#include "maker/LyricsAlignment.h"
#include "maker/MakerEngine.h"

#include <QList>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QString>
#include <QThread>

#include <atomic>
#include <memory>

// Listens to chosen parts of the separated voice, one after another, with
// the Song Maker engine's whisper.cpp, to time the words sung in them (see
// LyricsAlignment.h: "Listening again, part by part" and "Timing the words
// of lines placed by hand"). Speech detection is off: each part is known to
// be sung, and speech detection is what can miss singing. Everything is
// written inside workFolder; the recording is only read.
namespace maker {

class PartListener : public QObject {
    Q_OBJECT

public:
    // audio: the voice (a 16 kHz mono WAV is used as it is; anything else is
    // converted first). lateMs: how much later than the song the recording
    // plays (an MP3's start-up delay), so that what is heard is in song time.
    PartListener(EngineSetup setup, QString audio, QList<TimeSpan> parts, QString workFolder, qint64 lateMs = 0,
                 QObject* parent = nullptr);
    ~PartListener() override;

    void start();
    // How long the engine may take over one part before it is stopped and
    // the next part listened to (default: a minute plus four times the
    // part's length, at most ten minutes).
    void setPartDeadlineMs(qint64 ms) { m_deadlineMs = ms; }
    int partsTimedOut() const { return m_timedOut; }
    // Stops at once; finished() follows (wasCancelled()).
    void cancel();

    bool isRunning() const { return m_running; }
    bool wasCancelled() const { return m_cancelled->load(); }
    double progress() const;  // 0..1
    // Why nothing could be listened to (empty when parts were heard, or
    // when they were listened to and nothing was sung in them).
    QString error() const { return m_error; }
    // What was heard in all the parts, in song time and in order.
    QList<HeardWord> heard() const;
    // What was heard in each part (as parts()).
    QList<QList<HeardWord>> heardByPart() const { return m_heardByPart; }
    QList<TimeSpan> parts() const { return m_parts; }
    int partsListenedTo() const { return m_listened; }

signals:
    void changed();
    void finished();

private:
    void listenTo(int index);
    void end(const QString& error = {});

    EngineSetup m_setup;
    QString m_audio;
    QList<TimeSpan> m_parts;
    QString m_work;
    qint64 m_lateMs = 0;
    bool m_running = false;
    int m_current = -1;
    int m_listened = 0;
    int m_timedOut = 0;
    qint64 m_deadlineMs = -1;
    QString m_error;
    QList<QList<HeardWord>> m_heardByPart;
    QPointer<QProcess> m_process;
    QPointer<QThread> m_thread;
    std::shared_ptr<std::atomic_bool> m_cancelled = std::make_shared<std::atomic_bool>(false);
};

} // namespace maker
