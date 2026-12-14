#include "songs/SongDelivery.h"

#include "SongSettings.h"
#include "cdg/CdgDecoder.h"
#include "library/Catalogue.h"
#include "library/ContentIdentity.h"
#include "library/UserStateStore.h"
#include "lyrics/FksIntro.h"
#include "lyrics/ModernLyrics.h"
#include "maker/IntroAudio.h"
#include "maker/KaraokeExport.h"
#include "maker/KaraokeProject.h"
#include "platform/EcdsaSignature.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <algorithm>

namespace songs {

namespace {

// The signed index (index bytes + signature in one object: see
// writeSignedIndex). Everything else is named by it.
constexpr auto kIndexKey = "fks-songs/index.signed.json";

QByteArray readFile(const QString& path, qint64 maximum = kMaximumSongFileBytes)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() < 0 || file.size() > maximum)
        return {};
    return file.readAll();
}

bool writeFile(const QString& path, const QByteArray& bytes)
{
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}

QString stamp(const QDateTime& when)
{
    return when.toUTC().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz"));
}

const IndexSong* findSong(const Index& index, const QString& id)
{
    const auto it = std::find_if(index.songs.cbegin(), index.songs.cend(),
                                 [&](const IndexSong& song) { return song.songId == id; });
    return it == index.songs.cend() ? nullptr : &*it;
}

QString storageError(const S3Result& result, const QString& action)
{
    return result.error.isEmpty() ? QStringLiteral("%1 failed").arg(action)
                                  : QStringLiteral("%1: %2").arg(action, result.error);
}

bool samePublishedSong(const SongManifest& current, const SongManifest& proposed)
{
    if (current.title != proposed.title || current.artist != proposed.artist
        || current.originalKey != proposed.originalKey || current.files.size() != proposed.files.size())
        return false;
    for (const FileEntry& file : proposed.files) {
        const auto it = std::find_if(current.files.cbegin(), current.files.cend(),
                                     [&](const FileEntry& old) { return old.name == file.name; });
        if (it == current.files.cend() || it->size != file.size || it->sha256 != file.sha256)
            return false;
    }
    return true;
}

// Every object of a song revision is written once and never replaced
// (If-None-Match): an index that names it can always rely on it, even when
// two pushes of the same song meet. Already there with the same bytes (an
// earlier, interrupted attempt): kept. Something else there: Taken, and the
// push uses the next revision number instead.
enum class PutOnce { Stored, Taken, Failed };

PutOnce putOnce(S3Client& client, const QString& key, const QByteArray& bytes, QString* error)
{
    const S3Result put = client.put(key, bytes, {}, true);
    if (put.preconditionFailed()) {
        const S3Result there = client.get(key, bytes.size());
        if (there.successful() && there.body == bytes)
            return PutOnce::Stored;
        if (!there.transportOk) {
            *error = storageError(there, QStringLiteral("checking %1 failed").arg(key.section(QLatin1Char('/'), -1)));
            return PutOnce::Failed;
        }
        return PutOnce::Taken;
    }
    if (!put.successful()) {
        *error = storageError(put, QStringLiteral("uploading %1 failed").arg(key.section(QLatin1Char('/'), -1)));
        return PutOnce::Failed;
    }
    const S3Result head = client.head(key);
    if (!head.successful() || head.contentLength != bytes.size()
        || (!put.etag.isEmpty() && !head.etag.isEmpty() && put.etag != head.etag)) {
        *error = QStringLiteral("the song server did not confirm %1 after upload").arg(key.section(QLatin1Char('/'), -1));
        return PutOnce::Failed;
    }
    return PutOnce::Stored;
}

// What this computer last published (the sending computer), so a song list
// that went missing or older on the server is never taken as the start of a
// new one: <dataFolder>/song-sharing/published.json, for this storage place
// and signing key only.
struct Published {
    quint64 generation = 0;
    QByteArray envelope;  // the signed index as published
};

QString publishedPath(const QString& dataFolder)
{
    return QDir(dataFolder).filePath(QStringLiteral("song-sharing/published.json"));
}

QString placeOf(const Connection& connection)
{
    return connection.endpoint.toString(QUrl::RemoveUserInfo | QUrl::StripTrailingSlash) + QLatin1Char('/')
        + connection.bucket;
}

std::optional<Published> readPublished(const QString& dataFolder, const Connection& connection, QString* error)
{
    QFile file(publishedPath(dataFolder));
    if (!file.exists())
        return Published{};
    if (!file.open(QIODevice::ReadOnly)) {
        *error = QStringLiteral("this computer's record of published songs could not be read");
        return std::nullopt;
    }
    QJsonParseError parse{};
    const QJsonObject root = QJsonDocument::fromJson(file.read(kMaximumSignedIndexBytes * 2), &parse).object();
    if (parse.error != QJsonParseError::NoError || root.value(QStringLiteral("format")).toInt() != 1
        || root.value(QStringLiteral("product")).toString() != QLatin1String("FrankiesKaraokeStudio.Songs.Published")) {
        *error = QStringLiteral("this computer's record of published songs is damaged");
        return std::nullopt;
    }
    // Another bucket or another signing key: a new start.
    if (root.value(QStringLiteral("place")).toString() != placeOf(connection)
        || root.value(QStringLiteral("signingKeySha256")).toString()
            != QString::fromLatin1(sha256(connection.signingPublicKey).toHex()))
        return Published{};
    Published published;
    const qint64 generation = root.value(QStringLiteral("generation")).toInteger(-1);
    const auto envelope = QByteArray::fromBase64Encoding(
        root.value(QStringLiteral("envelope")).toString().toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
    if (generation < 1 || !envelope) {
        *error = QStringLiteral("this computer's record of published songs is damaged");
        return std::nullopt;
    }
    published.generation = quint64(generation);
    published.envelope = *envelope;
    return published;
}

// Under a lock (a command-line push may run beside the program), and never
// replacing a record of a newer list.
bool writePublished(const QString& dataFolder, const Connection& connection, quint64 generation,
                    const QByteArray& envelope)
{
    const QString lockPath = publishedPath(dataFolder) + QStringLiteral(".lock");
    if (!QDir().mkpath(QFileInfo(lockPath).absolutePath()))
        return false;
    QLockFile lock(lockPath);
    if (!lock.tryLock(10000))
        return false;
    // A damaged record, or another list of the same generation, is kept as
    // it is and the write fails: it is never quietly replaced.
    QString readError;
    const std::optional<Published> existing = readPublished(dataFolder, connection, &readError);
    if (!existing)
        return false;
    if (existing->generation > generation)
        return true;
    if (existing->generation == generation)
        return existing->envelope == envelope;
    const QJsonObject root{{QStringLiteral("format"), 1},
                           {QStringLiteral("product"), QStringLiteral("FrankiesKaraokeStudio.Songs.Published")},
                           {QStringLiteral("place"), placeOf(connection)},
                           {QStringLiteral("signingKeySha256"),
                            QString::fromLatin1(sha256(connection.signingPublicKey).toHex())},
                           {QStringLiteral("generation"), qint64(generation)},
                           {QStringLiteral("envelope"), QString::fromLatin1(envelope.toBase64())}};
    const QString path = publishedPath(dataFolder);
    return QDir().mkpath(QFileInfo(path).absolutePath())
        && writeFile(path, QJsonDocument(root).toJson(QJsonDocument::Indented));
}

} // namespace

