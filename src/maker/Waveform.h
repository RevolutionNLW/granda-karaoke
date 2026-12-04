#pragma once

#include <QString>
#include <QtGlobal>

#include <functional>
#include <vector>

// The outline of a recording for the Song Maker's timeline: the loudest
// sample in each 10 ms, in song time.
namespace maker {

struct AudioSamples;

struct Waveform {
    static constexpr int kBucketMs = 10;
    std::vector<float> peaks;  // 0..1, one per kBucketMs from song time 0

    qint64 durationMs() const { return qint64(peaks.size()) * kBucketMs; }
    // The loudest peak between two song times.
    float peakBetween(qint64 fromMs, qint64 toMs) const;
};

// offsetMs: how much later the audio is than song time (an MP3's start-up
// delay).
Waveform waveformOf(const AudioSamples& audio, qint64 offsetMs);

// Reads any music file the program can play (blocking: a background
// thread; GStreamer must be initialised).
// stop: asked now and then; true gives up (false returned).
bool loadWaveform(const QString& path, qint64 offsetMs, Waveform* out, QString* error,
                  const std::function<bool()>& stop = {});

} // namespace maker
