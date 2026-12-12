#include "maker/SongSaver.h"

#include "cdg/CdgDecoder.h"
#include "maker/CdgLyricsWriter.h"
#include "maker/PlaybackLyrics.h"
#include "maker/KaraokeExport.h"
#include "maker/IntroAudio.h"
#include "lyrics/FksIntro.h"
#include "music/MusicalKey.h"
#include "library/Id3Reader.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QTemporaryDir>
#include <QUuid>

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
                    const QString& folder, const QString& base, QString* error, const QByteArray& voice,
                    bool detailsOnly = false)
{
    const auto fail = [error](const QString& why) {
        if (error)
            *error = why;
        return false;
    };
    const QDir dir(folder);
    // Its details changed only: nothing worked out again, and the MP3 that
    // plays as it was (with its opening, or none made yet).
    if (!detailsOnly)
        updateAutomaticTiming(project);
    const bool intro = detailsOnly ? !introAudio.isEmpty() : project.fksIntro;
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
    const QByteArray mp3 =
        id3v2Tag(project.lyrics.title, project.lyrics.artist, {}, {}, originalKeyName(project)) + playedAudio;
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

// Marks a rename's note done (see below); false if it could not be.
bool markRenameDone(const QString& journal)
{
    const QByteArray note = readAll(journal);
    if (note.isEmpty())
        return false;
    if (note.endsWith("done\n"))
        return true;
    QSaveFile file(journal);
    return file.open(QIODevice::WriteOnly) && file.write(note + "done\n") == note.size() + 5 && file.commit();
}

// Whether a rename that is not known to be done is waiting for the recovery:
// until then no song is changed (it could make that rename look undone).
bool renameUnresolved(const QString& songsFolder)
{
    const QDir renaming(QDir(transactions(songsFolder)).filePath(QStringLiteral("renaming")));
    for (const QFileInfo& entry : renaming.entryInfoList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot)) {
        if (!readAll(entry.absoluteFilePath()).endsWith("done\n"))
            return true;
    }
    return false;
}

