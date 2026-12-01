#pragma once

#include "maker/SongLyrics.h"

#include <QByteArray>
#include <QDateTime>
#include <QString>
#include <QStringList>

// The editable record of a song made by the Karaoke Song Maker, kept next to
// its MP3 and CD+G ("<name>.fksproj", JSON). It is the master copy: the CD+G
// is written from it again whenever the lyrics or timing are changed, and it
// says where the music came from so the song can be remade.
namespace maker {

struct KaraokeProject {
    static constexpr int kFormat = 1;

    SongLyrics lyrics;          // title, artist, length, timed lines
    QString sourcePath;         // the original recording (never changed)
    qint64 sourceSize = 0;
    QByteArray sourceSha256;    // of the original file, to recognise it again
    QString instrumentalFile;   // the MP3 next to the project
    QString lyricsFile;         // the CD+G next to the project
    QString separationModel;    // e.g. "htdemucs_ft (vocals); instrumental = original - vocals"
    QString transcriptionModel; // e.g. "whisper large-v3 q5_0", or "typed by the user"
    QStringList uncertainLines; // lines the user was asked to check (as text)
    QDateTime created;
    QDateTime modified;
};

QByteArray projectToJson(const KaraokeProject& project);
// False with *error (plain words) for unreadable or newer-format projects.
bool projectFromJson(const QByteArray& json, KaraokeProject* project, QString* error);

// Saves atomically (all or nothing).
bool saveProject(const KaraokeProject& project, const QString& path, QString* error);
bool loadProject(const QString& path, KaraokeProject* project, QString* error);

} // namespace maker
