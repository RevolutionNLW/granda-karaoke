#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QTimer>

typedef struct _GstElement GstElement;

// The Song Maker editor's own player (see docs/design/v0.2.0-modern-karaoke.md,
// stage D): plays one of the song's recordings (the music without the
// voice, the original, the voice) so words and beats can be checked against
// it. Everything is in *song time* (the project's times, measured on the
// original recording): a file whose audio comes later (an MP3, by its
// start-up delay) is given that offset, so the same moment is heard
// whichever recording is chosen. GStreamer must be initialised.
namespace maker {

class PreviewAudio : public QObject {
    Q_OBJECT

public:
    // audioSinkName: a GStreamer sink to use instead of the default (tests:
    // "fakesink").
    explicit PreviewAudio(QObject* parent = nullptr, QString audioSinkName = {});
    ~PreviewAudio() override;

    // Opens a recording, paused at song time `atMs`. offsetMs: how much
    // later its audio is than song time.
    bool load(const QString& path, qint64 offsetMs, qint64 atMs = 0);
    void unload();
    bool isLoaded() const { return m_pipeline != nullptr; }
    QString path() const { return m_path; }

    void play();
    void pause();
    void toggle();
    bool isPlaying() const { return m_playing; }

    // Song time; the next position shown is this one.
    void seek(qint64 songMs);
    qint64 positionMs() const { return m_positionMs; }
    // The position this moment (asked of the audio now, not at the last
    // tick): for taps on the beat. -1 while playing and a seek has not yet
    // reached the audio (what is heard is not where the music is going):
    // a tap then is not taken.
    qint64 positionNow() const;
    // 0 until known; for an MP3 without a Xing header, an estimate.
    qint64 durationMs() const { return m_durationMs; }

    // Plays fromMs..toMs over and over (until cleared). Starts at fromMs if
    // the position is outside it.
    void setLoop(qint64 fromMs, qint64 toMs);
    void clearLoop();
    bool looping() const { return m_loopTo > m_loopFrom; }
    qint64 loopFromMs() const { return m_loopFrom; }
    qint64 loopToMs() const { return m_loopTo; }

signals:
    void positionChanged(qint64 songMs);
    void playingChanged(bool playing);
    void problem(const QString& text);

private:
    void tick();
    bool seekFile(qint64 songMs);

    QString m_sinkName;
    QString m_path;
    GstElement* m_pipeline = nullptr;
    QTimer m_timer;
    qint64 m_offsetMs = 0;
    qint64 m_positionMs = 0;
    qint64 m_durationMs = 0;
    qint64 m_pendingSeek = -1;   // asked before the file was ready
    qint64 m_seekHoldMs = -1;    // shown until the audio has got there
    QElapsedTimer m_seekClock;   // a seek that never completes is not waited for
    qint64 m_loopFrom = 0;
    qint64 m_loopTo = 0;
    bool m_ready = false;
    bool m_playing = false;
    bool m_atEnd = false;         // played to the end (Play starts again)
};

} // namespace maker
