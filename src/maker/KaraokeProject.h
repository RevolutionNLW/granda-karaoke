#pragma once

#include "maker/LyricsAlignment.h"
#include "maker/MusicalTiming.h"
#include "maker/SoundLevel.h"
#include "maker/SongLyrics.h"

#include <QByteArray>
#include <QDateTime>
#include <QString>
#include <QStringList>

#include <utility>

// The editable record of a song made by the Karaoke Song Maker, kept next to
// its MP3 and CD+G ("<name>.fksproj", JSON). It is the master copy: the CD+G
// is written from it again whenever the lyrics or timing are changed, and it
// says where the music came from so the song can be remade.
namespace maker {

struct KaraokeProject {
    // 2: musical timing (beat grid, count-ins, sections, where the voice is).
    static constexpr int kFormat = 2;

    SongLyrics lyrics;          // title, artist, length, timed lines
    QString sourcePath;         // the original recording (never changed)
    qint64 sourceSize = 0;
    QByteArray sourceSha256;    // of the original file, to recognise it again
    // The music as it was made (MP3 next to the project): what the editor
    // plays and every time in the project is measured on. With the FKS
    // opening it is "<name>.instrumental.mp3" and the song plays from
    // "<name>.mp3", made from it (see IntroAudio.h); without, the song plays
    // from this file itself ("<name>.mp3").
    QString instrumentalFile;
    // The FKS opening: lyrics::kFksIntroMs of silence at the start of the MP3
    // the song plays from, with the opening card. On unless turned off (also
    // for songs saved before it existed).
    bool fksIntro = true;
    // With the opening: the SHA-256 of the music (instrumentalFile's MPEG
    // audio) that the MP3 with the opening was made from, and the length of
    // the opening it was made with (a song saved before this was recorded:
    // lyrics::kFksIntroMsBeforeRecorded). The lyrics are moved by that length.
    QByteArray introMadeFrom;
    qint64 introMadeMs = 0;
    // How the music without the voice was made: "difference" (the original
    // minus the voice; written empty), "stems" (the model's own), "ensemble"
    // (the original minus the average of two models' voices) or "roformer"
    // (the original minus RoFormer's voice alone): see MusicMethods.h.
    QString instrumentalMethod;
    QString voiceFile;          // the voice alone (MP3, for listening; may be missing)
    SoundLevel level;           // of the music without the voice
    QString lyricsFile;         // the CD+G next to the project
    QString separationModel;    // e.g. "htdemucs_ft (vocals); instrumental = original - vocals"
    QString transcriptionModel; // e.g. "whisper large-v3 q5_0", or "typed by the user"
    QStringList uncertainLines; // lines the user was asked to check (as text)
    TimingMap timing;           // the beat grid (none until the beat is found or tapped)
    QList<CountIn> countIns;    // automatic ones are made again when the lyrics change
    QList<SongSection> sections;
    // Where a voice was heard in the separated vocal (found when the song
    // was made; the vocal itself is not kept).
    QList<std::pair<qint64, qint64>> voiceHeard;
    // The words heard in the vocal, with their times (to time the words
    // again without listening again).
    QList<HeardWord> heard;
    // Things to check that the user said are right (ReviewFlag::key), so
    // they are not shown again.
    QStringList checked;
    // The names the song had before Edit Song Details ("Artist - Title", as
    // file names): an export under one of them is this song's, left from
    // before (and taken out when wanted). Oldest first.
    QStringList formerNames;
    // Which song this is (see songIdentity): given when it is first saved,
    // never changed. Empty in songs saved before it existed.
    QString songId;
    // The key the original recording is in, as the user gave it (0-23,
    // music::MusicalKey::index; -1 not set). Only a note about the song:
    // nothing is worked out from it, and it is not the Key (transpose)
    // setting the song is played at.
    int originalKey = -1;
    QDateTime created;
    QDateTime modified;
};

// The automatic count-ins and instrumental sections made again for the
// lyrics as they are now (what was set by hand is kept), and the parts of
// the song named by typed labels ("Verse", "Chorus": from each labelled
// line to the end of the line before the next label).
void updateAutomaticTiming(KaraokeProject& project);

// The MP3 the song plays from (beside its CD+G, with the same name) inside
// the song's folder.
QString playedMp3File(const KaraokeProject& project);

// What a project may hold (more is a damaged or hostile file): it is read
// whole, so its size is limited before it is read.
inline constexpr qint64 kMaxProjectBytes = 16 * 1024 * 1024;
inline constexpr qint64 kMaxProjectSongMs = 2LL * 60 * 60 * 1000;
inline constexpr qint64 kProjectTimeSlackMs = 60 * 1000;  // times this far past the end are allowed
inline constexpr int kMaxProjectLines = 5000;
inline constexpr int kMaxProjectWordsPerLine = 500;
inline constexpr int kMaxProjectWordLength = 1000;
inline constexpr int kMaxProjectAnchors = 20000;
inline constexpr int kMaxProjectCountIns = 500;
inline constexpr int kMaxProjectSections = 1000;
inline constexpr int kMaxProjectVoiceSpans = 50000;
inline constexpr int kMaxProjectHeardWords = 50000;

// The song's original key as written ("F#m", "Bb"), or empty when not set.
QString originalKeyName(const KaraokeProject& project);

// Which song this is, whatever it is called (it does not change when its
// title, artist, words or music do): its songId; for a song saved before
// songs had one, worked out from the recording it was made from and when it
// was made (and kept as its songId the next time it is written, so that
// what was exported before is still known to be it). Empty for an old
// project that does not record both.
QString songIdentity(const KaraokeProject& project);
inline constexpr int kMaxProjectChecked = 5000;

QByteArray projectToJson(const KaraokeProject& project);
// False with *error (plain words) for unreadable or newer-format projects.
bool projectFromJson(const QByteArray& json, KaraokeProject* project, QString* error);

// Saves atomically (all or nothing).
bool saveProject(const KaraokeProject& project, const QString& path, QString* error);
bool loadProject(const QString& path, KaraokeProject* project, QString* error);

} // namespace maker
