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

// Every time moved by kMp3LyricsOffsetMs (so the last words may end up to
// that much after durationMs, as the MP3's audio does). The lyrics must have
// complete times (completeTimes()).
SongLyrics forPlayback(const SongLyrics& lyrics);

// The count-in dots of a project as the player meets them (dot times and
// entrance moved like the words).
struct PlaybackCountIn {
    QList<qint64> dotsMs;
    qint64 entranceMs = 0;
};
QList<PlaybackCountIn> countInsForPlayback(const KaraokeProject& project);

// The CD+G of a project (with its count-ins).
QByteArray cdgFor(const KaraokeProject& project);

// The modern lyrics of a project for the MP3 whose audio has this SHA-256
// (lyrics::mp3AudioSha256).
lyrics::ModernLyrics modernLyricsFor(const KaraokeProject& project, const QByteArray& audioSha256,
                                     const QString& mp3FileName);

} // namespace maker
