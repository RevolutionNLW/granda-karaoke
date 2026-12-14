#include "SongSharing.h"

#include "BackgroundWork.h"
#include "LibraryController.h"
#include "SongSettings.h"
#include "library/Catalogue.h"
#include "platform/SongsSecretStore.h"
#include "songs/S3Client.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QLoggingCategory>
#include <QMutex>
#include <QPointer>
#include <QRegularExpression>

#include <array>

Q_LOGGING_CATEGORY(lcSongSharing, "fks.songsharing")

namespace {

// The result of a background job, handed to the GUI thread. Through the
// application object, which outlives every job: whether the one that asked
// is still there is checked there (its QPointer), never on the job's thread.
template <typename Function>
void onGuiThread(Function function)
{
    QMetaObject::invokeMethod(QCoreApplication::instance(), std::move(function), Qt::QueuedConnection);
}

// What is still to be done on this computer for songs already installed:
// Key/Tempo and play history to carry to updated songs, and the folder to
// show in the library. Kept on disk as each song is installed, done on the
// GUI thread when the download ends, or at the next start if the program
// closed first: <dataFolder>/song-sharing/pending.json.
using Carried = std::array<QString, 4>;  // old identity, new identity, MP3, CD+G
struct Pending {
    QList<Carried> carry;
    bool showInLibrary = false;
};

QMutex& pendingLock()
{
    static QMutex lock;
    return lock;
}

QString pendingPath(const QString& dataFolder)
{
    return QDir(dataFolder).filePath(QStringLiteral("song-sharing/pending.json"));
}

// None when the file is there but cannot be read or is damaged: it is then
// left as it is (never emptied), and said.
std::optional<Pending> readPending(const QString& dataFolder, QString* why = nullptr)
{
    const auto fail = [why](const QString& reason) -> std::optional<Pending> {
        if (why)
            *why = reason;
        return std::nullopt;
    };
    Pending pending;
    QFile file(pendingPath(dataFolder));
    if (!file.exists())
        return pending;
    if (!file.open(QIODevice::ReadOnly))
        return fail(QStringLiteral("it could not be opened: ") + file.errorString());
    QJsonParseError parse{};
    const QJsonDocument document = QJsonDocument::fromJson(file.read(4 * 1024 * 1024 + 1), &parse);
    if (parse.error != QJsonParseError::NoError || !document.isObject())
        return fail(QStringLiteral("it is not readable JSON: ") + parse.errorString());
    const QJsonObject root = document.object();
    if (root.value(QStringLiteral("format")).toInt() != 1 || !root.value(QStringLiteral("showInLibrary")).isBool()
        || !root.value(QStringLiteral("carry")).isArray())
        return fail(QStringLiteral("it is not in the known format"));
    pending.showInLibrary = root.value(QStringLiteral("showInLibrary")).toBool();
    for (const QJsonValue& value : root.value(QStringLiteral("carry")).toArray()) {
        const QJsonArray item = value.toArray();
        if (item.size() != 4)
            return fail(QStringLiteral("an item does not have four parts"));
        Carried carried;
        for (int i = 0; i < 4; ++i) {
            if (!item.at(i).isString() || item.at(i).toString().isEmpty())
                return fail(QStringLiteral("an item has an empty or wrong part"));
            carried[std::size_t(i)] = item.at(i).toString();
        }
        pending.carry.append(carried);
    }
    return pending;
}

bool writePending(const QString& dataFolder, const Pending& pending)
{
    const QString path = pendingPath(dataFolder);
    if (pending.carry.isEmpty() && !pending.showInLibrary)
        return !QFile::exists(path) || QFile::remove(path);
    QJsonArray carry;
    for (const Carried& item : pending.carry)
        carry.append(QJsonArray{item[0], item[1], item[2], item[3]});
    const QJsonObject root{{QStringLiteral("format"), 1},
                           {QStringLiteral("showInLibrary"), pending.showInLibrary},
                           {QStringLiteral("carry"), carry}};
    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
        return false;
    QSaveFile file(path);
    const QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}

} // namespace

