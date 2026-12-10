#include "maker/SongSaver.h"

#include "cdg/CdgDecoder.h"
#include "maker/CdgLyricsWriter.h"
#include "maker/PlaybackLyrics.h"
#include "maker/KaraokeExport.h"
#include "maker/IntroAudio.h"
#include "lyrics/FksIntro.h"
#include "library/Id3Reader.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QTemporaryDir>

namespace maker {

namespace {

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

// Writes the files of a song into `folder` (empty, hidden staging) and checks
// them: MP3, CD+G, modern lyrics and project. `music` is the MPEG audio
// without tags; `introAudio` the same for the MP3 with the opening (when
// project.fksIntro).
bool writeSongFiles(KaraokeProject& project, const QByteArray& music, const QByteArray& introAudio,
                    const QString& folder, const QString& base, QString* error, const QByteArray& voice)
{
    const auto fail = [error](const QString& why) {
        if (error)
            *error = why;
        return false;
    };
    const QDir dir(folder);
    updateAutomaticTiming(project);
    const bool intro = project.fksIntro;
    if (intro && introAudio.isEmpty())
        return fail(QStringLiteral("the music with the opening is missing"));
    const QString playedFile = base + QStringLiteral(".mp3");
    project.instrumentalFile = intro ? base + QStringLiteral(".instrumental.mp3") : playedFile;
    if (!intro) {
        project.introMadeFrom.clear();
        project.introMadeMs = 0;
    } else if (project.introMadeMs <= 0) {
        return fail(QStringLiteral("the length of the opening is not known"));
    }
    project.lyricsFile = base + QStringLiteral(".cdg");
    const QString modernFile = base + QStringLiteral(".fkslyrics");
    const QByteArray playedAudio = intro ? introAudio : music;
    const QByteArray mp3 = id3v2Tag(project.lyrics.title, project.lyrics.artist) + playedAudio;
    // Moved by exactly the opening the MP3 that plays has.
    const PlaybackIntro shift{intro ? project.introMadeMs : 0};
    const QByteArray cdg = cdgFor(project, shift);
    const QByteArray modern = lyrics::serialize(
        modernLyricsFor(project, QCryptographicHash::hash(playedAudio, QCryptographicHash::Sha256), playedFile, shift));
    const QString projectPath = dir.filePath(base + QStringLiteral(".fksproj"));
    project.voiceFile = voice.isEmpty() ? QString() : base + QStringLiteral(".voice.mp3");
    if (!voice.isEmpty() && !writeFile(dir.filePath(project.voiceFile), voice))
        return fail(QStringLiteral("the song could not be written (is the disk full?)"));
    // The music as made, beside the MP3 that plays (no tags: it is not a song).
    if (intro && !writeFile(dir.filePath(project.instrumentalFile), music))
        return fail(QStringLiteral("the song could not be written (is the disk full?)"));
    if (!writeFile(dir.filePath(playedFile), mp3) || !writeFile(dir.filePath(project.lyricsFile), cdg)
        || !writeFile(dir.filePath(modernFile), modern) || !saveProject(project, projectPath, nullptr))
        return fail(QStringLiteral("the song could not be written (is the disk full?)"));
    // The modern lyrics are what the player will accept for this MP3.
    lyrics::ModernLyrics loaded;
    QString why;
    if (!lyrics::loadFor(dir.filePath(playedFile), &loaded, &why))
        return fail(QStringLiteral("the modern lyrics did not check out (%1); nothing was kept").arg(why));
    // Read back before it is given its name.
    const Id3Tags tags = readId3Tags(dir.filePath(playedFile));
    cdg::CdgDecoder decoder;
    const QByteArray written = readAll(dir.filePath(project.lyricsFile));
    decoder.setData(std::vector<std::uint8_t>(written.begin(), written.end()));
    KaraokeProject check;
    if (readAll(dir.filePath(playedFile)) != mp3 || written != cdg || tags.title != project.lyrics.title
        || tags.artist != project.lyrics.artist || decoder.trailingBytes() != 0
        || (intro && readAll(dir.filePath(project.instrumentalFile)) != music)
        || !loadProject(projectPath, &check, nullptr))
        return fail(QStringLiteral("the saved song did not read back correctly; nothing was kept"));
    return true;
}

// The MPEG audio of the MP3 with the opening for `musicPath` (its audio:
// `music`): the one given (when made from this music), else made now into
// `staging`. Sets project.introMadeFrom.
bool introAudioFor(KaraokeProject& project, const QString& musicPath, const QByteArray& music, const IntroMp3& given,
                   const QString& staging, QByteArray* introAudio, QString* error)
{
    const QByteArray madeFrom = QCryptographicHash::hash(music, QCryptographicHash::Sha256);
    QString path = given.path;
    if (!path.isEmpty() && given.madeFrom != madeFrom) {
        if (error)
            *error = QStringLiteral("the opening was made for other music");
        return false;
    }
    if (!path.isEmpty() && given.lengthMs != lyrics::kFksIntroMs) {
        if (error)
            *error = QStringLiteral("the opening was made with another length");
        return false;
    }
    if (path.isEmpty()) {
        path = QDir(staging).filePath(QStringLiteral("with-opening.mp3"));
        if (!makeIntroMp3(musicPath, path, error, {}, lyrics::kFksIntroMs))
            return false;
    }
    *introAudio = mp3Audio(readAll(path));
    if (path != given.path)
        QFile::remove(path);
    if (introAudio->isEmpty()) {
        if (error)
            *error = QStringLiteral("the music with the opening could not be read");
        return false;
    }
    project.introMadeFrom = madeFrom;
    project.introMadeMs = lyrics::kFksIntroMs;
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

namespace {

// The program's own working folder inside the songs folder (never a song).
QString transactions(const QString& songsFolder)
{
    return QDir(songsFolder).filePath(QStringLiteral(".fks-maker"));
}

} // namespace

QStringList recoverSongsFolder(const QString& songsFolder)
{
    QStringList problems;
    QDir songs(songsFolder);
    const QDir tx(transactions(songsFolder));
    for (const QFileInfo& entry : tx.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (entry.fileName().startsWith(QLatin1String("saving-")) && !QDir(entry.absoluteFilePath()).removeRecursively())
            problems << QStringLiteral("unfinished work could not be removed (%1)").arg(entry.fileName());
    }
    const QDir previous(tx.filePath(QStringLiteral("previous")));
    for (const QFileInfo& entry : previous.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const QString name = entry.fileName();
        if (!songs.exists(name)) {
            // The new version never arrived: the old one goes back.
            if (!QDir().rename(entry.absoluteFilePath(), songs.filePath(name)))
                problems << QStringLiteral("\"%1\" could not be put back; it is in %2")
                                .arg(name, QDir::toNativeSeparators(entry.absoluteFilePath()));
        } else if (!QDir(entry.absoluteFilePath()).removeRecursively()) {
            problems << QStringLiteral("an old copy of \"%1\" could not be removed").arg(name);
        }
    }
    return problems;
}

QStringList savedSongProjects(const QString& songsFolder)
{
    QStringList projects;
    const QDir dir(songsFolder);
    for (const QFileInfo& entry : dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (entry.fileName().startsWith(QLatin1Char('.')))
            continue;  // the program's own (".fks-maker"); not hidden on Windows
        const QDir song(entry.absoluteFilePath());
        const QStringList found = song.entryList({QStringLiteral("*.fksproj")}, QDir::Files);
        if (found.size() == 1)
            projects << song.filePath(found.first());
    }
    return projects;
}

bool saveNewSong(KaraokeProject project, const QString& instrumentalMp3, const QString& songsFolder, SavedSong* saved,
                 QString* error, const QString& voiceMp3, const IntroMp3& intro)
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
        if (!dir.exists(candidate) && !QDir(transactions(songsFolder)).exists(QStringLiteral("previous/") + candidate))
            name = candidate;
    }
    if (name.isEmpty())
        return fail(QStringLiteral("no free name for %1").arg(base));
    QDir().mkpath(transactions(songsFolder));
    QTemporaryDir staging(QDir(transactions(songsFolder)).filePath(QStringLiteral("saving-XXXXXX")));
    if (!staging.isValid())
        return fail(QStringLiteral("there is no room to save the song"));
    if (!project.created.isValid())
        project.created = QDateTime::currentDateTimeUtc();
    project.modified = QDateTime::currentDateTimeUtc();
    const QByteArray voice = voiceMp3.isEmpty() ? QByteArray() : readAll(voiceMp3);
    QByteArray introAudio;
    if (project.fksIntro
        && !introAudioFor(project, instrumentalMp3, audio, intro, staging.path(), &introAudio, error))
        return false;
    if (!writeSongFiles(project, audio, introAudio, staging.path(), name, error, voice))
        return false;
    if (!QDir().rename(staging.path(), dir.filePath(name)))
        return fail(QStringLiteral("the song could not be given its name"));
    staging.setAutoRemove(false);
    if (saved) {
        const QDir song(dir.filePath(name));
        *saved = SavedSong{song.path(), song.filePath(name + QStringLiteral(".mp3")), song.filePath(project.lyricsFile),
                           song.filePath(name + QStringLiteral(".fksproj")),
                           name == base ? QString()
                                        : QStringLiteral("saved as \"%1\": another song already had that name").arg(name)};
    }
    return true;
}

bool updateSavedSong(KaraokeProject project, const QString& projectPath, QString* error,
                     const QString& newInstrumentalMp3, const IntroMp3& intro)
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
    const QString musicPath = newInstrumentalMp3.isEmpty() ? song.filePath(project.instrumentalFile) : newInstrumentalMp3;
    const QByteArray audio = mp3Audio(readAll(musicPath));
    if (audio.isEmpty())
        return fail(QStringLiteral("the song's music file is missing"));
    // The MP3 with the opening it has now, when it was made from this music
    // with today's length (a song saved with a shorter opening gets the new one).
    QByteArray introAudio;
    if (project.fksIntro && project.introMadeFrom == QCryptographicHash::hash(audio, QCryptographicHash::Sha256)
        && project.introMadeMs == lyrics::kFksIntroMs && project.instrumentalFile != playedMp3File(project))
        introAudio = mp3Audio(readAll(song.filePath(playedMp3File(project))));
    // The voice alone goes with it, if the song has it (only ever beside it).
    QByteArray voice;
    if (!project.voiceFile.isEmpty() && !project.voiceFile.contains(QLatin1Char('/')))
        voice = readAll(song.filePath(project.voiceFile));
    const QString tx = transactions(parent.path());
    QDir().mkpath(QDir(tx).filePath(QStringLiteral("previous")));
    QTemporaryDir staging(QDir(tx).filePath(QStringLiteral("saving-XXXXXX")));
    if (!staging.isValid())
        return fail(QStringLiteral("there is no room to save the song"));
    project.modified = QDateTime::currentDateTimeUtc();
    if (project.fksIntro && introAudio.isEmpty()
        && !introAudioFor(project, musicPath, audio, intro, staging.path(), &introAudio, error))
        return false;
    // The file names stay as they were (the folder keeps its name too).
    if (!writeSongFiles(project, audio, introAudio, staging.path(), info.completeBaseName(), error, voice))
        return false;
    const QString previous = QDir(tx).filePath(QStringLiteral("previous/") + name);
    QDir(previous).removeRecursively();
    if (!QDir().rename(song.path(), previous))
        return fail(QStringLiteral("the song is in use; it was not changed"));
    if (!QDir().rename(staging.path(), parent.filePath(name))) {
        QDir().rename(previous, song.path());
        return fail(QStringLiteral("the song could not be saved; the earlier version was kept"));
    }
    staging.setAutoRemove(false);
    QDir(previous).removeRecursively();
    return true;
}

} // namespace maker

namespace maker {

bool introMp3Needed(const KaraokeProject& project, const QString& projectPath, const QString& musicMp3)
{
    if (!project.fksIntro)
        return false;
    if (projectPath.isEmpty() || project.instrumentalFile == playedMp3File(project))
        return true;
    const QDir song = QFileInfo(projectPath).dir();
    return project.introMadeFrom.isEmpty() || project.introMadeMs != lyrics::kFksIntroMs
        || project.introMadeFrom != musicSha256(musicMp3) || !QFileInfo(song.filePath(playedMp3File(project))).isFile();
}

} // namespace maker
