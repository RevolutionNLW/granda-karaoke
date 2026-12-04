#pragma once

#include <QByteArray>
#include <QList>
#include <QString>

// Writing finished Song Maker songs as ordinary MP3 + CD+G pairs that any
// copy of the program (or another karaoke player) can play with no Song
// Maker parts: "Artist - Title.mp3" + "Artist - Title.cdg", ID3 title and
// artist inside the MP3. Used for saving into the program's own folder and
// for "Export for Frankie's Laptop" (several songs to a folder or a karaoke
// drive, which a rescan then adds to that library).
namespace maker {

// An ID3v2.3 tag with title (TIT2) and artist (TPE1), UTF-16 text.
QByteArray id3v2Tag(const QString& title, const QString& artist);

// The MPEG audio of an MP3 file: without a leading ID3v2 tag (or tags) and a
// trailing ID3v1 tag.
QByteArray mp3Audio(const QByteArray& file);

// "Artist - Title", made safe as a file name on Windows and macOS (no
// reserved characters or names, no trailing dot or space, not too long).
QString songFileBase(const QString& artist, const QString& title);

struct ExportSong {
    QString mp3Path;  // the song's MP3 (any tags are replaced)
    QString cdgPath;  // its CD+G
    QString title;
    QString artist;
    QString lyricsPath;  // its modern lyrics (.fkslyrics), if any: copied when made for this MP3
};

struct ExportOutcome {
    enum class Status { Written, AlreadyThere, Failed };
    Status status = Status::Failed;
    QString mp3Path;  // where it is now (Written, AlreadyThere)
    QString cdgPath;
    QString detail;   // plain words for Failed (and a note for renamed copies)
};

// Writes each song into `folder`. A song with the same name and the same
// content (for the MP3: the same audio; tags changed since are kept) is left
// as it is (AlreadyThere), and a part of it that is missing (such as modern
// lyrics for a song exported before) is added without touching the rest:
// an export never replaces or removes a file. A different song with the same
// name gets " (2)", " (3)", ... Each song is written to temporary files,
// checked (the MP3's tags read back, the CD+G decoded, the modern lyrics
// matched to the MP3's audio), and only then given its name, so a failed or
// interrupted export never leaves a half-written song behind. The modern
// lyrics ("Artist - Title.fkslyrics") go with the pair when the song has
// them; the MP3 + CD+G still play on their own. Nothing else in `folder` is
// touched.
QList<ExportOutcome> exportSongs(const QList<ExportSong>& songs, const QString& folder);

} // namespace maker