SongSharing::SongSharing(Setup setup, QObject* parent)
    : QObject(parent)
    , m_setup(std::move(setup))
{
    if (m_setup.receivedFolder.isEmpty())
        m_setup.receivedFolder = songs::defaultDownloadedSongsFolder();
    reload();
}

SongSharing::~SongSharing() = default;

void SongSharing::reload()
{
    m_connection.reset();
    if (!m_setup.secrets)
        return;
    QString why;
    m_connection = songs::loadStoredConnection(*m_setup.secrets, &why);
    if (m_connection && m_connection->signingPrivateKey.size() != 32)
        m_connection->signingPrivateKey.clear();
}

bool SongSharing::canSend() const
{
    return m_connection && m_connection->signingPrivateKey.size() == 32;
}

QString SongSharing::bucket() const
{
    return m_connection ? m_connection->bucket : QString();
}

QString SongSharing::accountId() const
{
    if (!m_connection)
        return {};
    const QString host = m_connection->endpoint.host();
    const QString suffix = QStringLiteral(".r2.cloudflarestorage.com");
    return host.endsWith(suffix) ? host.left(host.size() - suffix.size())
                                 : m_connection->endpoint.toString();
}

bool SongSharing::connectWithFile(const QString& path, QString* error)
{
    if (!m_setup.secrets)
        return false;
    QString why;
    auto connection = songs::loadConnectionFile(path, &why);
    if (!connection) {
        if (error)
            *error = QStringLiteral("That is not a song connection file (%1).").arg(why);
        return false;
    }
    if (!connection->signingPrivateKey.isEmpty()) {
        // A file with the private key belongs on the sending computer only.
        if (error)
            *error = QStringLiteral("That file is for the computer that sends songs, not this one.");
        return false;
    }
    m_setup.secrets->remove(QStringLiteral("signing-private-key"), nullptr);
    if (!songs::storeConnection(*connection, *m_setup.secrets, &why)) {
        if (error)
            *error = QStringLiteral("The connection could not be kept safely on this computer (%1).").arg(why);
        return false;
    }
    qCInfo(lcSongSharing) << "Song Sharing connected to receive songs";
    reload();
    emit connectionChanged();
    return isConnected();
}

bool SongSharing::disconnect(QString* error)
{
    if (!m_setup.secrets)
        return false;
    QString why;
    if (!m_setup.secrets->remove(QStringLiteral("connection"), &why)) {
        if (error)
            *error = QStringLiteral("The connection could not be removed (%1).").arg(why);
        return false;
    }
    qCInfo(lcSongSharing) << "Song Sharing disconnected";
    reload();
    emit connectionChanged();
    return true;
}

bool SongSharing::hasSigningKey() const
{
    if (!m_setup.secrets)
        return false;
    QString why;
    return m_setup.secrets->load(QStringLiteral("signing-private-key"), &why).size() == 32
        && m_setup.secrets->load(QStringLiteral("signing-public-key"), &why).size() == 65;
}

