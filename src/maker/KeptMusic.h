#pragma once

#include "maker/SoundLevel.h"

#include <QByteArray>
#include <QString>
#include <QStringList>

namespace maker {

// The music made from one recording in each way (the First Way, the Cleanest
// Way, ...), kept between sessions so that a way made once can be chosen again
// at once, without making it again. Kept in the program's data, by the
// recording's SHA-256 (the songs' folders stay as they are):
//
//   <dataFolder>/maker/kept-music/<recording SHA-256>/<way>/
//       instrumental.mp3   the MPEG audio exactly as it was made (tags left
//                          out; never decoded or encoded again)
//       level.json         its sound level
//       kept.json          the way, the recording and the music's SHA-256
//
// Only the ways a song does not use are kept: the music a saved song uses is
// its own file, not kept twice.
QString keptMusicRoot(const QString& dataFolder);

// Keeps `musicMp3` (made from the recording `recordingSha256` the way
// `method`), replacing what was kept for that way. All or nothing.
bool keepMusic(const QString& dataFolder, const QByteArray& recordingSha256, const QString& method,
               const QString& musicMp3, const SoundLevel& level, QString* error = nullptr);

// The music kept for that way, checked against what was recorded when it was
// kept; empty when there is none (or it is not whole).
QString keptMusic(const QString& dataFolder, const QByteArray& recordingSha256, const QString& method);

// The ways kept for the recording (checked as keptMusic does).
QStringList keptMethods(const QString& dataFolder, const QByteArray& recordingSha256);

// No longer kept (a song now uses it as its own music).
void forgetKeptMusic(const QString& dataFolder, const QByteArray& recordingSha256, const QString& method);

} // namespace maker
