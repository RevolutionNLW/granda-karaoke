#include "update/Updater.h"

#include "BackgroundWork.h"
#include "platform/UpdateInstall.h"
#include "update/UpdateKeys.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>

namespace {

Q_LOGGING_CATEGORY(lcUpdate, "fks.update")

const char* const kFeedBase = "https://github.com/" FKS_UPDATE_REPOSITORY "/releases/latest/download/";

// Reads a whole small reply, refusing anything bigger than `limit`.
QByteArray readSmall(QNetworkReply* reply, qint64 limit, bool* tooBig)
{
    const QByteArray bytes = reply->read(limit + 1);
    *tooBig = bytes.size() > limit;
    return bytes;
}

QString plain(QNetworkReply* reply)
{
    switch (reply->error()) {
    case QNetworkReply::HostNotFoundError:
    case QNetworkReply::ConnectionRefusedError:
    case QNetworkReply::TemporaryNetworkFailureError:
    case QNetworkReply::NetworkSessionFailedError:
    case QNetworkReply::UnknownNetworkError:
        return QStringLiteral("the computer does not seem to be connected to the internet");
    case QNetworkReply::RemoteHostClosedError:
        return QStringLiteral("the download was interrupted");
    case QNetworkReply::OperationCanceledError:
    case QNetworkReply::TimeoutError:
        return QStringLiteral("the connection stopped answering");
    case QNetworkReply::ContentNotFoundError:
        return QStringLiteral("no update information was found");
    case QNetworkReply::SslHandshakeFailedError:
        return QStringLiteral("the connection could not be trusted");
    default:
        return QStringLiteral("the update could not be fetched (%1)").arg(reply->errorString());
    }
}

} // namespace

Updater::Config Updater::releaseConfig(const QString& dataFolder, const QString& currentVersion)
{
    Config config;
    config.manifestUrl = QUrl(QString::fromLatin1(kFeedBase) + QStringLiteral("fks-update.json"));
    config.signatureUrl = QUrl(QString::fromLatin1(kFeedBase) + QStringLiteral("fks-update.json.sig"));
    config.trustedKeys = update::releaseKeys();
    config.rules.platform = update::platformKey();
    config.rules.current = update::Version::parse(currentVersion).value_or(update::Version{});
    config.rules.allowedHosts = update::githubReleaseHosts();
    config.updatesFolder = dataFolder.isEmpty() ? QString() : QDir(dataFolder).filePath(QStringLiteral("updates"));
    config.canInstallHere = &updateinstall::canInstallHere;
    config.prepare = &updateinstall::prepare;
    config.start = &updateinstall::start;
    return config;
}

Updater::Updater(Config config, QObject* parent)
    : QObject(parent)
    , m_config(std::move(config))
    , m_network(new QNetworkAccessManager(this))
{
    m_network->setRedirectPolicy(QNetworkRequest::UserVerifiedRedirectPolicy);
    if (m_config.trustedKeys.isEmpty() || m_config.rules.platform.isEmpty() || m_config.updatesFolder.isEmpty()
        || !m_config.canInstallHere || !m_config.prepare || !m_config.start)
        m_state = State::NotConfigured;
}

Updater::~Updater()
{
    if (m_reply)
        m_reply->abort();
    if (m_file) {
        m_file->close();
        m_file->remove();
        delete m_file;
    }
    delete m_hash;
}

void Updater::setState(State state, const QString& message)
{
    m_state = state;
    m_message = message;
    emit stateChanged();
}

void Updater::fail(const QString& message)
{
    qCWarning(lcUpdate).noquote() << "Update:" << message;
    setState(State::Failed, message);
}

QNetworkReply* Updater::get(const QUrl& url)
{
    QNetworkRequest request(url);
    request.setTransferTimeout(m_config.timeoutMs);
    request.setHeader(QNetworkRequest::UserAgentHeader,
                      QStringLiteral("FrankiesKaraokeStudio/%1").arg(m_config.rules.current.toString()));
    QNetworkReply* reply = m_network->get(request);
    // Every hop must stay on our release hosts (over HTTPS).
    connect(reply, &QNetworkReply::redirected, reply, [this, reply](const QUrl& target) {
        if (update::urlAllowed(target, m_config.rules.allowedHosts, m_config.rules.allowLocalHttp)) {
            emit reply->redirectAllowed();
        } else {
            qCWarning(lcUpdate).noquote() << "Update: refused a redirect to" << target.host();
            reply->setProperty("refusedRedirect", true);
            reply->abort();
        }
    });
    return reply;
}