bool SongSharing::setUpSending(const QString& accountIdText, const QString& bucket, const QString& keyId,
                               const QString& secret, QString* error)
{
    const auto fail = [error](const QString& why) {
        if (error)
            *error = why;
        return false;
    };
    if (!m_setup.secrets)
        return fail(QStringLiteral("Secure storage is not available."));
    const QString account = accountIdText.trimmed();
    songs::Connection connection;
    static const QRegularExpression r2Account(QStringLiteral("^[0-9a-fA-F]{32}$"));
    if (r2Account.match(account).hasMatch()) {
        connection.endpoint = QUrl(QStringLiteral("https://%1.r2.cloudflarestorage.com").arg(account.toLower()));
    } else if (m_setup.allowLocalHttp && account.startsWith(QLatin1String("http://127.0.0.1:"))) {
        connection.endpoint = QUrl(account);
    } else {
        return fail(QStringLiteral("The account ID is the 32 letters and digits shown in Cloudflare."));
    }
    connection.bucket = bucket.trimmed();
    connection.accessKeyId = keyId.trimmed();
    // An empty secret keeps the one already kept (it is never shown again).
    connection.secretAccessKey = secret.isEmpty() && m_connection ? m_connection->secretAccessKey : secret.trimmed();
    if (connection.bucket.isEmpty() || connection.accessKeyId.isEmpty() || connection.secretAccessKey.isEmpty())
        return fail(QStringLiteral("Fill in the bucket name, the access key ID and the secret access key."));

    QString why;
    QByteArray publicKey = m_setup.secrets->load(QStringLiteral("signing-public-key"), &why);
    if (!hasSigningKey()) {
        publicKey = songs::createAndStoreSigningKey(*m_setup.secrets, &why);
        if (publicKey.size() != 65
            || !m_setup.secrets->save(QStringLiteral("signing-public-key"), publicKey, &why))
            return fail(QStringLiteral("A signing key could not be made on this computer (%1).").arg(why));
        qCInfo(lcSongSharing) << "Song Sharing signing key created";
    }
    connection.signingPublicKey = publicKey;
    if (!songs::readConnectionFile(songs::writeConnectionFile(connection), &why))
        return fail(QStringLiteral("Those details are not complete (%1).").arg(why));
    if (!songs::storeConnection(connection, *m_setup.secrets, &why))
        return fail(QStringLiteral("The details could not be kept safely (%1).").arg(why));
    reload();
    emit connectionChanged();
    return canSend();
}

bool SongSharing::makeReceivingConnectionFile(const QString& path, const QString& readKeyId,
                                              const QString& readSecret, QString* error)
{
    if (!m_connection) {
        if (error)
            *error = QStringLiteral("Set up sending first.");
        return false;
    }
    if (readKeyId.trimmed().isEmpty() || readSecret.trimmed().isEmpty()) {
        if (error)
            *error = QStringLiteral("Fill in the read-only key ID and secret.");
        return false;
    }
    if (readKeyId.trimmed() == m_connection->accessKeyId) {
        if (error)
            *error = QStringLiteral("That is the key that can change songs. Make a separate read-only key for the laptop.");
        return false;
    }
    songs::Connection reading = *m_connection;
    reading.accessKeyId = readKeyId.trimmed();
    reading.secretAccessKey = readSecret.trimmed();
    reading.signingPrivateKey.clear();
    return songs::saveConnectionFile(path, reading, false, error);
}

songs::PushedRecord SongSharing::pushedRecord(const QString& projectPath) const
{
    return songs::pushedRecord(m_setup.dataFolder, projectPath);
}

songs::DeliveryConfig SongSharing::deliveryConfig() const
{
    songs::DeliveryConfig config;
    if (m_connection)
        config.connection = *m_connection;
    config.dataFolder = m_setup.dataFolder;
    config.libraryFolder = m_setup.receivedFolder;
    if (m_setup.library)
        config.existingLibraryRoots = m_setup.library->libraryRoots();
    config.allowLocalHttp = m_setup.allowLocalHttp;
    return config;
}

bool SongSharing::start(const QString& name, std::function<void()> job)
{
    if (m_busy || !m_connection)
        return false;
    m_busy = true;
    background::run(name, std::move(job));
    return true;
}

void SongSharing::testConnection(std::function<void(bool ok, const QString& message)> done)
{
    const songs::DeliveryConfig config = deliveryConfig();
    const QPointer<SongSharing> self(this);
    const bool started = start(QStringLiteral("SongSharingTest"), [self, config, done] {
        songs::S3Client client(songs::S3Config{config.connection.endpoint, config.connection.bucket,
                                               {config.connection.accessKeyId, config.connection.secretAccessKey},
                                               config.timeoutMs, config.allowLocalHttp, {}});
        const songs::S3Result reply = client.get(QStringLiteral("fks-songs/index.signed.json"),
                                                 songs::kMaximumSignedIndexBytes);
        const bool ok = reply.successful() || reply.notFound();
        const QString message = ok
            ? (reply.notFound() ? QStringLiteral("Connected. No songs have been sent yet.")
                                : QStringLiteral("Connected."))
            : QStringLiteral("Not connected: %1.").arg(reply.error);
        onGuiThread([self, ok, message, done] {
            if (!self)
                return;
            self->m_busy = false;
            done(ok, message);
        });
    });
    if (!started) {
        onGuiThread([done, busy = m_busy] {
            done(false, busy ? QStringLiteral("Please wait: Song Sharing is busy.")
                             : QStringLiteral("Song Sharing is not set up yet."));
        });
    }
}

