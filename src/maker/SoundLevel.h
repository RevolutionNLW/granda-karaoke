#pragma once

#include <QJsonObject>
#include <QString>
#include <QtGlobal>

#include <functional>

// How loud the music of a song made by the Song Maker is, and whether it is
// clipped (distorted where it reached full scale): measured on the
// instrumental when the song is made (see docs/design/v0.2.0-modern-karaoke.md,
// stage F).
namespace maker {

struct SoundLevel {
    bool measured = false;
    double peakDb = -120;      // the highest sample, dB below full scale
    double loudnessDb = -120;  // the average power (RMS) over the song, dBFS
    int clips = 0;             // places where it was clipped (at least 0.1 s apart)
    qint64 clippedMs = 0;      // how long, in all, it stayed at full scale

    bool operator==(const SoundLevel&) const = default;
};

// At least this many samples in a row at full scale is clipping (a single
// full-scale sample can be a true peak).
inline constexpr int kClipRunSamples = 3;
// Clipped in this many places, or this long in all, is worth asking about.
inline constexpr int kClipsToCheck = 3;
inline constexpr qint64 kClippedMsToCheck = 50;
// Quieter than this on average is worth asking about.
inline constexpr double kQuietDb = -32;

// Reads a 16-bit PCM WAV (any rate, one or more channels) without loading it
// whole. False with *error (plain words) if it cannot be read; nothing longer
// than two hours is measured past that.
bool measureLevel(const QString& wavPath, SoundLevel* level, QString* error = nullptr,
                  const std::function<bool()>& stop = {});

// Kept in the project (and between making and saving a song). Damaged or
// missing values read as not measured.
QJsonObject levelToJson(const SoundLevel& level);
SoundLevel levelFromJson(const QJsonObject& json);
bool writeLevelFile(const SoundLevel& level, const QString& path);
SoundLevel readLevelFile(const QString& path);

} // namespace maker
