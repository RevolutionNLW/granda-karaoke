#pragma once

#include "maker/MusicalTiming.h"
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
    QString instrumentalFile;   // the MP3 next to the project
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
    QDateTime created;
    QDateTime modified;
};

// The automatic count-ins and instrumental sections made again for the
// lyrics as they are now (what was set by hand is kept).
void updateAutomaticTiming(KaraokeProject& project);

QByteArray projectToJson(const KaraokeProject& project);
// False with *error (plain words) for unreadable or newer-format projects.
bool projectFromJson(const QByteArray& json, KaraokeProject* project, QString* error);

// Saves atomically (all or nothing).
bool saveProject(const KaraokeProject& project, const QString& path, QString* error);
bool loadProject(const QString& path, KaraokeProject* project, QString* error);

} // namespace maker