struct SongDelivery::FetchedIndex {
    bool ok = false;
    bool missing = false;
    QString error;
    Index index;
    QByteArray bytes;  // the signed envelope as stored
    QByteArray etag;
};

struct InstalledFile {
    QString name;
    QString path;
    QByteArray sha256;
};

struct InstalledSong {
    QString songId;
    int revision = 0;
    QString baseName;
    QList<InstalledFile> files;
};

struct SongDelivery::InstalledState {
    quint64 highestGeneration = 0;
    // The signed index accepted at highestGeneration, and the key it was
    // signed with: another index of the same generation is refused; a new
    // signing key (a new connection file) starts again.
    QByteArray acceptedIndexSha256;
    QByteArray signingKeySha256;
    QList<InstalledSong> songs;
};

struct SongDelivery::PreparedPush {
    SongManifest manifest;
    QByteArray manifestBytes;
    QHash<QString, QByteArray> files;
    QByteArray projectSha256;  // the saved project these files were made from
};

QString defaultDownloadedSongsFolder()
{
    const QString music = QStandardPaths::writableLocation(QStandardPaths::MusicLocation);
    return music.isEmpty() ? QString() : QDir(music).filePath(QStringLiteral("Karaoke Songs Received"));
}

QString localStatusName(LocalStatus status)
{
    switch (status) {
    case LocalStatus::New: return QStringLiteral("New");
    case LocalStatus::Updated: return QStringLiteral("Updated");
    case LocalStatus::UpToDate: return QStringLiteral("Up to date");
    case LocalStatus::ChangedHere: return QStringLiteral("Changed here");
    case LocalStatus::Missing: return QStringLiteral("Missing");
    }
    return {};
}

SongDelivery::SongDelivery(DeliveryConfig config)
    : m_config(std::move(config))
{
    if (m_config.libraryFolder.isEmpty())
        m_config.libraryFolder = defaultDownloadedSongsFolder();
    if (!m_config.clock)
        m_config.clock = [] { return QDateTime::currentDateTimeUtc(); };
}

S3Client SongDelivery::storage() const
{
    return S3Client(S3Config{m_config.connection.endpoint,
                             m_config.connection.bucket,
                             {m_config.connection.accessKeyId, m_config.connection.secretAccessKey},
                             m_config.timeoutMs,
                             m_config.allowLocalHttp,
                             m_config.clock});
}

SongDelivery::FetchedIndex SongDelivery::fetchIndex(bool enforceRollback)
{
    FetchedIndex fetched;
    S3Client client = storage();
    const S3Result indexReply = client.get(QString::fromLatin1(kIndexKey), kMaximumSignedIndexBytes);
    if (indexReply.notFound()) {
        fetched.ok = true;
        fetched.missing = true;
        fetched.index.updated = QDateTime::fromString(QStringLiteral("1970-01-01T00:00:00Z"), Qt::ISODate);
        return fetched;
    }
    if (!indexReply.successful()) {
        fetched.error = storageError(indexReply, QStringLiteral("the song index could not be fetched"));
        return fetched;
    }
    QString parseError;
    const std::optional<QByteArray> indexBytes =
        openSignedIndex(indexReply.body, m_config.connection.signingPublicKey, &parseError);
    if (!indexBytes) {
        fetched.error = parseError;
        return fetched;
    }
    const auto index = readIndex(*indexBytes, &parseError);
    if (!index) {
        fetched.error = parseError;
        return fetched;
    }
    if (enforceRollback) {
        QString stateError;
        const InstalledState installed = readInstalled(&stateError);
        if (!stateError.isEmpty()) {
            fetched.error = stateError;
            return fetched;
        }
        const bool sameKey = installed.signingKeySha256.isEmpty()
            || installed.signingKeySha256 == sha256(m_config.connection.signingPublicKey);
        if (sameKey && index->generation < installed.highestGeneration) {
            fetched.error = QStringLiteral("the song index is older than one already accepted on this computer");
            return fetched;
        }
        if (sameKey && index->generation == installed.highestGeneration
            && !installed.acceptedIndexSha256.isEmpty()
            && sha256(indexReply.body) != installed.acceptedIndexSha256) {
            fetched.error = QStringLiteral("the song index was replaced by a different one of the same age");
            return fetched;
        }
    }
    fetched.ok = true;
    fetched.index = *index;
    fetched.bytes = indexReply.body;
    fetched.etag = indexReply.etag;
    return fetched;
}

