#pragma once

#include "lyrics/FksIntro.h"
#include "maker/AudioConvert.h"

#include <QByteArray>
#include <QString>

// The MP3 a song made by the Song Maker is played from when it has the FKS
// opening: exactly lyrics::kFksIntroMs of digital silence inside the MP3
// itself, then the music, unchanged in every other way. The music as it was
// made (without the opening) is kept beside it, and the project's times stay
// those of that music; only what is written for playing moves (see
// PlaybackLyrics.h).
//
// How exact it is: the music MP3 is decoded the way the player decodes it;
// the decoder's start-up delay (kMp3DecodedDelaySamples) is taken off, so
// the music's first sample is its first sample again; kFksIntroSamples of
// silence go in front; and it is encoded once more (at LAME's best quality).
// Decoded like any MP3, the new file's music therefore starts exactly
// kFksIntroMs later than the old file's did, so the same kMp3LyricsOffsetMs
// still covers the MP3's own delay, once.
namespace maker {

// Blocking (call from a background thread); GStreamer must be initialised.
// output is written whole or not at all. The input is only read.
// introMs: the opening's length (lyrics::kFksIntroMs; a whole number of
// tens of milliseconds, at most lyrics::kMaxIntroMs).
bool makeIntroMp3(const QString& musicMp3, const QString& output, QString* error,
                  const ConvertControl& control = {}, qint64 introMs = lyrics::kFksIntroMs);

// The SHA-256 of an MP3's MPEG audio (tags excluded): which music an
// opening MP3 was made from (KaraokeProject::introMadeFrom).
QByteArray musicSha256(const QString& mp3Path);

} // namespace maker
