#pragma once

#include "maker/KaraokeProject.h"

#include <QString>

// Saving a song made by the Karaoke Song Maker into a library folder (the
// program's own "My Karaoke Songs"): "<Artist - Title>.mp3" and ".cdg" (a
// normal karaoke pair, see KaraokeExport.h) and "<Artist - Title>.fksproj"
// beside them, so it can be edited and exported again later.
namespace maker {

struct SavedSong {
    QString mp3Path;
    QString cdgPath;
    QString projectPath;
    QString note;  // e.g. saved under another name because the name was taken
};

// Every lyric line must be timed. The instrumental MP3 is copied (with title
// and artist tags); the CD+G is written from the project's lyrics. Nothing
// is left half-written on failure.
bool saveNewSong(KaraokeProject project, const QString& instrumentalMp3, const QString& folder,
                 SavedSong* saved, QString* error);

// After editing a saved song: its CD+G (and, if the title or artist changed,
// the MP3's tags) are written again in place, then its project.
bool updateSavedSong(KaraokeProject project, const QString& projectPath, QString* error);

// The SHA-256 of a file (for recognising the original recording later).
QByteArray fileSha256(const QString& path);

} // namespace maker