std::optional<SongDelivery::PreparedPush> SongDelivery::preparePush(
    const QString& projectPath, int revision, QString* error)
{
    const QByteArray projectBefore = readFile(projectPath, maker::kMaxProjectBytes);
    if (projectBefore.isEmpty()) {
        if (error)
            *error = QStringLiteral("the saved song could not be read");
        return std::nullopt;
    }
    maker::KaraokeProject project;
    if (!maker::loadProject(projectPath, &project, error))
        return std::nullopt;
    const QString songId = maker::songIdentity(project);
    if (!validSongId(songId)) {
        if (error)
            *error = QStringLiteral("the saved song has no valid stable song id");
        return std::nullopt;
    }
    const QDir source = QFileInfo(projectPath).dir();
    const QString played = source.filePath(maker::playedMp3File(project));
    const QString instrumental = source.filePath(project.instrumentalFile);
    const QString modern = source.filePath(QFileInfo(played).completeBaseName()
                                           + QStringLiteral(".fkslyrics"));
    if (!project.fksIntro || project.introMadeMs != lyrics::kFksIntroMs
        || maker::musicSha256(instrumental) != project.introMadeFrom) {
        if (error) {
            *error = QStringLiteral("the saved song does not have the current 5-second FKS opening; open it, save it, and try again");
        }
        return std::nullopt;
    }
    const QByteArray playedBytes = readFile(played);
    const QByteArray musicBytes = readFile(instrumental);
    const qint64 playedMs = maker::mp3DurationMs(maker::mp3Audio(playedBytes));
    const qint64 musicMs = maker::mp3DurationMs(maker::mp3Audio(musicBytes));
    if (playedMs <= 0 || musicMs <= 0 || qAbs(playedMs - musicMs - project.introMadeMs) > 150
        || !QFileInfo::exists(modern)) {
        if (error)
            *error = QStringLiteral("the saved song's playback files do not match; open it, save it, and try again");
        return std::nullopt;
    }

    QTemporaryDir temporary;
    if (!temporary.isValid()) {
        if (error)
            *error = QStringLiteral("temporary storage for the finished song could not be made");
        return std::nullopt;
    }
    const maker::ExportSong exportSong{
        played, source.filePath(project.lyricsFile), project.lyrics.title, project.lyrics.artist,
        modern, QString::fromLatin1(project.sourceSha256.toHex()), project.formerNames, songId,
        maker::originalKeyName(project)};
    const QList<maker::ExportOutcome> outcomes = maker::exportSongs({exportSong}, temporary.path());
    if (outcomes.size() != 1 || outcomes.first().status == maker::ExportOutcome::Status::Failed) {
        if (error) {
            *error = outcomes.isEmpty() ? QStringLiteral("the finished song could not be prepared")
                                       : outcomes.first().detail;
        }
        return std::nullopt;
    }
    const QString base = QFileInfo(outcomes.first().mp3Path).completeBaseName();
    PreparedPush prepared;
    const QList<QPair<QString, QString>> names{
        {QStringLiteral("song.mp3"), QDir(temporary.path()).filePath(base + QStringLiteral(".mp3"))},
        {QStringLiteral("song.cdg"), QDir(temporary.path()).filePath(base + QStringLiteral(".cdg"))},
        {QStringLiteral("song.fkslyrics"), QDir(temporary.path()).filePath(base + QStringLiteral(".fkslyrics"))}};
    for (const auto& [name, path] : names) {
        if (!QFileInfo::exists(path))
            continue;
        const QByteArray bytes = readFile(path);
        if (bytes.isEmpty()) {
            if (error)
                *error = QStringLiteral("a finished playback file could not be read");
            return std::nullopt;
        }
        prepared.files.insert(name, bytes);
        const QString role = name == QLatin1String("song.mp3") ? QStringLiteral("audio")
            : name == QLatin1String("song.cdg") ? QStringLiteral("cdg")
                                                : QStringLiteral("modernLyrics");
        prepared.manifest.files.append(FileEntry{name, role, bytes.size(), sha256(bytes)});
    }
    prepared.manifest.songId = songId;
    prepared.manifest.revision = revision;
    prepared.manifest.title = project.lyrics.title;
    prepared.manifest.artist = project.lyrics.artist;
    prepared.manifest.originalKey = maker::originalKeyName(project);
    prepared.manifest.durationMs = playedMs;
    prepared.manifest.lyricsMode = prepared.files.contains(QStringLiteral("song.fkslyrics"))
        ? QStringLiteral("modern") : QStringLiteral("cdg");
    prepared.manifest.pushed = m_config.clock();
    prepared.manifestBytes = writeSongManifest(prepared.manifest);
    QString validationError;
    if (!readSongManifest(prepared.manifestBytes, &validationError)) {
        if (error)
            *error = validationError;
        return std::nullopt;
    }
    // The files must come from one saved version of the song.
    if (readFile(projectPath, maker::kMaxProjectBytes) != projectBefore) {
        if (error)
            *error = QStringLiteral("the song was saved again while it was being prepared; try again");
        return std::nullopt;
    }
    prepared.projectSha256 = sha256(projectBefore);
    return prepared;
}

