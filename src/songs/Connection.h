#pragma once

#include <QByteArray>
#include <QString>
#include <QUrl>

#include <optional>

class ISongsSecretStore;

namespace songs {

struct Connection {
    QUrl endpoint;
    QString bucket;
    QString accessKeyId;
    QString secretAccessKey;
    QByteArray signingPublicKey;
    // Present only in a test/development file. Production keeps this in the
    // platform secret store under a separate name.
    QByteArray signingPrivateKey;
};

QByteArray writeConnectionFile(const Connection& connection, bool includePrivateKey = false);
std::optional<Connection> readConnectionFile(const QByteArray& json, QString* error = nullptr);
bool saveConnectionFile(const QString& path, const Connection& connection,
                        bool includePrivateKey, QString* error = nullptr);
std::optional<Connection> loadConnectionFile(const QString& path, QString* error = nullptr);

// Production import/load. The whole connection is protected because it
// contains the S3 secret. A publisher's private signing key is a separate
// Keychain/DPAPI item and is never included in an exported read-only file.
bool storeConnection(const Connection& connection, ISongsSecretStore& secrets,
                     QString* error = nullptr);
std::optional<Connection> loadStoredConnection(ISongsSecretStore& secrets,
                                                QString* error = nullptr);
// macOS owner setup: creates a key using Security.framework and immediately
// saves the private value in secure storage. Returns its public point.
QByteArray createAndStoreSigningKey(ISongsSecretStore& secrets, QString* error = nullptr);

} // namespace songs