// While a song is given a new name (its old version kept aside in
// "previous"): a note, written before the song is moved aside, of its new
// name and the SHA-256 of its new project file - so that only that very song
// arriving under that name counts as the rename done.
QString renameJournal(const QString& songsFolder, const QString& name)
{
    return QDir(transactions(songsFolder)).filePath(QStringLiteral("renaming/") + name);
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
        const QString journal = renameJournal(songsFolder, name);
        bool arrived = songs.exists(name);
        if (QFileInfo::exists(journal)) {
            // Being renamed: done only if that very song is there now.
            const QStringList note = QString::fromUtf8(readAll(journal)).split(QLatin1Char('\n'));
            if (note.size() < 2 || note[0].isEmpty() || note[1].isEmpty()) {
                problems << QStringLiteral("\"%1\" was being renamed and is kept aside in %2")
                                .arg(name, QDir::toNativeSeparators(entry.absoluteFilePath()));
                continue;
            }
            const QString renamedTo = note[0];
            const bool done = note.size() >= 3 && note[2].trimmed() == QLatin1String("done");
            arrived = done || QString::fromLatin1(fileSha256(
                          QDir(songs.filePath(renamedTo)).filePath(renamedTo + QStringLiteral(".fksproj")))
                                              .toHex())
                      == note[1].trimmed();
            // Done (the very song is there): marked so before anything else.
            if (arrived && !done && !markRenameDone(journal)) {
                problems << QStringLiteral("\"%1\" was renamed; its old version is kept aside in %2")
                                .arg(name, QDir::toNativeSeparators(entry.absoluteFilePath()));
                continue;
            }
            if (!arrived && songs.exists(name)) {
                // Its old name has been taken since: it is not put over that.
                problems << QStringLiteral("\"%1\" could not be put back (another song has its name); it is in %2")
                                .arg(name, QDir::toNativeSeparators(entry.absoluteFilePath()));
                continue;
            }
        }
        if (!arrived) {
            // The new version never arrived: the old one goes back.
            if (!QDir().rename(entry.absoluteFilePath(), songs.filePath(name))) {
                problems << QStringLiteral("\"%1\" could not be put back; it is in %2")
                                .arg(name, QDir::toNativeSeparators(entry.absoluteFilePath()));
                continue;
            }
        } else if (!QDir(entry.absoluteFilePath()).removeRecursively()) {
            problems << QStringLiteral("an old copy of \"%1\" could not be removed").arg(name);
            continue;  // (the note stays: tried again next time)
        }
        QFile::remove(journal);
    }
    // A note left without its song (stopped before the song was moved aside).
    const QDir renaming(tx.filePath(QStringLiteral("renaming")));
    for (const QFileInfo& entry : renaming.entryInfoList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot)) {
        if (!previous.exists(entry.fileName()))
            QFile::remove(entry.absoluteFilePath());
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
    if (project.songId.isEmpty())  // (a song of its own, even if made from a copy)
        project.songId = QUuid::createUuid().toString(QUuid::Id128);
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

namespace {

// Writes a saved song again and swaps it in for the old version: under the
// same name (newName empty or the folder's own) or a new one.
bool rewriteSavedSong(KaraokeProject project, const QString& projectPath, QString* error,
                      const QString& newInstrumentalMp3, const IntroMp3& intro, QString newName = {},
                      SavedSong* saved = nullptr, bool detailsOnly = false)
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
    if (newName.isEmpty())
        newName = name;
    const bool renaming = newName != name;
    // Only its details changed (Edit Song Details): nothing about the music
    // or the times is made or worked out again.
    const bool asItIs = renaming || detailsOnly;
    const QString musicPath = newInstrumentalMp3.isEmpty() ? song.filePath(project.instrumentalFile) : newInstrumentalMp3;
    const QByteArray audio = mp3Audio(readAll(musicPath));
    if (audio.isEmpty())
        return fail(QStringLiteral("the song's music file is missing"));
    // The MP3 with the opening it has now, when it was made from this music
    // with today's length (a song saved with a shorter opening gets the new
    // one). Its details changed only: the MP3 that plays is kept exactly as
    // it is, opening or none (nothing is made).
    QByteArray introAudio;
    if (asItIs) {
        if (project.instrumentalFile != playedMp3File(project) && project.introMadeMs > 0) {
            introAudio = mp3Audio(readAll(song.filePath(playedMp3File(project))));
            if (introAudio.isEmpty())
                return fail(QStringLiteral("the song's MP3 is missing"));
        }
    } else if (project.fksIntro
               && project.introMadeFrom == QCryptographicHash::hash(audio, QCryptographicHash::Sha256)
               && project.introMadeMs == lyrics::kFksIntroMs && project.introMadeMs > 0
               && project.instrumentalFile != playedMp3File(project)) {
        introAudio = mp3Audio(readAll(song.filePath(playedMp3File(project))));
    }
    // The voice alone goes with it, if the song has it (only ever beside it).
    QByteArray voice;
    if (!project.voiceFile.isEmpty() && !project.voiceFile.contains(QLatin1Char('/')))
        voice = readAll(song.filePath(project.voiceFile));
    const QString tx = transactions(parent.path());
    const QDir previousFolder(QDir(tx).filePath(QStringLiteral("previous")));
    QDir().mkpath(previousFolder.path());
    QTemporaryDir staging(QDir(tx).filePath(QStringLiteral("saving-XXXXXX")));
    if (!staging.isValid())
        return fail(QStringLiteral("there is no room to save the song"));
    project.modified = QDateTime::currentDateTimeUtc();
    project.songId = songIdentity(project);  // (kept as it was worked out: see songIdentity)
    if (!asItIs && project.fksIntro && introAudio.isEmpty()
        && !introAudioFor(project, musicPath, audio, intro, staging.path(), &introAudio, error))
        return false;
    // The files are named after the folder (a song saved by an earlier
    // version may have other names: they keep them unless it is renamed).
    const QString base = renaming ? newName : info.completeBaseName();
    // Renamed only: every time stays exactly as it is (nothing worked out again).
    if (!writeSongFiles(project, audio, introAudio, staging.path(), base, error, voice, asItIs))
        return false;
    const QString previous = previousFolder.filePath(name);
    const QString journal = renameJournal(parent.path(), name);
    if (renameUnresolved(parent.path()))
        return fail(QStringLiteral("an earlier change of a song is not finished; close the Song Maker and open it "
                                   "again"));
    // (An old copy still aside from an earlier save goes: the song is here.
    // One being renamed is left to the recovery.)
    if (QFileInfo::exists(journal) || (QFileInfo::exists(previous) && !QDir(previous).removeRecursively()))
        return fail(QStringLiteral("an earlier change of this song is not finished; close the Song Maker and "
                                   "open it again"));
    if (renaming) {
        const QByteArray projectSha =
            fileSha256(QDir(staging.path()).filePath(base + QStringLiteral(".fksproj"))).toHex();
        QDir().mkpath(QFileInfo(journal).path());
        QSaveFile note(journal);
        if (projectSha.isEmpty() || !note.open(QIODevice::WriteOnly)
            || note.write(newName.toUtf8() + '\n' + projectSha + '\n') < 0 || !note.commit())
            return fail(QStringLiteral("there is no room to rename the song"));
    }
    if (!QDir().rename(song.path(), previous)) {
        QFile::remove(journal);
        return fail(QStringLiteral("the song is in use; it was not changed"));
    }
    if (!QDir().rename(staging.path(), parent.filePath(newName))) {
        const bool back = QDir().rename(previous, song.path());
        if (back)
            QFile::remove(journal);
        return fail(back ? QStringLiteral("the song could not be saved; the earlier version was kept")
                         : QStringLiteral("the song could not be saved; the earlier version is put back the next "
                                          "time the Song Maker opens"));
    }
    staging.setAutoRemove(false);
    // Done: marked in the note before the old version goes (should that not
    // go now, it goes when the Song Maker next opens; a rename marked done is
    // never undone, whatever happens to the song after).
    if (renaming && !markRenameDone(journal)) {
        // (Done all the same; the recovery marks it when the Song Maker next
        // opens, and no song is changed until then.)
        if (error)
            *error = QStringLiteral("the song was renamed; close the Song Maker and open it again to finish");
        if (saved) {
            const QDir now(parent.filePath(newName));
            *saved = SavedSong{now.path(), now.filePath(playedMp3File(project)), now.filePath(project.lyricsFile),
                               now.filePath(base + QStringLiteral(".fksproj")), {}};
        }
        return true;
    }
    if (QDir(previous).removeRecursively())
        QFile::remove(journal);
    if (saved) {
        const QDir now(parent.filePath(newName));
        *saved = SavedSong{now.path(), now.filePath(playedMp3File(project)), now.filePath(project.lyricsFile),
                           now.filePath(base + QStringLiteral(".fksproj")), {}};
    }
    return true;
}

} // namespace