void SongSharing::push(const QString& projectPath, std::function<void(const songs::PushResult&)> done)
{
    if (!canSend()) {
        onGuiThread([done] {
            songs::PushResult result;
            result.message = QStringLiteral("sending songs is not set up yet (Settings > Song Sharing)");
            done(result);
        });
        return;
    }
    const songs::DeliveryConfig config = deliveryConfig();
    const QPointer<SongSharing> self(this);
    const bool started = start(QStringLiteral("SongSharingPush"), [self, config, projectPath, done] {
        const songs::PushResult result = songs::SongDelivery(config).pushProject(projectPath);
        qCInfo(lcSongSharing).noquote() << "Push" << result.songId << "confirmed:" << result.confirmed
                                        << "revision:" << result.revision << result.message;
        onGuiThread([self, result, done] {
            if (!self)
                return;
            self->m_busy = false;
            self->m_sending = false;
            done(result);
        });
    });
    m_sending = m_sending || started;
    if (!started) {
        onGuiThread([done] {
            songs::PushResult result;
            result.message = QStringLiteral("another song is being sent; try again in a moment");
            done(result);
        });
    }
}

void SongSharing::check(std::function<void(const songs::CheckResult&)> done)
{
    const songs::DeliveryConfig config = deliveryConfig();
    const QPointer<SongSharing> self(this);
    const bool started = start(QStringLiteral("SongSharingCheck"), [self, config, done] {
        const songs::CheckResult result = songs::SongDelivery(config).check();
        onGuiThread([self, result, done] {
            if (!self)
                return;
            self->m_busy = false;
            done(result);
        });
    });
    if (!started) {
        onGuiThread([done, busy = m_busy] {
            songs::CheckResult result;
            result.message = busy ? QStringLiteral("please wait a moment and try again")
                                  : QStringLiteral("this computer is not connected for songs");
            done(result);
        });
    }
}

void SongSharing::download(QList<Download> list,
                           std::function<void(int index, const songs::InstallResult& result)> each,
                           std::function<void(const QStringList& notes)> done)
{
    songs::DeliveryConfig config = deliveryConfig();
    // Key/Tempo and play history move to an updated song's new content on
    // the GUI thread, by the program's own stores: asked for here, on disk,
    // before the song is recorded as installed.
    const QString dataFolder = m_setup.dataFolder;
    config.carryOverIdentity = [dataFolder](const QString& oldIdentity, const QString& newIdentity,
                                            const QString& mp3, const QString& cdg, QString* error) {
        const QMutexLocker locker(&pendingLock());
        std::optional<Pending> pending = readPending(dataFolder);
        if (pending) {
            pending->carry.append(Carried{oldIdentity, newIdentity, mp3, cdg});
            if (writePending(dataFolder, *pending))
                return true;
        }
        if (error)
            *error = QStringLiteral("it could not be noted on this computer");
        return false;
    };
    const QPointer<SongSharing> self(this);
    const bool started = start(QStringLiteral("SongSharingDownload"),
                               [self, config, dataFolder, list, each, done] {
        int installed = 0;
        for (int i = 0; i < list.size(); ++i) {
            const songs::InstallResult result =
                songs::SongDelivery(config).downloadAndInstall(list.at(i).songId, list.at(i).replaceChangedHere);
            qCInfo(lcSongSharing).noquote() << "Receive" << result.songId << "revision" << result.revision
                                            << "installed:" << result.installed << result.message;
            if (result.installed && installed++ == 0) {
                const QMutexLocker locker(&pendingLock());
                std::optional<Pending> pending = readPending(dataFolder);
                if (pending)
                    pending->showInLibrary = true;
                if (!pending || !writePending(dataFolder, *pending))
                    qCWarning(lcSongSharing) << "Could not note that received songs are to be shown";
            }
            onGuiThread([self, i, result, each] {
                if (self)
                    each(i, result);
            });
        }
        onGuiThread([self, installed, done] {
            if (!self)
                return;
            self->m_busy = false;
            const QStringList notes = self->finishPending();
            if (installed > 0)
                emit self->songsReceived(installed);
            done(notes);
        });
    });
    if (!started) {
        const QString why = m_busy ? QStringLiteral("please wait a moment and try again")
                                   : QStringLiteral("this computer is not connected for songs");
        onGuiThread([list, each, done, why] {
            for (int i = 0; i < list.size(); ++i) {
                songs::InstallResult result;
                result.songId = list.at(i).songId;
                result.message = why;
                each(i, result);
            }
            done({});
        });
    }
}

