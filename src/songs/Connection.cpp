#include "songs/Connection.h"

#include "platform/EcdsaSignature.h"
#include "platform/SongsSecretStore.h"

#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

namespace songs {

namespace {

constexpr auto kProduct = "FrankiesKaraokeStudio.Songs.Connection";

} // namespace

QByteArray writeConnectionFile(const Connection& connection, bool includePrivateKey)
{
    QJsonObject root{{QStringLiteral("format"), 1},
                     {QStringLiteral("product"), QLatin1String(kProduct)},
                     {QStringLiteral("endpoint"), connection.endpoint.toString(QUrl::FullyEncoded)},
                     {QStringLiteral("bucket"), connection.bucket},
                     {QStringLiteral("accessKeyId"), connection.accessKeyId},
                     {QStringLiteral("secretAccessKey"), connection.secretAccessKey},
                     {QStringLiteral("songSigningPublicKey"),
                      QString::fromLatin1(connection.signingPublicKey.toHex())}};
    if (includePrivateKey && !connection.signingPrivateKey.isEmpty())
        root.insert(QStringLiteral("songSigningPrivateKey"),
                    QString::fromLatin1(connection.signingPrivateKey.toHex()));
    return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

std::optional<Connection> readConnectionFile(const QByteArray& json, QString* error)
{
    const auto fail = [error](const QString& why) -> std::optional<Connection> {
        if (error)
            *error = why;
        return std::nullopt;
    };
    if (json.isEmpty() || json.size() > 64 * 1024)
        return fail(QStringLiteral("the song connection file has an invalid size"));
    QJsonParseError parse{};
    const QJsonDocument document = QJsonDocument::fromJson(json, &parse);
    if (parse.error != QJsonParseError::NoError || !document.isObject())
        return fail(QStringLiteral("the song connection file is damaged"));
    const QJsonObject root = document.object();
    if (root.value(QStringLiteral("format")).toInt() != 1
        || root.value(QStringLiteral("product")).toString() != QLatin1String(kProduct))
        return fail(QStringLiteral("this is not a Frankie's Karaoke Studio song connection file"));
    Connection connection;
    connection.endpoint = QUrl(root.value(QStringLiteral("endpoint")).toString(), QUrl::StrictMode);
    connection.bucket = root.value(QStringLiteral("bucket")).toString();
    connection.accessKeyId = root.value(QStringLiteral("accessKeyId")).toString();
    connection.secretAccessKey = root.value(QStringLiteral("secretAccessKey")).toString();
    connection.signingPublicKey = QByteArray::fromHex(
        root.value(QStringLiteral("songSigningPublicKey")).toString().toLatin1());
    connection.signingPrivateKey = QByteArray::fromHex(
        root.value(QStringLiteral("songSigningPrivateKey")).toString().toLatin1());
    if (!connection.endpoint.isValid() || connection.endpoint.host().isEmpty()
        || connection.bucket.isEmpty() || connection.accessKeyId.isEmpty()
        || connection.secretAccessKey.isEmpty() || connection.signingPublicKey.size() != 65
        || connection.signingPublicKey[0] != 0x04
        || (!connection.signingPrivateKey.isEmpty() && connection.signingPrivateKey.size() != 32))
        return fail(QStringLiteral("the song connection file is incomplete or invalid"));
    return connection;
}

bool saveConnectionFile(const QString& path, const Connection& connection,
                        bool includePrivateKey, QString* error)
{
    QSaveFile file(path);
    const QByteArray json = writeConnectionFile(connection, includePrivateKey);
    if (!file.open(QIODevice::WriteOnly) || file.write(json) != json.size() || !file.commit()) {
        if (error)
            *error = QStringLiteral("the song connection file could not be written");
        return false;
    }
    return true;
}

std::optional<Connection> loadConnectionFile(const QString& path, QString* error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = QStringLiteral("the song connection file could not be read");
        return std::nullopt;
    }
    return readConnectionFile(file.read(64 * 1024 + 1), error);
}

bool storeConnection(const Connection& connection, ISongsSecretStore& secrets, QString* error)
{
    Connection publicAndCredentials = connection;
    publicAndCredentials.signingPrivateKey.clear();
    if (!secrets.save(QStringLiteral("connection"),
                      writeConnectionFile(publicAndCredentials, false), error))
        return false;
    if (!connection.signingPrivateKey.isEmpty()
        && !secrets.save(QStringLiteral("signing-private-key"),
                         connection.signingPrivateKey, error))
        return false;
    return true;
}

std::optional<Connection> loadStoredConnection(ISongsSecretStore& secrets, QString* error)
{
    const QByteArray stored = secrets.load(QStringLiteral("connection"), error);
    if (stored.isEmpty()) {
        if (error && error->isEmpty())
            *error = QStringLiteral("no song connection is stored on this computer");
        return std::nullopt;
    }
    auto connection = readConnectionFile(stored, error);
    if (connection)
        connection->signingPrivateKey = secrets.load(QStringLiteral("signing-private-key"), error);
    return connection;
}

QByteArray createAndStoreSigningKey(ISongsSecretStore& secrets, QString* error)
{
    QByteArray privateKey;
    QByteArray publicKey;
    if (!ecdsa::generateP256KeyPair(&privateKey, &publicKey)) {
        if (error)
            *error = QStringLiteral("a song signing key could not be created on this computer");
        return {};
    }
    if (!secrets.save(QStringLiteral("signing-private-key"), privateKey, error))
        return {};
    privateKey.fill('\0');
    return publicKey;
}

} // namespace songs
