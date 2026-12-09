#pragma once

#include "lyrics/ModernLyrics.h"
#include "maker/KaraokeProject.h"

#include <QByteArray>

// The lyrics a made song carries, as Frankie's player will meet them: the
// project's times (measured on the original recording) moved later by the
// MP3's start-up delay, so the words never run ahead of the music. Both the
// CD+G and the modern ".fkslyrics" are written from here.
namespace maker {

// LAME's encoder delay plus the MP3 decoder's (1105 samples at 44.1 kHz =
// 25.1 ms, measured on exported files; tests/tst_songmakerexport.cpp checks
// it), rounded up so lyrics are never early.
inline constexpr qint64 kMp3LyricsOffsetMs = 26;

// LAME's encoder delay plus the MP3 decoder's, in samples at 44.1 kHz (what
// kMp3LyricsOffsetMs rounds up): the decoded MP3 starts this much later than
// the audio it was encoded from.
inline constexpr int kMp3DecodedDelaySamples = 1105;

// What the exported MP3 has before the music: introMs of silence put into
// the MP3 itself (the FKS opening, lyrics::kFksIntroMs, or none). The
// project's own times stay those of the original recording; only what is
// written for playing moves.
struct PlaybackIntro {
    qint64 introMs = 0;
    qint64 shiftMs() const { return kMp3LyricsOffsetMs + introMs; }
};

// Every time moved by kMp3LyricsOffsetMs plus the introduction (so the last
// words may end up to kMp3LyricsOffsetMs after the new length, as the MP3's
// audio does); the length grows by the introduction. The lyrics must have
// complete times (completeTimes()).
SongLyrics forPlayback(const SongLyrics& lyrics, const PlaybackIntro& intro = {});

// The count-in dots of a project as the player meets them (dot times and
// entrance moved like the words).
struct PlaybackCountIn {
    QList<qint64> dotsMs;
    qint64 entranceMs = 0;
};
QList<PlaybackCountIn> countInsForPlayback(const KaraokeProject& project, const PlaybackIntro& intro = {});

// The CD+G of a project (with its count-ins; with the FKS opening first when
// intro.introMs is lyrics::kFksIntroMs).
QByteArray cdgFor(const KaraokeProject& project, const PlaybackIntro& intro = {});

// The modern lyrics of a project for the MP3 whose audio has this SHA-256
// (lyrics::mp3AudioSha256).
lyrics::ModernLyrics modernLyricsFor(const KaraokeProject& project, const QByteArray& audioSha256,
                                     const QString& mp3FileName, const PlaybackIntro& intro = {});

} // namespace maker