QStringList SongSharing::finishPending()
{
    const QMutexLocker locker(&pendingLock());
    QString damage;
    const std::optional<Pending> read = readPending(m_setup.dataFolder, &damage);
    if (!read) {
        qCWarning(lcSongSharing).noquote() << "Song Sharing's list of unfinished work is damaged (" + damage
                                                  + "); it is kept as it is:" << pendingPath(m_setup.dataFolder);
        return {QStringLiteral("Song Sharing's list of unfinished work could not be read, so the Key/Tempo "
                               "and history of updated songs may not have moved to them.")};
    }
    Pending pending = *read;
    QStringList notes;
    QList<Carried> left;
    for (const Carried& item : std::as_const(pending.carry)) {
        const auto& [oldIdentity, newIdentity, mp3, cdg] = item;
        bool done = true;
        if (m_setup.songSettings && m_setup.songSettings->hasSettingsFor(oldIdentity)
            && !m_setup.songSettings->hasSettingsFor(newIdentity)) {
            const SongSettings settings = m_setup.songSettings->settingsFor(oldIdentity);
            if (!m_setup.songSettings->store(newIdentity, settings, SongPair{mp3, cdg})) {
                notes << QStringLiteral("The Key/Tempo of %1 could not be kept for its new version.")
                             .arg(QFileInfo(mp3).completeBaseName());
                done = false;
            }
        }
        if (m_setup.library) {
            QString why;
            if (!m_setup.library->carryPlayHistory(oldIdentity, newIdentity, mp3, cdg, &why)) {
                qCWarning(lcSongSharing).noquote() << "Play history could not be carried:" << why;
                notes << QStringLiteral("The play history of %1 could not be kept for its new version.")
                             .arg(QFileInfo(mp3).completeBaseName());
                done = false;
            }
        }
        if (!done)
            left.append(item);  // tried again next time
    }
    pending.carry = left;
    if (pending.showInLibrary && m_setup.library) {
        // The received-songs folder joins the library the first time; after
        // that it is checked again so new and updated songs show at once.
        const QString wanted = Catalogue::canonicalPath(m_setup.receivedFolder);
        qint64 rootId = 0;
        for (const CatalogueRoot& folder : m_setup.library->musicFolders()) {
            if (Catalogue::canonicalPath(folder.path) == wanted)
                rootId = folder.id;
        }
        QString why;
        if (rootId != 0) {
            m_setup.library->rescanFolder(rootId);
            pending.showInLibrary = false;
        } else if (m_setup.library->addMusicFolder(m_setup.receivedFolder, &why)) {
            pending.showInLibrary = false;
        } else {
            qCWarning(lcSongSharing).noquote() << "The received-songs folder could not join the library:" << why;
            notes << QStringLiteral("The received songs could not be added to the library (%1).").arg(why);
        }
    } else if (!m_setup.library) {
        pending.showInLibrary = false;
    }
    if (!writePending(m_setup.dataFolder, pending))
        qCWarning(lcSongSharing) << "Song Sharing could not note what is left to do";
    return notes;
}

void SongSharing::resumeUnfinished()
{
    if (m_busy)
        return;
    for (const QString& note : finishPending())
        qCWarning(lcSongSharing).noquote() << note;
}
