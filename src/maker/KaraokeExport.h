#pragma once

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>

#include <utility>

// Writing finished Song Maker songs as ordinary MP3 + CD+G pairs that any
// copy of the program (or another karaoke player) can play with no Song
// Maker parts: "Artist - Title.mp3" + "Artist - Title.cdg", ID3 title and
// artist inside the MP3. Used for saving into the program's own folder and
// for "Export for Frankie's Laptop" (several songs to a folder or a karaoke
// drive, which a rescan then adds to that library).
namespace maker {

// An ID3v2.3 tag with title (TIT2) and artist (TPE1), UTF-16 text, and
// (when given) which recording the song was made from (TXXX "FKS Source").
// songId (when given): which song (songIdentity), TXXX "FKS Song".
// originalKey (when given, "F#m" as music::MusicalKey::name): the key of the
// original recording, as the standard key frame (TKEY: at most three letters,
// "#"/"b" and "m" for minor - what other programs read too).
QByteArray id3v2Tag(const QString& title, const QString& artist, const QString& source = {},
                    const QString& songId = {}, const QString& originalKey = {});
// The "FKS Source" an MP3's ID3v2 tag records; empty if none.
QString id3Source(const QByteArray& file);
// The "FKS Song" an MP3's ID3v2 tag records; empty if none.
QString id3SongId(const QByteArray& file);

// The length of MPEG audio (an MP3 without its tags) in milliseconds, from
// its Layer III frames, which must run cleanly from the first byte to the
// last; -1 if they do not (damaged, cut short, or not MP3 audio).
qint64 mp3DurationMs(const QByteArray& audio);

// The MPEG audio of an MP3 file: without a leading ID3v2 tag (or tags) and a
// trailing ID3v1 tag.
QByteArray mp3Audio(const QByteArray& file);

// "Artist - Title", made safe as a file name on Windows and macOS (no
// reserved characters or names, no trailing dot or space, not too long).
QString songFileBase(const QString& artist, const QString& title);

struct ExportSong {
    ExportSong() = default;
    ExportSong(QString mp3, QString cdg, QString songTitle, QString songArtist,
               QString modernLyrics = {}, QString sourceId = {}, QStringList oldNames = {},
               QString stableSongId = {}, QString key = {}, QString fixedFileBase = {})
        : mp3Path(std::move(mp3))
        , cdgPath(std::move(cdg))
        , title(std::move(songTitle))
        , artist(std::move(songArtist))
        , lyricsPath(std::move(modernLyrics))
        , source(std::move(sourceId))
        , formerNames(std::move(oldNames))
        , songId(std::move(stableSongId))
        , originalKey(std::move(key))
        , preferredFileBase(std::move(fixedFileBase))
    {
    }

    QString mp3Path;  // the song's MP3 (any tags are replaced)
    QString cdgPath;  // its CD+G
    QString title;
    QString artist;
    QString lyricsPath;  // its modern lyrics (.fkslyrics), if any: copied when made for this MP3
    // Which recording the song was made from (a Song Maker song: its
    // original's SHA-256, hex), written into the MP3: an earlier export of
    // the same song is then told apart from another song with its name.
    QString source;
    // The names it had before (KaraokeProject::formerNames), and which song
    // it is (songIdentity): written into the MP3, so that what is left under
    // a former name is known to be this song's.
    QStringList formerNames;
    QString songId;
    // The key the original recording is in ("F#m"; KaraokeProject::
    // originalKey), written into the MP3 as its key (TKEY), or empty.
    QString originalKey;
    // Keep an established local file name while updating a downloaded song.
    // Empty for ordinary exports, which derive it from artist and title.
    QString preferredFileBase;
};

struct ExportOutcome {
    enum class Status {
        Written,       // new in the folder (or a missing part added to it)
        AlreadyThere,  // the same song, unchanged: left as it is
        Updated,       // an earlier export of it was replaced (and kept first)
        NotReplaced,   // an earlier, different export of it was left as it is
        Failed,
    };
    Status status = Status::Failed;
    QString mp3Path;  // where it is now (Written, AlreadyThere, Updated, NotReplaced)
    QString cdgPath;
    QString detail;   // plain words for Failed (and a note for renamed copies)
    QStringList keptCopies;  // Updated: the earlier files, copied here first
};

struct ExportOptions {
    // A song exported before under the same name ("Artist - Title") whose
    // files have changed since (new timing, another backing, ...) replaces
    // them only when true; otherwise it is NotReplaced.
    bool replaceChanged = false;
    // Replacing needs this: the earlier files are copied into it (made when
    // needed) and checked before anything is replaced.
    QString keepEarlierIn;
    // Songs received from another computer (song sharing), kept exactly as
    // sent: an MP3 is the same only byte for byte (so a corrected title
    // reaches it), and files there that do not say they are this song are
    // another song's, never replaced (the song gets " (2)").
    bool receivedSong = false;
    // Tests only: after this many changes in the folder, the next one fails
    // (as when a drive is pulled out), followed by the undo a running
    // program does, or not (as when the computer stops).
    int failAfterForTesting = -1;
    bool failWithoutUndoForTesting = false;
};

// Writes each song into `folder` as "Artist - Title.mp3" + ".cdg" (+
// ".fkslyrics" when the song has modern lyrics). A song with the same name
// and the same content (for the MP3: the same audio; tags changed since are
// kept) is left as it is (AlreadyThere), and a part of it that is missing
// (such as modern lyrics for a song exported before) is added without
// touching the rest. An earlier export of the same song (the same source in
// its MP3, or, for files that record none, the same name) whose files differ
// now is an updated song: see ExportOptions. Another song with the same name
// (another source), or in the same export, is kept apart with " (2)",
// " (3)", ... Each song is written to temporary files, checked (the MP3's
// frames walked and its tags read back, the CD+G decoded, the modern lyrics
// matched to the MP3's audio), and only then given its name; the files are
// checked once more where they ended up. The MP3 is always put in place last
// (and, when a song is replaced, set aside first under a hidden name that is
// not a song, until the new one is in place), so an MP3 in the folder
// always has its own CD+G and modern lyrics beside it, even if the export
// stops part way; exporting again completes it. A failed export takes away
// what it added and puts back what it replaced. Nothing else in `folder` is
// touched.
QList<ExportOutcome> exportSongs(const QList<ExportSong>& songs, const QString& folder,
                                 const ExportOptions& options = {});

// The songs (indexes into `songs`) that exportSongs() would find exported
// before with different files: those it replaces only when asked to.
QList<int> changedSinceExported(const QList<ExportSong>& songs, const QString& folder);

// The names (without ".mp3") under which this song was exported to `folder`
// before it was given another title or artist: its former names (and their
// numbered ones), where the MP3 records this very song (its source and its
// songId; an export made before songs recorded which they were is never
// taken for it). `inUse`: names not to be offered (where it was exported now).
QStringList exportedUnderOtherNames(const ExportSong& song, const QString& folder, const QStringList& inUse = {});

// Takes such an old copy (name.mp3, .cdg, .fkslyrics) of `song` out of
// `folder` into `keepIn`: checked again to be this song's, each file copied
// there and checked before any is removed, and any removed put back if the
// rest cannot be. Returns, in plain words, what could not be done.
QString takeOutOldExport(const ExportSong& song, const QString& folder, const QString& name, const QString& keepIn);

} // namespace maker
