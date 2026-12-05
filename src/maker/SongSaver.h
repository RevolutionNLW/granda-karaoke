#pragma once

#include "maker/KaraokeProject.h"

#include <QString>
#include <QStringList>

// Saving songs made by the Karaoke Song Maker into the program's own
// "My Karaoke Songs" folder. Each song has a folder of its own:
//
//   My Karaoke Songs/<Artist - Title>/<Artist - Title>.mp3   (instrumental, ID3 tags)
//                                    /<Artist - Title>.cdg   (lyrics)
//                                    /<Artist - Title>.fkslyrics (modern lyrics)
//                                    /<Artist - Title>.fksproj (the editable project)
//                                    /<Artist - Title>.voice.mp3 (the voice alone, to
//                                     listen to when checking; never exported, and
//                                     not a song: it has no CD+G)
//
// The three files always belong together: a song folder is built completely
// in the program's own hidden folder "My Karaoke Songs/.fks-maker" (song
// names never start with a dot), checked, and only then moved into place
// with one rename, so after any interruption a song is either all there (old
// or new version) or not there at all.
namespace maker {

struct SavedSong {
    QString folder;
    QString mp3Path;
    QString cdgPath;
    QString projectPath;
    QString note;  // e.g. saved under another name because the name was taken
};

// Every lyric line must be timed. The instrumental MP3 is copied with title
// and artist tags; the CD+G is written from the project's lyrics.
// voiceMp3: the voice alone (optional).
bool saveNewSong(KaraokeProject project, const QString& instrumentalMp3, const QString& songsFolder,
                 SavedSong* saved, QString* error, const QString& voiceMp3 = {});

// After editing a saved song (its project file): the whole song folder is
// written again (CD+G, MP3 tags, project) and swapped in for the old one.
// newInstrumentalMp3: music made again, to use instead of the song's own
// (optional); the voice alone is kept as it is.
bool updateSavedSong(KaraokeProject project, const QString& projectPath, QString* error,
                     const QString& newInstrumentalMp3 = {});

// Puts right what an interrupted save left (an old version moved aside but
// not replaced is put back; unfinished staging goes). Returns, in plain
// words, anything that could not be put right.
QStringList recoverSongsFolder(const QString& songsFolder);

// The project files of the saved songs (one per song folder).
QStringList savedSongProjects(const QString& songsFolder);

// The SHA-256 of a file (for recognising the original recording later).
QByteArray fileSha256(const QString& path);

} // namespace maker
