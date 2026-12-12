#pragma once

#include "lyrics/FksIntro.h"
#include "maker/KaraokeProject.h"

#include <QString>
#include <QStringList>

// Saving songs made by the Karaoke Song Maker into the program's own
// "My Karaoke Songs" folder. Each song has a folder of its own:
//
//   My Karaoke Songs/<Artist - Title>/<Artist - Title>.mp3   (what plays: the music,
//                                     with the FKS opening when it is on; ID3 tags)
//                                    /<Artist - Title>.instrumental.mp3 (with the
//                                     opening: the music as made, without it; the
//                                     editor's and the project's times; not a song)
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

// The music with the FKS opening (makeIntroMp3), made beforehand so that
// saving need not wait for it. madeFrom: musicSha256 of the music it was
// made from; lengthMs: the opening's length it was made with (it is used only
// for that music, and only when that is today's lyrics::kFksIntroMs).
struct IntroMp3 {
    QString path;
    QByteArray madeFrom;
    qint64 lengthMs = lyrics::kFksIntroMs;
};

// Every lyric line must be timed. The instrumental MP3 is copied with title
// and artist tags (with the opening: the MP3 with the opening gets them and
// the music is kept beside it as it is); the CD+G and modern lyrics are
// written from the project's lyrics, for the MP3 that plays.
// voiceMp3: the voice alone (optional). intro: the MP3 with the opening, when
// project.fksIntro (made here, which takes a few seconds, when not given).
bool saveNewSong(KaraokeProject project, const QString& instrumentalMp3, const QString& songsFolder,
                 SavedSong* saved, QString* error, const QString& voiceMp3 = {}, const IntroMp3& intro = {});

// After editing a saved song (its project file): the whole song folder is
// written again (CD+G, MP3 tags, project) and swapped in for the old one.
// newInstrumentalMp3: music made again, to use instead of the song's own
// (optional); the voice alone is kept as it is. The MP3 with the opening is
// kept when it was made from the same music; otherwise it is made again
// (from intro, when given).
bool updateSavedSong(KaraokeProject project, const QString& projectPath, QString* error,
                     const QString& newInstrumentalMp3 = {}, const IntroMp3& intro = {});

// Edit Song Details: gives a saved song another title, artist or original
// key without making anything again. The song folder and its files take the new name
// ("Artist - Title"; a name another song has gets a number, as when saving),
// the MP3's tags, the CD+G and the modern lyrics are written again with it,
// and everything else is kept (the words and their times, count-ins, the
// music and how it was made, the voice, the MP3 that plays exactly as it is,
// with its opening or without one: nothing is made or worked out again). Built beside the song and swapped in as one: after any
// interruption the song is there under its old name or its new one, never
// both and never half (recoverSongsFolder). saved: where it is now.
struct SongDetails {
    QString title;
    QString artist;
    int originalKey = -1;  // KaraokeProject::originalKey (-1: not set)
};
bool editSavedSongDetails(const QString& projectPath, const SongDetails& details, SavedSong* saved, QString* error,
                          const IntroMp3& intro = {});
// The same with the title and artist only (the original key kept).
bool renameSavedSong(const QString& projectPath, const QString& title, const QString& artist, SavedSong* saved,
                     QString* error, const IntroMp3& intro = {});

// Whether saving this project with this music (a saved song: projectPath)
// would have to make the MP3 with the opening (and so could be given one made
// beforehand).
bool introMp3Needed(const KaraokeProject& project, const QString& projectPath, const QString& musicMp3);

// Puts right what an interrupted save left (an old version moved aside but
// not replaced is put back; unfinished staging goes). Returns, in plain
// words, anything that could not be put right.
QStringList recoverSongsFolder(const QString& songsFolder);

// The project files of the saved songs (one per song folder).
QStringList savedSongProjects(const QString& songsFolder);

// The SHA-256 of a file (for recognising the original recording later).
QByteArray fileSha256(const QString& path);

} // namespace maker