PushResult SongDelivery::pushProject(const QString& projectPath)
{
    PushResult result;
    if (m_config.connection.signingPrivateKey.size() != 32) {
        result.message = QStringLiteral("the private song signing key is not available on this Mac");
        return result;
    }
    for (int attempt = 0; attempt < 3; ++attempt) {
        FetchedIndex current = fetchIndex(false);
        if (!current.ok) {
            result.message = current.error;
            return result;
        }
        QString projectError;
        const std::optional<Published> published =
            readPublished(m_config.dataFolder, m_config.connection, &projectError);
        if (!published) {
            result.message = projectError;
            return result;
        }
        // The list to add to. Normally the one on the server; when that is
        // missing although this computer published before, the last one it
        // published (so no song drops out and the count never goes back).
        Index base = current.index;
        if (current.missing && published->generation > 0) {
            const auto bytes = openSignedIndex(published->envelope, m_config.connection.signingPublicKey, &projectError);
            const auto index = bytes ? readIndex(*bytes, &projectError) : std::nullopt;
            if (!index) {
                result.message = QStringLiteral("the song list is missing on the server, and this computer's copy could not be read (%1)")
                                     .arg(projectError);
                return result;
            }
            base = *index;
        } else if (!current.missing && current.index.generation < published->generation) {
            result.message = QStringLiteral("the song list on the server is older than the one this computer published; nothing was sent");
            return result;
        } else if (!current.missing && current.index.generation == published->generation
                   && current.bytes != published->envelope) {
            result.message = QStringLiteral("the song list on the server is not the one this computer published; nothing was sent");
            return result;
        }

        maker::KaraokeProject identityProject;
        if (!maker::loadProject(projectPath, &identityProject, &projectError)) {
            result.message = projectError;
            return result;
        }
        result.songId = maker::songIdentity(identityProject);
        const IndexSong* old = findSong(base, result.songId);
        int revision = old ? old->revision + 1 : 1;
        auto prepared = preparePush(projectPath, revision, &projectError);
        if (!prepared) {
            result.message = projectError;
            return result;
        }
        S3Client client = storage();
        if (old) {
            const S3Result oldDescription = client.get(
                revisionPrefix(old->songId, old->revision) + QStringLiteral("song.json"),
                kMaximumSongJsonBytes);
            if (!oldDescription.successful() || oldDescription.body.size() != old->songJsonSize
                || sha256(oldDescription.body) != old->songJsonSha256) {
                result.message = QStringLiteral("the current remote song description could not be verified");
                return result;
            }
            const auto oldManifest = readSongManifest(oldDescription.body, &projectError);
            if (!oldManifest) {
                result.message = projectError;
                return result;
            }
            if (samePublishedSong(*oldManifest, prepared->manifest) && !current.missing) {
                result.alreadyUpToDate = true;
                result.confirmed = true;
                result.revision = old->revision;
                result.message = QStringLiteral("already up to date on the server");
                QStringList notes;
                if (!writePublished(m_config.dataFolder, m_config.connection, current.index.generation,
                                    current.bytes))
                    notes << QStringLiteral("this computer's record of the song list could not be saved");
                if (!recordPush(*oldManifest, prepared->projectSha256, &projectError))
                    notes << projectError;
                if (!notes.isEmpty())
                    result.message = QStringLiteral("already up to date on the server, but %1")
                                         .arg(notes.join(QStringLiteral("; ")));
                return result;
            }
        }

        // The revision's files and description, each written once. A
        // revision number already used by something else (another push of
        // this song that met this one, or an attempt with other content
        // that never published): the next number.
        bool stored = false;
        for (int tries = 0; tries < 6 && !stored; ++tries) {
            if (tries > 0) {
                ++revision;
                prepared = preparePush(projectPath, revision, &projectError);
                if (!prepared) {
                    result.message = projectError;
                    return result;
                }
            }
            const QString prefix = revisionPrefix(prepared->manifest.songId, revision);
            PutOnce outcome = PutOnce::Stored;
            for (const FileEntry& file : prepared->manifest.files) {
                outcome = putOnce(client, prefix + file.name, prepared->files.value(file.name), &result.message);
                if (outcome != PutOnce::Stored)
                    break;
            }
            if (outcome == PutOnce::Stored)
                outcome = putOnce(client, prefix + QStringLiteral("song.json"), prepared->manifestBytes, &result.message);
            if (outcome == PutOnce::Taken) {
                // The description of an earlier attempt that never
                // published, for these same files (it differs only in when
                // it was made): used as it is.
                const S3Result there = client.get(prefix + QStringLiteral("song.json"), kMaximumSongJsonBytes);
                const auto earlier = there.successful() ? readSongManifest(there.body, nullptr) : std::nullopt;
                if (earlier && earlier->songId == prepared->manifest.songId && earlier->revision == revision
                    && earlier->lyricsMode == prepared->manifest.lyricsMode
                    && earlier->durationMs == prepared->manifest.durationMs
                    && samePublishedSong(*earlier, prepared->manifest)) {
                    prepared->manifest = *earlier;
                    prepared->manifestBytes = there.body;
                    outcome = PutOnce::Stored;
                }
            }
            if (outcome == PutOnce::Failed)
                return result;
            stored = outcome == PutOnce::Stored;
        }
        if (!stored) {
            result.message = QStringLiteral("no free version number was found for this song on the server; try again");
            return result;
        }
        result.message.clear();

        Index next = base;
        next.generation = base.generation + 1;
        next.updated = m_config.clock();
        IndexSong nextSong{prepared->manifest.songId, revision, prepared->manifest.title,
                           prepared->manifest.artist, prepared->manifest.originalKey,
                           sha256(prepared->manifestBytes), prepared->manifestBytes.size()};
        if (old) {
            for (IndexSong& listed : next.songs) {
                if (listed.songId == old->songId) {
                    listed = nextSong;
                    break;
                }
            }
        } else {
            next.songs.append(nextSong);
        }
        std::sort(next.songs.begin(), next.songs.end(), [](const IndexSong& a, const IndexSong& b) {
            return a.songId < b.songId;
        });
        const QByteArray nextBytes = writeIndex(next);
        const QByteArray nextSignature = ecdsa::signP256Sha256(
            m_config.connection.signingPrivateKey, m_config.connection.signingPublicKey, nextBytes);
        if (nextSignature.isEmpty()) {
            result.message = QStringLiteral("the song index could not be signed");
            return result;
        }
        // One object, uploaded only if nobody else changed the index since
        // it was read (If-Match / If-None-Match): the push is published by
        // this single write or not at all.
        const QByteArray envelope = writeSignedIndex(nextBytes, nextSignature);
        const S3Result indexPut = client.put(QString::fromLatin1(kIndexKey), envelope,
                                             current.etag, current.missing);
        if (indexPut.preconditionFailed())
            continue;
        // From here on the new list may be on the server even if a step
        // fails: the push is then "not confirmed", never "nothing changed".
        result.mayHaveArrived = true;
        if (!indexPut.successful()) {
            result.message = storageError(indexPut, QStringLiteral("publishing the song index failed"));
            return result;
        }
        // Confirmed only when the server gives back exactly this list, and
        // the description and files it names.
        const S3Result readBack = client.get(QString::fromLatin1(kIndexKey), kMaximumSignedIndexBytes);
        if (!readBack.successful() || readBack.body != envelope) {
            result.message = QStringLiteral("the published song index did not read back exactly; the push is not confirmed");
            return result;
        }
        const QString prefix = revisionPrefix(prepared->manifest.songId, revision);
        const S3Result description = client.get(prefix + QStringLiteral("song.json"), kMaximumSongJsonBytes);
        bool filesThere = description.successful() && description.body == prepared->manifestBytes;
        for (const FileEntry& file : prepared->manifest.files) {
            if (!filesThere)
                break;
            const S3Result head = client.head(prefix + file.name);
            filesThere = head.successful() && head.contentLength == file.size;
        }
        if (!filesThere) {
            result.message = QStringLiteral("the song's files did not read back as sent; the push is not confirmed");
            return result;
        }
        result.confirmed = true;
        result.revision = revision;
        result.message = QStringLiteral("song revision %1 was pushed and confirmed").arg(revision);
        QStringList notes;
        if (!writePublished(m_config.dataFolder, m_config.connection, next.generation, envelope))
            notes << QStringLiteral("this computer's record of the song list could not be saved");
        QString recordError;
        if (!recordPush(prepared->manifest, prepared->projectSha256, &recordError))
            notes << recordError;
        if (!notes.isEmpty()) {
            result.message = QStringLiteral("the push was confirmed, but %1").arg(notes.join(QStringLiteral("; ")));
        }
        return result;
    }
    result.message = QStringLiteral("the song index kept changing; try the push again");
    return result;
}

