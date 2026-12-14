#include "songs/SongManifest.h"

#include "platform/EcdsaSignature.h"

#include "music/MusicalKey.h"

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>

namespace songs {

namespace {

constexpr auto kProduct = "FrankiesKaraokeStudio.Songs";
const QSet<QString> kNames{QStringLiteral("song.mp3"), QStringLiteral("song.cdg"),
                           QStringLiteral("song.fkslyrics")};
const QHash<QString, QString> kRoles{{QStringLiteral("song.mp3"), QStringLiteral("audio")},
                                     {QStringLiteral("song.cdg"), QStringLiteral("cdg")},
                                     {QStringLiteral("song.fkslyrics"), QStringLiteral("modernLyrics")}};

QString iso(const QDateTime& value)
{
    return value.toUTC().toString(Qt::ISODate);
}

QByteArray quoted(const QString& text)
{
    QByteArray encoded = QJsonDocument(QJsonArray{text}).toJson(QJsonDocument::Compact);
    return encoded.mid(1, encoded.size() - 2);
}

bool exactKeys(const QJsonObject& object, const QSet<QString>& required,
               const QSet<QString>& optional = {})
{
    const QStringList keys = object.keys();
    QSet<QString> present(keys.cbegin(), keys.cend());
    QSet<QString> allowed = required;
    allowed.unite(optional);
    QSet<QString> missing = required;
    missing.subtract(present);
    present.subtract(allowed);
    return missing.isEmpty() && present.isEmpty();
}

bool textAllowed(const QJsonValue& value, QString* out, int maximum, bool emptyAllowed = true)
{
    if (!value.isString())
        return false;
    *out = value.toString();
    return out->size() <= maximum && (emptyAllowed || !out->trimmed().isEmpty())
        && !out->contains(QChar::Null);
}

bool integer(const QJsonValue& value, qint64 minimum, qint64 maximum, qint64* out)
{
    if (!value.isDouble())
        return false;
    const qint64 n = value.toInteger(std::numeric_limits<qint64>::min());
    if (n < minimum || n > maximum || double(n) != value.toDouble())
        return false;
    *out = n;
    return true;
}

bool digest(const QJsonValue& value, QByteArray* out)
{
    static const QRegularExpression hex(QStringLiteral("^[0-9a-f]{64}$"));
    if (!value.isString() || !hex.match(value.toString()).hasMatch())
        return false;
    *out = QByteArray::fromHex(value.toString().toLatin1());
    return out->size() == 32;
}

bool utcTime(const QJsonValue& value, QDateTime* out)
{
    if (!value.isString() || !value.toString().endsWith(QLatin1Char('Z')))
        return false;
    *out = QDateTime::fromString(value.toString(), Qt::ISODate);
    return out->isValid() && out->timeSpec() == Qt::UTC;
}

std::optional<QJsonObject> rootObject(const QByteArray& json, qint64 maximum, QString* error)
{
    const auto fail = [error](const QString& why) -> std::optional<QJsonObject> {
        if (error)
            *error = why;
        return std::nullopt;
    };
    if (json.isEmpty() || json.size() > maximum)
        return fail(QStringLiteral("the song information has an invalid size"));
    QJsonParseError parse{};
    const QJsonDocument document = QJsonDocument::fromJson(json, &parse);
    if (parse.error != QJsonParseError::NoError || !document.isObject())
        return fail(QStringLiteral("the song information is damaged"));
    return document.object();
}

} // namespace

QByteArray sha256(const QByteArray& bytes)
{
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
}

bool validSongId(const QString& songId)
{
    // Song Maker assigns QUuid::Id128; legacy projects derive the same
    // 32-lowercase-hex shape from SHA-256.
    static const QRegularExpression pattern(QStringLiteral("^[0-9a-f]{32}$"));
    return pattern.match(songId).hasMatch();
}

QString revisionPrefix(const QString& songId, int revision)
{
    return QStringLiteral("fks-songs/songs/%1/r%2/").arg(songId).arg(revision);
}

QByteArray writeSongManifest(const SongManifest& song)
{
    QByteArray json = "{\"format\":1,\"songId\":" + quoted(song.songId)
        + ",\"revision\":" + QByteArray::number(song.revision)
        + ",\"title\":" + quoted(song.title)
        + ",\"artist\":" + quoted(song.artist)
        + ",\"originalKey\":" + quoted(song.originalKey)
        + ",\"durationMs\":" + QByteArray::number(song.durationMs)
        + ",\"lyricsMode\":" + quoted(song.lyricsMode)
        + ",\"pushed\":" + quoted(iso(song.pushed)) + ",\"files\":[";
    for (int i = 0; i < song.files.size(); ++i) {
        const FileEntry& file = song.files.at(i);
        if (i)
            json += ',';
        json += "{\"name\":" + quoted(file.name)
            + ",\"role\":" + quoted(file.role)
            + ",\"size\":" + QByteArray::number(file.size)
            + ",\"sha256\":" + quoted(QString::fromLatin1(file.sha256.toHex())) + '}';
    }
    return json + "]}\n";
}

QByteArray writeIndex(const Index& index)
{
    QByteArray json = "{\"format\":1,\"product\":" + quoted(QString::fromLatin1(kProduct))
        + ",\"generation\":" + QByteArray::number(index.generation)
        + ",\"updated\":" + quoted(iso(index.updated)) + ",\"songs\":[";
    for (int i = 0; i < index.songs.size(); ++i) {
        const IndexSong& song = index.songs.at(i);
        if (i)
            json += ',';
        json += "{\"songId\":" + quoted(song.songId)
            + ",\"revision\":" + QByteArray::number(song.revision)
            + ",\"title\":" + quoted(song.title)
            + ",\"artist\":" + quoted(song.artist)
            + ",\"originalKey\":" + quoted(song.originalKey)
            + ",\"songJsonSha256\":" + quoted(QString::fromLatin1(song.songJsonSha256.toHex()))
            + ",\"songJsonSize\":" + QByteArray::number(song.songJsonSize) + '}';
    }
    return json + "]}\n";
}

std::optional<SongManifest> readSongManifest(const QByteArray& json, QString* error)
{
    const auto object = rootObject(json, kMaximumSongJsonBytes, error);
    const auto fail = [error]() -> std::optional<SongManifest> {
        if (error)
            *error = QStringLiteral("the song description is invalid");
        return std::nullopt;
    };
    if (!object || !exactKeys(*object, {QStringLiteral("format"), QStringLiteral("songId"),
                                       QStringLiteral("revision"), QStringLiteral("title"),
                                       QStringLiteral("artist"), QStringLiteral("originalKey"),
                                       QStringLiteral("durationMs"), QStringLiteral("lyricsMode"),
                                       QStringLiteral("pushed"), QStringLiteral("files")})
        || object->value(QStringLiteral("format")).toInt() != 1)
        return fail();
    SongManifest result;
    qint64 revision = 0;
    if (!textAllowed(object->value(QStringLiteral("songId")), &result.songId, 128, false)
        || !validSongId(result.songId)
        || !integer(object->value(QStringLiteral("revision")), 1, std::numeric_limits<int>::max(), &revision)
        || !textAllowed(object->value(QStringLiteral("title")), &result.title, 300, false)
        || !textAllowed(object->value(QStringLiteral("artist")), &result.artist, 300)
        || !textAllowed(object->value(QStringLiteral("originalKey")), &result.originalKey, 3)
        || (!result.originalKey.isEmpty()
            && !music::MusicalKey::parse(result.originalKey.toStdString()))
        || !integer(object->value(QStringLiteral("durationMs")), 1, 2LL * 60 * 60 * 1000,
                    &result.durationMs)
        || !textAllowed(object->value(QStringLiteral("lyricsMode")), &result.lyricsMode, 16, false)
        || (result.lyricsMode != QLatin1String("modern") && result.lyricsMode != QLatin1String("cdg"))
        || !utcTime(object->value(QStringLiteral("pushed")), &result.pushed)
        || !object->value(QStringLiteral("files")).isArray())
        return fail();
    result.revision = int(revision);
    QSet<QString> seen;
    for (const QJsonValue& value : object->value(QStringLiteral("files")).toArray()) {
        if (!value.isObject())
            return fail();
        const QJsonObject file = value.toObject();
        if (!exactKeys(file, {QStringLiteral("name"), QStringLiteral("role"),
                              QStringLiteral("size"), QStringLiteral("sha256")}))
            return fail();
        FileEntry entry;
        if (!textAllowed(file.value(QStringLiteral("name")), &entry.name, 32, false)
            || !kNames.contains(entry.name) || seen.contains(entry.name)
            || !textAllowed(file.value(QStringLiteral("role")), &entry.role, 32, false)
            || entry.role != kRoles.value(entry.name)
            || !integer(file.value(QStringLiteral("size")), 1, kMaximumSongFileBytes, &entry.size)
            || !digest(file.value(QStringLiteral("sha256")), &entry.sha256))
            return fail();
        seen.insert(entry.name);
        result.files.append(entry);
    }
    const bool modern = result.lyricsMode == QLatin1String("modern");
    if (!seen.contains(QStringLiteral("song.mp3")) || !seen.contains(QStringLiteral("song.cdg"))
        || modern != seen.contains(QStringLiteral("song.fkslyrics"))
        || result.files.size() != (modern ? 3 : 2))
        return fail();
    return result;
}

std::optional<Index> readIndex(const QByteArray& json, QString* error)
{
    const auto object = rootObject(json, kMaximumIndexBytes, error);
    const auto fail = [error]() -> std::optional<Index> {
        if (error)
            *error = QStringLiteral("the song index is invalid");
        return std::nullopt;
    };
    if (!object || !exactKeys(*object, {QStringLiteral("format"), QStringLiteral("product"),
                                       QStringLiteral("generation"), QStringLiteral("updated"),
                                       QStringLiteral("songs")})
        || object->value(QStringLiteral("format")).toInt() != 1
        || object->value(QStringLiteral("product")).toString() != QLatin1String(kProduct)
        || !object->value(QStringLiteral("songs")).isArray())
        return fail();
    Index result;
    qint64 generation = 0;
    if (!integer(object->value(QStringLiteral("generation")), 0,
                 std::numeric_limits<qint64>::max(), &generation)
        || !utcTime(object->value(QStringLiteral("updated")), &result.updated))
        return fail();
    result.generation = quint64(generation);
    QSet<QString> ids;
    for (const QJsonValue& value : object->value(QStringLiteral("songs")).toArray()) {
        if (!value.isObject())
            return fail();
        const QJsonObject song = value.toObject();
        if (!exactKeys(song, {QStringLiteral("songId"), QStringLiteral("revision"),
                              QStringLiteral("title"), QStringLiteral("artist"),
                              QStringLiteral("originalKey"), QStringLiteral("songJsonSha256"),
                              QStringLiteral("songJsonSize")}))
            return fail();
        IndexSong entry;
        qint64 revision = 0;
        if (!textAllowed(song.value(QStringLiteral("songId")), &entry.songId, 128, false)
            || !validSongId(entry.songId) || ids.contains(entry.songId)
            || !integer(song.value(QStringLiteral("revision")), 1,
                        std::numeric_limits<int>::max(), &revision)
            || !textAllowed(song.value(QStringLiteral("title")), &entry.title, 300, false)
            || !textAllowed(song.value(QStringLiteral("artist")), &entry.artist, 300)
            || !textAllowed(song.value(QStringLiteral("originalKey")), &entry.originalKey, 3)
            || (!entry.originalKey.isEmpty()
                && !music::MusicalKey::parse(entry.originalKey.toStdString()))
            || !digest(song.value(QStringLiteral("songJsonSha256")), &entry.songJsonSha256)
            || !integer(song.value(QStringLiteral("songJsonSize")), 1, kMaximumSongJsonBytes,
                        &entry.songJsonSize))
            return fail();
        entry.revision = int(revision);
        ids.insert(entry.songId);
        result.songs.append(entry);
    }
    if (result.songs.size() > 10000)
        return fail();
    return result;
}

QByteArray writeSignedIndex(const QByteArray& indexBytes, const QByteArray& signature)
{
    const QJsonObject envelope{{QStringLiteral("format"), 1},
                               {QStringLiteral("product"), QStringLiteral("FrankiesKaraokeStudio.Songs.SignedIndex")},
                               {QStringLiteral("index"), QString::fromLatin1(indexBytes.toBase64())},
                               {QStringLiteral("signature"), QString::fromLatin1(signature.toBase64())}};
    return QJsonDocument(envelope).toJson(QJsonDocument::Compact) + '\n';
}

std::optional<QByteArray> openSignedIndex(const QByteArray& envelope, const QByteArray& publicKey,
                                          QString* error)
{
    const auto fail = [error](const QString& why) -> std::optional<QByteArray> {
        if (error)
            *error = why;
        return std::nullopt;
    };
    if (envelope.size() > kMaximumSignedIndexBytes)
        return fail(QStringLiteral("the song index is too large"));
    QJsonParseError parse{};
    const QJsonObject root = QJsonDocument::fromJson(envelope, &parse).object();
    if (parse.error != QJsonParseError::NoError || root.value(QStringLiteral("format")).toInt() != 1
        || root.value(QStringLiteral("product")).toString()
            != QLatin1String("FrankiesKaraokeStudio.Songs.SignedIndex"))
        return fail(QStringLiteral("the song index is not in a known format"));
    const auto decode = [](const QJsonValue& value, QByteArray* out) {
        if (!value.isString())
            return false;
        const auto result = QByteArray::fromBase64Encoding(value.toString().toLatin1(),
                                                           QByteArray::AbortOnBase64DecodingErrors);
        if (!result)
            return false;
        *out = *result;
        return true;
    };
    QByteArray indexBytes;
    QByteArray signature;
    if (!decode(root.value(QStringLiteral("index")), &indexBytes)
        || !decode(root.value(QStringLiteral("signature")), &signature) || indexBytes.isEmpty()
        || indexBytes.size() > kMaximumIndexBytes || signature.isEmpty() || signature.size() > 512)
        return fail(QStringLiteral("the song index is damaged"));
    // Exactly as written by writeSignedIndex: no other fields, no repeated
    // ones (the JSON reader would keep only one of them), no other spacing.
    if (writeSignedIndex(indexBytes, signature) != envelope)
        return fail(QStringLiteral("the song index is not in a known format"));
    if (!ecdsa::verifyP256Sha256(publicKey, indexBytes, signature))
        return fail(QStringLiteral("the song index is not signed with the configured song signing key"));
    return indexBytes;
}

} // namespace songs