void Updater::check()
{
    if (m_state == State::NotConfigured || m_state == State::Checking || m_state == State::Downloading
        || m_state == State::Preparing)
        return;
    setState(State::Checking);
    m_available.reset();
    if (!update::urlAllowed(m_config.manifestUrl, m_config.rules.allowedHosts, m_config.rules.allowLocalHttp)) {
        fail(QStringLiteral("the update information would come from an unknown place"));
        return;
    }
    QNetworkReply* manifest = get(m_config.manifestUrl);
    connect(manifest, &QNetworkReply::finished, this, [this, manifest] {
        manifest->deleteLater();
        if (manifest->property("refusedRedirect").toBool()) {
            fail(QStringLiteral("the update information was sent from an unknown place"));
            return;
        }
        if (manifest->error() != QNetworkReply::NoError) {
            fail(plain(manifest));
            return;
        }
        bool tooBig = false;
        const QByteArray manifestBytes = readSmall(manifest, update::kMaximumManifestBytes, &tooBig);
        if (tooBig) {
            fail(QStringLiteral("the update information is too large"));
            return;
        }
        QNetworkReply* signature = get(m_config.signatureUrl);
        connect(signature, &QNetworkReply::finished, this, [this, signature, manifestBytes] {
            signature->deleteLater();
            if (signature->property("refusedRedirect").toBool()) {
                fail(QStringLiteral("the update signature was sent from an unknown place"));
                return;
            }
            if (signature->error() != QNetworkReply::NoError) {
                fail(plain(signature));
                return;
            }
            bool tooBig = false;
            const QByteArray signatureBytes = readSmall(signature, update::kMaximumSignatureBytes, &tooBig);
            QString error;
            bool upToDate = false;
            const std::optional<update::Manifest> found = tooBig
                ? std::nullopt
                : update::verifyAndRead(manifestBytes, signatureBytes, m_config.trustedKeys, m_config.rules,
                                        &error, &upToDate);
            if (upToDate) {
                qCInfo(lcUpdate).noquote() << "Update: up to date at" << m_config.rules.current.toString();
                setState(State::UpToDate);
                return;
            }
            if (!found) {
                fail(tooBig ? QStringLiteral("the update information is not signed by Frankie's Karaoke Studio")
                            : error);
                return;
            }
            m_available = found;
            if (m_config.rules.newestSeen < found->version) {
                m_config.rules.newestSeen = found->version;
                if (m_config.rememberNewest)
                    m_config.rememberNewest(found->version);
            }
            qCInfo(lcUpdate).noquote() << "Update: version" << found->version.toString() << "is available";
            setState(State::Available);
        });
    });
}

void Updater::download()
{
    if (m_state != State::Available && !(m_state == State::Failed && m_available))
        return;
    QString why;
    if (!m_config.canInstallHere(&why)) {
        fail(why);
        return;
    }
    const update::Download& download = m_available->download;
    if (!QDir().mkpath(m_config.updatesFolder)) {
        fail(QStringLiteral("there is nowhere to keep the update"));
        return;
    }
    QString name = QFileInfo(download.url.path()).fileName();
    name.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9._-]")), QStringLiteral("_"));
    if (name.isEmpty() || name.startsWith(QLatin1Char('.')))
        name = QStringLiteral("update.bin");
    m_downloaded = QDir(m_config.updatesFolder).filePath(name);
    QFile::remove(m_downloaded);
    m_file = new QFile(m_downloaded + QStringLiteral(".partial"));
    if (!m_file->open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        delete m_file;
        m_file = nullptr;
        fail(QStringLiteral("the update could not be saved on this computer"));
        return;
    }
    m_hash = new QCryptographicHash(QCryptographicHash::Sha256);
    m_received = 0;
    m_progress = 0;
    setState(State::Downloading);
    m_reply = get(download.url);
    connect(m_reply, &QNetworkReply::readyRead, this, [this] {
        if (!m_reply || !m_file)
            return;
        const QByteArray chunk = m_reply->readAll();
        m_received += chunk.size();
        if (m_received > m_available->download.size) {
            m_reply->setProperty("tooBig", true);
            m_reply->abort();
            return;
        }
        if (m_file->write(chunk) != chunk.size()) {
            m_reply->setProperty("writeFailed", true);
            m_reply->abort();
            return;
        }
        m_hash->addData(chunk);
        const int progress = int(m_received * 100 / m_available->download.size);
        if (progress != m_progress) {
            m_progress = progress;
            emit stateChanged();
        }
    });
    connect(m_reply, &QNetworkReply::finished, this, &Updater::finishDownload);
}