SongDelivery::InstalledState SongDelivery::readInstalled(QString* error) const
{
    InstalledState state;
    const QString path = QDir(m_config.dataFolder).filePath(QStringLiteral("song-sharing/installed.json"));
    QFile file(path);
    if (!file.exists())
        return state;
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = QStringLiteral("the installed-song record could not be read");
        return state;
    }
    const QByteArray json = file.read(1024 * 1024 + 1);
    QJsonParseError parse{};
    const QJsonObject root = QJsonDocument::fromJson(json, &parse).object();
    if (parse.error != QJsonParseError::NoError || root.value(QStringLiteral("format")).toInt() != 1
        || root.value(QStringLiteral("product")).toString()
            != QLatin1String("FrankiesKaraokeStudio.Songs.Installed")) {
        if (error)
            *error = QStringLiteral("the installed-song record is damaged");
        return {};
    }
    const qint64 generation = root.value(QStringLiteral("highestGeneration")).toInteger(-1);
    if (generation < 0) {
        if (error)
            *error = QStringLiteral("the installed-song record is damaged");
        return {};
    }
    state.highestGeneration = quint64(generation);
    state.acceptedIndexSha256 = QByteArray::fromHex(root.value(QStringLiteral("acceptedIndexSha256")).toString().toLatin1());
    state.signingKeySha256 = QByteArray::fromHex(root.value(QStringLiteral("signingKeySha256")).toString().toLatin1());
    for (const QJsonValue& value : root.value(QStringLiteral("songs")).toArray()) {
        const QJsonObject object = value.toObject();
        InstalledSong song;
        song.songId = object.value(QStringLiteral("songId")).toString();
        song.revision = object.value(QStringLiteral("revision")).toInt();
        song.baseName = object.value(QStringLiteral("baseName")).toString();
        if (!validSongId(song.songId) || song.revision < 0 || song.baseName.isEmpty()) {
            if (error)
                *error = QStringLiteral("the installed-song record is damaged");
            return {};
        }
        for (const QJsonValue& fileValue : object.value(QStringLiteral("files")).toArray()) {
            const QJsonObject fileObject = fileValue.toObject();
            InstalledFile installed{fileObject.value(QStringLiteral("name")).toString(),
                                    fileObject.value(QStringLiteral("path")).toString(),
                                    QByteArray::fromHex(fileObject.value(QStringLiteral("sha256")).toString().toLatin1())};
            if (installed.path.isEmpty() || installed.sha256.size() != 32) {
                if (error)
                    *error = QStringLiteral("the installed-song record is damaged");
                return {};
            }
            song.files.append(installed);
        }
        state.songs.append(song);
    }
    return state;
}

bool SongDelivery::writeInstalled(const InstalledState& state, QString* error) const
{
    QJsonArray songsJson;
    for (const InstalledSong& song : state.songs) {
        QJsonArray files;
        for (const InstalledFile& file : song.files) {
            files.append(QJsonObject{{QStringLiteral("name"), file.name},
                                     {QStringLiteral("path"), file.path},
                                     {QStringLiteral("sha256"), QString::fromLatin1(file.sha256.toHex())}});
        }
        songsJson.append(QJsonObject{{QStringLiteral("songId"), song.songId},
                                     {QStringLiteral("revision"), song.revision},
                                     {QStringLiteral("baseName"), song.baseName},
                                     {QStringLiteral("files"), files}});
    }
    const QJsonObject root{{QStringLiteral("format"), 1},
                           {QStringLiteral("product"),
                            QStringLiteral("FrankiesKaraokeStudio.Songs.Installed")},
                           {QStringLiteral("highestGeneration"), qint64(state.highestGeneration)},
                           {QStringLiteral("acceptedIndexSha256"), QString::fromLatin1(state.acceptedIndexSha256.toHex())},
                           {QStringLiteral("signingKeySha256"), QString::fromLatin1(state.signingKeySha256.toHex())},
                           {QStringLiteral("songs"), songsJson}};
    const QString path = QDir(m_config.dataFolder).filePath(QStringLiteral("song-sharing/installed.json"));
    if (!QDir().mkpath(QFileInfo(path).absolutePath())
        || !writeFile(path, QJsonDocument(root).toJson(QJsonDocument::Indented))) {
        if (error)
            *error = QStringLiteral("the installed-song record could not be saved");
        return false;
    }
    return true;
}

