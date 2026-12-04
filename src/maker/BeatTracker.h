#pragma once

#include "maker/MusicalTiming.h"

#include <QByteArray>
#include <QList>
#include <QString>

#include <utility>
#include <vector>

// Finding the beat of a song made by the Karaoke Song Maker, from its
// instrumental (no AI model: plain signal processing, a few seconds a song).
// The onset envelope (how suddenly the sound grows, in 24 bands, 100 times
// a second) gives the tempo by autocorrelation with a gentle preference for
// about 120 beats a minute; the beats are the best-fitting path through the
// envelope at about that tempo (dynamic programming, after Ellis 2007), so a
// drifting tempo is followed. Accents on the beats suggest the time
// signature and where bars begin; it is only trusted when clear.
namespace maker {

struct AudioSamples {
    std::vector<float> mono;
    int rate = 0;
};

// Reads a PCM WAV file (16- or 24-bit integer, or 32-bit float; any number
// of channels) as mono, at about `targetRate` (the file's rate divided by a
// whole number). At most two hours. False with *error otherwise.
bool readWavMono(const QString& path, int targetRate, AudioSamples* out, QString* error);

struct BeatAnalysis {
    QList<qint64> beatsMs;    // every counted beat, in order
    double bpm = 0;
    Meter meter;
    int downbeatIndex = 0;    // index in beatsMs of a beat that begins a bar
    double confidence = 0;    // how clearly there is a steady beat, 0..1
    double meterConfidence = 0;
};

BeatAnalysis analyseBeats(const AudioSamples& audio);

// The beat grid of what was found: a steady song gets a steady grid (its
// tempo fitted over the whole song), a drifting one an anchor on each beat
// (smoothed). No grid when too few beats were found.
TimingMap timingFromBeats(const BeatAnalysis& analysis);

// Where a voice is heard in a separated vocal: [start, end) spans in ms.
using TimeSpan = std::pair<qint64, qint64>;
QList<TimeSpan> voiceActivity(const AudioSamples& vocals);

// The analysis kept between finding it (in the background) and using it.
QByteArray analysisToJson(const BeatAnalysis& analysis, const QList<TimeSpan>& voice);
bool analysisFromJson(const QByteArray& json, BeatAnalysis* analysis, QList<TimeSpan>* voice);

// Reads `instrumentalWav` and `vocalsWav` (either may be empty) and writes
// the analysis to `outputJson`. Blocking (seconds); for a background thread.
bool analyseSongFiles(const QString& instrumentalWav, const QString& vocalsWav, const QString& outputJson,
                      QString* error);

} // namespace maker
