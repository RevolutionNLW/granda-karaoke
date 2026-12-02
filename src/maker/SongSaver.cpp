#include "maker/SongSaver.h"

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

bool writeAtomically(const QString& path, const QByteArray& bytes)
{
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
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

bool saveNewSong(KaraokeProject project, const QString& instrumentalMp3, const QString& folder, SavedSong* saved,
                 QString* error)
{
    const auto fail = [error](const QString& why) {
        if (error)
            *error = why;
        return false;
    };
    if (!completeTimes(project.lyrics, error))
        return false;
    if (!QDir().mkpath(folder))
        return fail(QStringLiteral("the folder for made songs cannot be created"));
    QTemporaryDir scratch(QDir(folder).filePath(QStringLiteral(".saving-XXXXXX")));
    if (!scratch.isValid())
        return fail(QStringLiteral("there is no room to save the song"));
    const QString cdg = scratch.filePath(QStringLiteral("lyrics.cdg"));
    if (!writeAtomically(cdg, cdgBytes(project.lyrics)))
        return fail(QStringLiteral("the lyrics could not be written"));
    const ExportOutcome out = exportSongs({ExportSong{instrumentalMp3, cdg, project.lyrics.title,
                                                      project.lyrics.artist}},
                                          folder).value(0);
    if (out.status == ExportOutcome::Status::Failed)
        return fail(out.detail);
    const QFileInfo mp3(out.mp3Path);
    project.instrumentalFile = mp3.fileName();
    project.lyricsFile = QFileInfo(out.cdgPath).fileName();
    if (!project.created.isValid())
        project.created = QDateTime::currentDateTimeUtc();
    project.modified = QDateTime::currentDateTimeUtc();
    const QString projectPath = mp3.dir().filePath(mp3.completeBaseName() + QStringLiteral(".fksproj"));
    if (!saveProject(project, projectPath, error)) {
        if (out.status == ExportOutcome::Status::Written) {
            QFile::remove(out.mp3Path);  // the song as a whole, or nothing
            QFile::remove(out.cdgPath);
        }
        return false;
    }
    if (saved)
        *saved = SavedSong{out.mp3Path, out.cdgPath, projectPath, out.detail};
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
    const QDir dir = QFileInfo(projectPath).dir();
    const QString mp3Path = dir.filePath(project.instrumentalFile);
    const QString cdgPath = dir.filePath(project.lyricsFile);
    if (project.instrumentalFile.isEmpty() || project.lyricsFile.isEmpty() || !QFileInfo::exists(mp3Path))
        return fail(QStringLiteral("the song's music file is missing"));
    const Id3Tags tags = readId3Tags(mp3Path);
    if (tags.title != project.lyrics.title || tags.artist != project.lyrics.artist) {
        QFile in(mp3Path);
        if (!in.open(QIODevice::ReadOnly))
            return fail(QStringLiteral("the song's music file cannot be read"));
        const QByteArray audio = mp3Audio(in.readAll());
        in.close();
        if (audio.isEmpty() || !writeAtomically(mp3Path, id3v2Tag(project.lyrics.title, project.lyrics.artist) + audio))
            return fail(QStringLiteral("the song's title could not be changed"));
    }
    if (!writeAtomically(cdgPath, cdgBytes(project.lyrics)))
        return fail(QStringLiteral("the lyrics could not be written"));
    project.modified = QDateTime::currentDateTimeUtc();
    return saveProject(project, projectPath, error);
}

} // namespace maker