bool updateSavedSong(KaraokeProject project, const QString& projectPath, QString* error,
                     const QString& newInstrumentalMp3, const IntroMp3& intro)
{
    return rewriteSavedSong(std::move(project), projectPath, error, newInstrumentalMp3, intro);
}

bool renameSavedSong(const QString& projectPath, const QString& title, const QString& artist, SavedSong* saved,
                     QString* error, const IntroMp3& intro)
{
    KaraokeProject project;
    QString why;
    if (!loadProject(projectPath, &project, &why)) {
        if (error)
            *error = why;
        return false;
    }
    return editSavedSongDetails(projectPath, SongDetails{title, artist, project.originalKey}, saved, error, intro);
}

bool editSavedSongDetails(const QString& projectPath, const SongDetails& details, SavedSong* saved, QString* error,
                          const IntroMp3& intro)
{
    const QString& title = details.title;
    const QString& artist = details.artist;
    const auto fail = [error](const QString& why) {
        if (error)
            *error = why;
        return false;
    };
    const QString newTitle = title.simplified();
    const QString newArtist = artist.simplified();
    if (newTitle.isEmpty())
        return fail(QStringLiteral("a song needs a title"));
    KaraokeProject project;
    QString why;
    if (!loadProject(projectPath, &project, &why))
        return fail(why);
    const QDir song = QFileInfo(projectPath).dir();
    const QString name = song.dirName();
    QDir songs = song;
    if (!songs.cdUp())
        return fail(QStringLiteral("the song's folder cannot be found"));
    // Exports under its name now are found again by it (formerNames).
    const QString formerName = songFileBase(project.lyrics.artist, project.lyrics.title);
    if (formerName.compare(songFileBase(newArtist, newTitle), Qt::CaseInsensitive) != 0) {
        project.formerNames.removeAll(formerName);
        project.formerNames.append(formerName);
        while (project.formerNames.size() > 20)
            project.formerNames.removeFirst();
    }
    project.lyrics.title = newTitle;
    project.lyrics.artist = newArtist;
    project.originalKey = music::MusicalKey::fromIndex(details.originalKey) ? details.originalKey : -1;
    // Its new name: its own (perhaps only differently written), or the first
    // free one (another song's, or an old copy kept aside, is not free).
    const QString base = songFileBase(newArtist, newTitle);
    const QDir previous(QDir(transactions(songs.path())).filePath(QStringLiteral("previous")));
    QString newName;
    for (int n = 1; n < 1000 && newName.isEmpty(); ++n) {
        const QString candidate = n == 1 ? base : QStringLiteral("%1 (%2)").arg(base).arg(n);
        if (candidate.compare(name, Qt::CaseInsensitive) == 0
            || (!songs.exists(candidate) && !previous.exists(candidate)))
            newName = candidate;
    }
    if (newName.isEmpty())
        return fail(QStringLiteral("no free name for %1").arg(base));
    if (!rewriteSavedSong(project, projectPath, error, {}, intro, newName, saved, true))
        return false;
    if (saved && newName != base)
        saved->note = QStringLiteral("saved as \"%1\": another song already had that name").arg(newName);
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