void Updater::finishDownload()
{
    QNetworkReply* reply = m_reply;
    if (!reply)
        return;
    reply->deleteLater();
    if (reply->bytesAvailable() > 0 && !reply->property("tooBig").toBool())
        emit reply->readyRead();
    const QByteArray digest = m_hash->result();
    m_file->close();
    const QString partial = m_file->fileName();
    delete m_file;
    m_file = nullptr;
    delete m_hash;
    m_hash = nullptr;
    const auto discard = [this, &partial](const QString& why) {
        QFile::remove(partial);
        fail(why);
    };
    if (reply->property("refusedRedirect").toBool())
        return discard(QStringLiteral("the update was sent from an unknown place"));
    if (reply->property("tooBig").toBool())
        return discard(QStringLiteral("the update is larger than it should be"));
    if (reply->property("writeFailed").toBool())
        return discard(QStringLiteral("the update could not be saved (is the disk full?)"));
    if (reply->error() != QNetworkReply::NoError)
        return discard(plain(reply));
    if (m_received != m_available->download.size)
        return discard(QStringLiteral("the update was not downloaded completely"));
    if (digest != m_available->download.sha256)
        return discard(QStringLiteral("the downloaded update is not the one Frankie's Karaoke Studio published"));
    if (!QFile::rename(partial, m_downloaded))
        return discard(QStringLiteral("the update could not be saved on this computer"));
    qCInfo(lcUpdate).noquote() << "Update: downloaded and verified" << m_downloaded;
    prepare();
}

void Updater::prepare()
{
    setState(State::Preparing);
    const QPointer<Updater> self(this);
    const QString downloaded = m_downloaded;
    const QString folder = m_config.updatesFolder;
    const QString version = m_available->version.toString();
    const auto prepareStep = m_config.prepare;
    background::run(QStringLiteral("UpdatePrepare"), [self, downloaded, folder, version, prepareStep] {
        QString error;
        const bool ok = prepareStep(downloaded, folder, version, &error);
        if (QCoreApplication* app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [self, ok, error] {
                if (!self)
                    return;
                if (!ok) {
                    self->fail(error);
                    return;
                }
                self->setState(State::Ready);
            }, Qt::QueuedConnection);
        }
    });
}

bool Updater::startInstall(QString* error)
{
    if (m_state != State::Ready || !m_available) {
        if (error)
            *error = QStringLiteral("no update is ready");
        return false;
    }
    QString why;
    if (!m_config.start(m_downloaded, m_available->download.sha256, m_config.updatesFolder,
                        m_available->version.toString(), &why)) {
        fail(why);
        if (error)
            *error = why;
        return false;
    }
    qCInfo(lcUpdate).noquote() << "Update: installing" << m_available->version.toString()
                               << "; the program closes now";
    return true;
}

void Updater::removeLeftovers(const QString& updatesFolder, bool afterUpdate)
{
    if (updatesFolder.isEmpty())
        return;
    const QDateTime old = QDateTime::currentDateTime().addDays(-1);
    const QFileInfoList entries = QDir(updatesFolder).entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot
                                                                    | QDir::Hidden);
    for (const QFileInfo& entry : entries) {
        if (entry.fileName() == QLatin1String("update-result.json")
            || entry.fileName() == QLatin1String("update-health-check.txt") || entry.isSymLink())
            continue;
        if (!afterUpdate && entry.lastModified() > old)
            continue;
        if (entry.isDir())
            QDir(entry.absoluteFilePath()).removeRecursively();
        else
            QFile::remove(entry.absoluteFilePath());
    }
}

QString Updater::resultFile(const QString& updatesFolder)
{
    return QDir(updatesFolder).filePath(QStringLiteral("update-result.json"));
}

std::optional<Updater::Result> Updater::takeLastResult(const QString& updatesFolder)
{
    if (updatesFolder.isEmpty())
        return std::nullopt;
    QFile file(resultFile(updatesFolder));
    if (!file.open(QIODevice::ReadOnly))
        return std::nullopt;
    const QJsonObject object = QJsonDocument::fromJson(file.read(4096)).object();
    file.close();
    file.remove();
    if (object.isEmpty())
        return std::nullopt;
    Result result;
    result.version = object.value(QStringLiteral("version")).toString().left(20);
    result.installed = object.value(QStringLiteral("installed")).toBool();
    result.detail = object.value(QStringLiteral("detail")).toString().left(300);
    return result;
}