void SongDelivery::accept(InstalledState* state, const FetchedIndex& fetched) const
{
    if (fetched.missing)
        return;
    const QByteArray key = sha256(m_config.connection.signingPublicKey);
    if (!state->signingKeySha256.isEmpty() && state->signingKeySha256 != key) {
        // Songs from a list signed with another key (a new connection): the
        // files stay, but their version numbers mean nothing here, so every
        // song on the new list is offered as an update.
        for (InstalledSong& song : state->songs)
            song.revision = 0;
    }
    if (state->signingKeySha256 != key || fetched.index.generation >= state->highestGeneration) {
        state->highestGeneration = fetched.index.generation;
        state->acceptedIndexSha256 = sha256(fetched.bytes);
        state->signingKeySha256 = key;
    }
}

CheckResult SongDelivery::check()
{
    CheckResult result;
    FetchedIndex fetched = fetchIndex(true);
    if (!fetched.ok) {
        result.message = fetched.error;
        return result;
    }
    QString stateError;
    InstalledState installed = readInstalled(&stateError);
    if (!stateError.isEmpty()) {
        result.message = stateError;
        return result;
    }
    accept(&installed, fetched);
    if (!writeInstalled(installed, &stateError)) {
        result.message = stateError;
        return result;
    }
    result.ok = true;
    result.generation = fetched.index.generation;
    for (const IndexSong& remote : fetched.index.songs) {
        AvailableSong available;
        available.remote = remote;
        const auto local = std::find_if(installed.songs.cbegin(), installed.songs.cend(),
                                        [&](const InstalledSong& song) { return song.songId == remote.songId; });
        if (local == installed.songs.cend()) {
            available.status = LocalStatus::New;
        } else {
            available.localBaseName = local->baseName;
            bool missing = false;
            bool changed = false;
            for (const InstalledFile& file : local->files) {
                const QByteArray bytes = readFile(file.path);
                if (bytes.isEmpty())
                    missing = true;
                else if (sha256(bytes) != file.sha256)
                    changed = true;
            }
            available.status = missing ? LocalStatus::Missing
                : changed ? LocalStatus::ChangedHere
                : remote.revision > local->revision ? LocalStatus::Updated
                                                    : LocalStatus::UpToDate;
        }
        result.songs.append(available);
    }
    result.message = QStringLiteral("the signed song index was checked");
    return result;
}

