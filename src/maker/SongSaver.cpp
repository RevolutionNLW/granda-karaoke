#include "maker/SongSaver.h"

#include "cdg/CdgDecoder.h"
#include "maker/CdgLyricsWriter.h"
#include "maker/KaraokeExport.h"
#include "library/Id3Reader.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QTemporaryDir>

namespace maker {

namespace {

QByteArray cdgBytes(const SongLyrics& lyrics)
{
    const std::vector<std::uint8_t> data = writeCdgLyrics(lyrics);
    return QByteArray(reinterpret_cast<const char*>(data.data()), static_cast<qsizetype>(data.size()));
}

bool writeFile(const QString& path, const QByteArray& bytes)
{
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}

QByteArray readAll(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// Writes the three files of a song into `folder` (empty, hidden staging) and
// checks them. `audio` is the MPEG audio without tags.
bool writeSongFiles(KaraokeProject& project, const QByteArray& audio, const QString& folder, const QString& base,
                    QString* error)
{
    const auto fail = [error](const QString& why) {
        if (error)
            *error = why;
        return false;
    };
    const QDir dir(folder);
    project.instrumentalFile = base + QStringLiteral(".mp3");
    project.lyricsFile = base + QStringLiteral(".cdg");
    const QByteArray mp3 = id3v2Tag(project.lyrics.title, project.lyrics.artist) + audio;
    const QByteArray cdg = cdgBytes(project.lyrics);
    const QString projectPath = dir.filePath(base + QStringLiteral(".fksproj"));
    if (!writeFile(dir.filePath(project.instrumentalFile), mp3) || !writeFile(dir.filePath(project.lyricsFile), cdg)
        || !saveProject(project, projectPath, nullptr))
        return fail(QStringLiteral("the song could not be written (is the disk full?)"));
    // Read back before it is given its name.
    const Id3Tags tags = readId3Tags(dir.filePath(project.instrumentalFile));
    cdg::CdgDecoder decoder;
    const QByteArray written = readAll(dir.filePath(project.lyricsFile));
    decoder.setData(std::vector<std::uint8_t>(written.begin(), written.end()));
    KaraokeProject check;
    if (readAll(dir.filePath(project.instrumentalFile)) != mp3 || written != cdg || tags.title != project.lyrics.title
        || tags.artist != project.lyrics.artist || decoder.trailingBytes() != 0
        || !loadProject(projectPath, &check, nullptr))
        return fail(QStringLiteral("the saved song did not read back correctly; nothing was kept"));
    return true;
}

} // namespace

QByteArray fileSha256(const QString& path)
{
    QFile file(path);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!file.open(QIODevice::ReadOnly) || !hash.addData(&file))
        return {};
    return hash.result();
}

void recoverSongsFolder(const QString& songsFolder)
{
    QDir dir(songsFolder);
    for (const QFileInfo& entry : dir.entryInfoList(QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot)) {
        const QString name = entry.fileName();
        if (name.startsWith(QLatin1String(".saving-"))) {
            QDir(entry.absoluteFilePath()).removeRecursively();
        } else if (name.startsWith(QLatin1Char('.')) && name.endsWith(QLatin1String(".previous"))) {
            const QString original = name.mid(1, name.size() - 1 - int(qstrlen(".previous")));
            if (!dir.exists(original))
                dir.rename(name, original);  // the new version never arrived
            else
                QDir(entry.absoluteFilePath()).removeRecursively();
        }
    }
}

QStringList savedSongProjects(const QString& songsFolder)
{
    QStringList projects;
    const QDir dir(songsFolder);
    for (const QFileInfo& entry : dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const QDir song(entry.absoluteFilePath());
        const QStringList found = song.entryList({QStringLiteral("*.fksproj")}, QDir::Files);
        if (found.size() == 1)
            projects << song.filePath(found.first());
    }
    return projects;
}

bool saveNewSong(KaraokeProject project, const QString& instrumentalMp3, const QString& songsFolder, SavedSong* saved,
                 QString* error)
{
    const auto fail = [error](const QString& why) {
        if (error)
            *error = why;
        return false;
    };
    if (!completeTimes(project.lyrics, error))
        return false;
    const QByteArray audio = mp3Audio(readAll(instrumentalMp3));
    if (audio.isEmpty())
        return fail(QStringLiteral("the music without the voice is missing"));
    if (!QDir().mkpath(songsFolder))
        return fail(QStringLiteral("the folder for made songs cannot be created"));
    QDir dir(songsFolder);
    const QString base = songFileBase(project.lyrics.artist, project.lyrics.title);
    QString name;
    for (int n = 1; n < 1000 && name.isEmpty(); ++n) {
        const QString candidate = n == 1 ? base : QStringLiteral("%1 (%2)").arg(base).arg(n);
        if (!dir.exists(candidate) && !dir.exists(QStringLiteral(".%1.previous").arg(candidate)))
            name = candidate;
    }
    if (name.isEmpty())
        return fail(QStringLiteral("no free name for %1").arg(base));
    QTemporaryDir staging(dir.filePath(QStringLiteral(".saving-XXXXXX")));
    if (!staging.isValid())
        return fail(QStringLiteral("there is no room to save the song"));
    if (!project.created.isValid())
        project.created = QDateTime::currentDateTimeUtc();
    project.modified = QDateTime::currentDateTimeUtc();
    if (!writeSongFiles(project, audio, staging.path(), name, error))
        return false;
    if (!dir.rename(QFileInfo(staging.path()).fileName(), name))
        return fail(QStringLiteral("the song could not be given its name"));
    staging.setAutoRemove(false);
    if (saved) {
        const QDir song(dir.filePath(name));
        *saved = SavedSong{song.path(), song.filePath(project.instrumentalFile), song.filePath(project.lyricsFile),
                           song.filePath(name + QStringLiteral(".fksproj")),
                           name == base ? QString()
                                        : QStringLiteral("saved as \"%1\": another song already had that name").arg(name)};
    }
    return true;
}

bool updateSavedSong(KaraokeProject project, const QString& projectPath, QString* error)
{
    const auto fail = [error](const QString& why) {
        if (error)
            *error = why;
        return false;
    };
    if (!completeTimes(project.lyrics, error))
        return false;
    const QFileInfo info(projectPath);
    const QDir song = info.dir();
    const QString name = song.dirName();
    QDir parent = song;
    if (!parent.cdUp())
        return fail(QStringLiteral("the song's folder cannot be found"));
    const QByteArray audio = mp3Audio(readAll(song.filePath(project.instrumentalFile)));
    if (audio.isEmpty())
        return fail(QStringLiteral("the song's music file is missing"));
    QTemporaryDir staging(parent.filePath(QStringLiteral(".saving-XXXXXX")));
    if (!staging.isValid())
        return fail(QStringLiteral("there is no room to save the song"));
    project.modified = QDateTime::currentDateTimeUtc();
    // The file names stay as they were (the folder keeps its name too).
    if (!writeSongFiles(project, audio, staging.path(), info.completeBaseName(), error))
        return false;
    const QString previous = QStringLiteral(".%1.previous").arg(name);
    QDir(parent.filePath(previous)).removeRecursively();
    if (!parent.rename(name, previous))
        return fail(QStringLiteral("the song is in use; it was not changed"));
    if (!parent.rename(QFileInfo(staging.path()).fileName(), name)) {
        parent.rename(previous, name);
        return fail(QStringLiteral("the song could not be saved; the earlier version was kept"));
    }
    staging.setAutoRemove(false);
    QDir(parent.filePath(previous)).removeRecursively();
    return true;
}

} // namespace maker