InstallResult SongDelivery::downloadAndInstall(const QString& songId,
                                               bool replaceEvenThoughChangedHere)
{
    InstallResult result;
    result.songId = songId;
    const CheckResult checked = check();
    if (!checked.ok) {
        result.message = checked.message;
        return result;
    }
    const auto available = std::find_if(checked.songs.cbegin(), checked.songs.cend(),
                                        [&](const AvailableSong& song) { return song.remote.songId == songId; });
    if (available == checked.songs.cend()) {
        result.message = QStringLiteral("that song is not in the current signed index");
        return result;
    }
    if (available->status == LocalStatus::UpToDate) {
        result.installed = true;
        result.revision = available->remote.revision;
        result.message = QStringLiteral("the song is already installed");
        return result;
    }
    if (available->status == LocalStatus::ChangedHere && !replaceEvenThoughChangedHere) {
        result.message = QStringLiteral("the installed song was changed here; explicit permission is required to replace it");
        return result;
    }
    for (const QString& root : m_config.existingLibraryRoots) {
        if (Catalogue::canonicalPath(root) == Catalogue::canonicalPath(m_config.libraryFolder))
            continue; // already added by S2 after an earlier installation
        if (Catalogue::mayBeInsideOrEqual(m_config.libraryFolder, root)
            || Catalogue::mayBeInsideOrEqual(root, m_config.libraryFolder)) {
            result.message = QStringLiteral("the downloaded-songs folder must be separate from every existing music folder");
            return result;
        }
    }
    if (!QDir().mkpath(m_config.libraryFolder)) {
        result.message = QStringLiteral("the downloaded-songs folder could not be made");
        return result;
    }

    FetchedIndex fetched = fetchIndex(true);
    if (!fetched.ok) {
        result.message = fetched.error;
        return result;
    }
    const IndexSong* indexSong = findSong(fetched.index, songId);
    if (!indexSong) {
        result.message = QStringLiteral("the song disappeared from the current signed index");
        return result;
    }
    S3Client client = storage();
    const QString prefix = revisionPrefix(songId, indexSong->revision);
    const S3Result description = client.get(prefix + QStringLiteral("song.json"), kMaximumSongJsonBytes);
    if (!description.successful() || description.body.size() != indexSong->songJsonSize
        || sha256(description.body) != indexSong->songJsonSha256) {
        result.message = QStringLiteral("the downloaded song description did not match the signed index");
        return result;
    }
    QString manifestError;
    const auto manifest = readSongManifest(description.body, &manifestError);
    if (!manifest || manifest->songId != songId || manifest->revision != indexSong->revision) {
        result.message = manifest ? QStringLiteral("the downloaded song description names another revision")
                                  : manifestError;
        return result;
    }

    const QString downloadRoot = QDir(m_config.dataFolder).filePath(
        QStringLiteral("song-sharing/downloading/%1-r%2").arg(songId).arg(indexSong->revision));
    // Whatever an earlier, interrupted attempt left is never used: start clean.
    QDir(downloadRoot).removeRecursively();
    struct RemoveWhenDone {
        QString path;
        ~RemoveWhenDone() { QDir(path).removeRecursively(); }
    } removeWhenDone{downloadRoot};
    if (!QDir().mkpath(downloadRoot) || !writeFile(QDir(downloadRoot).filePath(QStringLiteral("song.json")),
                                                   description.body)) {
        result.message = QStringLiteral("temporary storage for the downloaded song could not be prepared");
        return result;
    }
    for (const FileEntry& file : manifest->files) {
        const S3Result downloaded = client.get(prefix + file.name, file.size);
        if (!downloaded.successful() || downloaded.body.size() != file.size
            || sha256(downloaded.body) != file.sha256
            || !writeFile(QDir(downloadRoot).filePath(file.name), downloaded.body)) {
            result.message = QStringLiteral("%1 was not downloaded and verified completely").arg(file.name);
            return result;
        }
    }
    const QString mp3 = QDir(downloadRoot).filePath(QStringLiteral("song.mp3"));
    const QString cdg = QDir(downloadRoot).filePath(QStringLiteral("song.cdg"));
    const QByteArray mp3Bytes = readFile(mp3);
    if (maker::mp3DurationMs(maker::mp3Audio(mp3Bytes)) <= 0) {
        result.message = QStringLiteral("the downloaded MP3 frames are damaged");
        return result;
    }
    const QByteArray cdgBytes = readFile(cdg);
    cdg::CdgDecoder decoder;
    decoder.setData(std::vector<std::uint8_t>(cdgBytes.begin(), cdgBytes.end()));
    if (decoder.trailingBytes() != 0 || decoder.graphicsPacketCount() == 0) {
        result.message = QStringLiteral("the downloaded CD+G is damaged");
        return result;
    }
    const QString modern = QDir(downloadRoot).filePath(QStringLiteral("song.fkslyrics"));
    if (manifest->lyricsMode == QLatin1String("modern")) {
        QByteArray modernBytes;
        QString why;
        lyrics::ModernLyrics parsed;
        if (!lyrics::readSidecar(modern, &modernBytes, &why)
            || !lyrics::parse(modernBytes, &parsed, &why)
            || parsed.audioSha256 != sha256(maker::mp3Audio(mp3Bytes))) {
            result.message = QStringLiteral("the downloaded modern lyrics are damaged (%1)").arg(why);
            return result;
        }
    }

    QString installedError;
    InstalledState installed = readInstalled(&installedError);
    if (!installedError.isEmpty()) {
        result.message = installedError;
        return result;
    }
    auto old = std::find_if(installed.songs.begin(), installed.songs.end(),
                            [&](const InstalledSong& song) { return song.songId == songId; });
    // Looked at again now, just before anything is replaced (it may have
    // been changed here while the song was downloading). Key/Tempo and play
    // history are carried only from this song's own installed files.
    QString oldMp3;
    QString oldIdentity;
    if (old != installed.songs.end()) {
        QString oldCdg;
        bool changedHere = false;
        for (const InstalledFile& file : old->files) {
            const QByteArray bytes = readFile(file.path);
            // Gone since the check that showed the song as Missing: expected.
            // Gone, empty or unreadable otherwise: changed here.
            if (bytes.isEmpty() ? (QFileInfo::exists(file.path) || available->status != LocalStatus::Missing)
                                : sha256(bytes) != file.sha256)
                changedHere = true;
            if (file.name == QLatin1String("song.mp3") && !bytes.isEmpty())
                oldMp3 = file.path;
            if (file.name == QLatin1String("song.cdg") && !bytes.isEmpty())
                oldCdg = file.path;
        }
        if (changedHere && !replaceEvenThoughChangedHere) {
            result.message = QStringLiteral("the installed song was changed here; explicit permission is required to replace it");
            return result;
        }
        if (!oldMp3.isEmpty() && !oldCdg.isEmpty())
            oldIdentity = contentIdentity(oldMp3, oldCdg);
    }
    const QString base = old == installed.songs.end()
        ? maker::songFileBase(manifest->artist, manifest->title) : old->baseName;
    const QString recovery = QDir(m_config.dataFolder).filePath(
        QStringLiteral("song-sharing/replaced/%1").arg(stamp(m_config.clock())));
    maker::ExportSong exportSong{mp3, cdg, manifest->title, manifest->artist,
                                 manifest->lyricsMode == QLatin1String("modern") ? modern : QString(),
                                 maker::id3Source(mp3Bytes), {}, songId, manifest->originalKey, base};
    maker::ExportOptions options;
    options.replaceChanged = old != installed.songs.end();
    options.keepEarlierIn = recovery;
    options.receivedSong = true;
    const QList<maker::ExportOutcome> outcomes = maker::exportSongs({exportSong}, m_config.libraryFolder, options);
    if (outcomes.size() != 1
        || (outcomes.first().status != maker::ExportOutcome::Status::Written
            && outcomes.first().status != maker::ExportOutcome::Status::Updated
            && outcomes.first().status != maker::ExportOutcome::Status::AlreadyThere)) {
        result.message = outcomes.isEmpty() ? QStringLiteral("the downloaded song could not be installed")
                                            : outcomes.first().detail;
        return result;
    }
    const QString newMp3 = outcomes.first().mp3Path;
    const QString newCdg = outcomes.first().cdgPath;
    const QString newIdentity = contentIdentity(newMp3, newCdg);
    if (newIdentity.isEmpty()) {
        result.message = QStringLiteral("the installed song could not be identified");
        return result;
    }
    const QString installedBase = QFileInfo(newMp3).completeBaseName();
    InstalledSong record;
    record.songId = songId;
    record.revision = manifest->revision;
    record.baseName = installedBase;
    for (const FileEntry& file : manifest->files) {
        const QString path = file.name == QLatin1String("song.mp3") ? newMp3
            : file.name == QLatin1String("song.cdg")                ? newCdg
                : QDir(m_config.libraryFolder).filePath(installedBase + QStringLiteral(".fkslyrics"));
        const QByteArray bytes = readFile(path);
        if (bytes.isEmpty()) {
            result.message = QStringLiteral("the installed song could not be read back");
            return result;
        }
        record.files.append(InstalledFile{file.name, path, sha256(bytes)});
    }

    // Key/Tempo and play history follow the song to its new content: asked
    // for before the installed record is written, so the request is never
    // lost once the song shows as installed (the program keeps it until done).
    // Only when the song went where its earlier files were: under another
    // name, the files there were not this song's. A failure leaves the song
    // installed and is reported as a note.
    QStringList notes;
    if (!oldIdentity.isEmpty() && oldIdentity != newIdentity
        && Catalogue::canonicalPath(oldMp3) == Catalogue::canonicalPath(newMp3)) {
        QString why;
        if (m_config.carryOverIdentity) {
            if (!m_config.carryOverIdentity(oldIdentity, newIdentity, newMp3, newCdg, &why))
                notes << QStringLiteral("its Key/Tempo and history could not be carried over (%1)").arg(why);
        } else {
            if (!m_config.songSettingsPath.isEmpty()) {
                SongSettingsStore settings(m_config.songSettingsPath);
                if (!settings.copySettings(oldIdentity, newIdentity, SongPair{newMp3, newCdg}))
                    notes << QStringLiteral("its Key/Tempo setting could not be carried over");
            }
            if (!m_config.userStatePath.isEmpty()) {
                UserStateStore history(m_config.userStatePath);
                if (!history.open(&why, m_config.existingLibraryRoots, false)
                    || !history.copyPlayHistory(oldIdentity,
                        PlayHistoryEntry{newIdentity, 0, 0, m_config.libraryFolder,
                                         QFileInfo(newMp3).fileName(), QFileInfo(newMp3).size(),
                                         QFileInfo(newCdg).size()}, &why))
                    notes << QStringLiteral("its play history could not be carried over (%1)").arg(why);
            }
        }
    }
    if (old == installed.songs.end())
        installed.songs.append(record);
    else
        *old = record;
    accept(&installed, fetched);
    if (!writeInstalled(installed, &installedError)) {
        result.message = QStringLiteral("the song was installed, but its installed-song record could not be saved: %1").arg(installedError);
        return result;
    }
    result.installed = true;
    result.revision = manifest->revision;
    result.mp3Path = newMp3;
    result.message = QStringLiteral("the song was downloaded, verified, and installed");
    if (m_config.addLibraryRoot) {
        QString why;
        if (!m_config.addLibraryRoot(m_config.libraryFolder, &why))
            notes << QStringLiteral("the folder could not be added to the library (%1)").arg(why);
    }
    if (!notes.isEmpty())
        result.message = QStringLiteral("the song was installed, but %1").arg(notes.join(QStringLiteral("; ")));
    return result;
}

bool SongDelivery::recordPush(const SongManifest& song, const QByteArray& projectSha256, QString* error) const
{
    const QString path = QDir(m_config.dataFolder).filePath(QStringLiteral("maker/pushed-songs.json"));
    QJsonObject root{{QStringLiteral("format"), 1},
                     {QStringLiteral("product"), QStringLiteral("FrankiesKaraokeStudio.Songs.Pushed")}};
    QFile existing(path);
    if (existing.open(QIODevice::ReadOnly)) {
        const QJsonObject read = QJsonDocument::fromJson(existing.read(1024 * 1024)).object();
        if (!read.isEmpty())
            root = read;
        existing.close();
    }
    QJsonObject entries = root.value(QStringLiteral("songs")).toObject();
    QJsonObject hashes;
    for (const FileEntry& file : song.files)
        hashes.insert(file.name, QString::fromLatin1(file.sha256.toHex()));
    entries.insert(song.songId,
                   QJsonObject{{QStringLiteral("revision"), song.revision},
                               {QStringLiteral("confirmed"), m_config.clock().toUTC().toString(Qt::ISODate)},
                               {QStringLiteral("projectSha256"), QString::fromLatin1(projectSha256.toHex())},
                               {QStringLiteral("fileSha256"), hashes}});
    root.insert(QStringLiteral("songs"), entries);
    if (!QDir().mkpath(QFileInfo(path).absolutePath())
        || !writeFile(path, QJsonDocument(root).toJson(QJsonDocument::Indented))) {
        if (error)
            *error = QStringLiteral("the local confirmed-push record could not be written");
        return false;
    }
    return true;
}

PushedRecord pushedRecord(const QString& dataFolder, const QString& projectPath)
{
    PushedRecord record;
    maker::KaraokeProject project;
    if (!maker::loadProject(projectPath, &project, nullptr))
        return record;
    QFile file(QDir(dataFolder).filePath(QStringLiteral("maker/pushed-songs.json")));
    if (!file.open(QIODevice::ReadOnly))
        return record;
    const QJsonObject entry = QJsonDocument::fromJson(file.read(1024 * 1024)).object()
                                  .value(QStringLiteral("songs")).toObject()
                                  .value(maker::songIdentity(project)).toObject();
    record.revision = entry.value(QStringLiteral("revision")).toInt();
    if (record.revision > 0) {
        // A project that cannot be read counts as changed (never "sent").
        const QByteArray bytes = readFile(projectPath, maker::kMaxProjectBytes);
        record.changedSince = bytes.isEmpty()
            || QString::fromLatin1(sha256(bytes).toHex()) != entry.value(QStringLiteral("projectSha256")).toString();
    }
    return record;
}

} // namespace songs
