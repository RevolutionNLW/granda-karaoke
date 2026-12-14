#include "songs/S3Client.h"

#include <QEventLoop>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QTimer>

namespace songs {

namespace {

QString networkWords(QNetworkReply* reply)
{
    switch (reply->error()) {
    case QNetworkReply::HostNotFoundError:
    case QNetworkReply::ConnectionRefusedError:
    case QNetworkReply::TemporaryNetworkFailureError:
    case QNetworkReply::NetworkSessionFailedError:
    case QNetworkReply::UnknownNetworkError:
        return QStringLiteral("the song server could not be reached");
    case QNetworkReply::RemoteHostClosedError:
        return QStringLiteral("the connection to the song server was interrupted");
    case QNetworkReply::OperationCanceledError:
    case QNetworkReply::TimeoutError:
        return QStringLiteral("the song server stopped answering");
    case QNetworkReply::SslHandshakeFailedError:
        return QStringLiteral("the connection to the song server could not be trusted");
    default:
        return QStringLiteral("the song server request failed (%1)").arg(reply->errorString());
    }
}

QString httpWords(int status)
{
    if (status == 403)
        return QStringLiteral("the song server refused these credentials");
    if (status == 412)
        return QStringLiteral("the song index changed while it was being published");
    if (status >= 500)
        return QStringLiteral("the song server had a problem (%1)").arg(status);
    return QStringLiteral("the song server refused the request (%1)").arg(status);
}

QByteArray hostHeader(const QUrl& url)
{
    QByteArray host = url.host().toUtf8();
    const int port = url.port();
    if (port > 0 && !((url.scheme() == QLatin1String("https") && port == 443)
                      || (url.scheme() == QLatin1String("http") && port == 80)))
        host += ':' + QByteArray::number(port);
    return host;
}

} // namespace

S3Client::S3Client(S3Config config)
    : m_config(std::move(config))
{
    if (!m_config.clock)
        m_config.clock = [] { return QDateTime::currentDateTimeUtc(); };
}

bool S3Client::isConfigured(QString* error) const
{
    const auto fail = [error](const QString& why) {
        if (error)
            *error = why;
        return false;
    };
    const bool local = m_config.endpoint.scheme() == QLatin1String("http")
        && (m_config.endpoint.host() == QLatin1String("127.0.0.1")
            || m_config.endpoint.host() == QLatin1String("localhost"));
    if (m_config.endpoint.scheme() != QLatin1String("https")
        && !(m_config.allowLocalHttp && local))
        return fail(QStringLiteral("the song server must use HTTPS"));
    if (m_config.endpoint.host().isEmpty() || !m_config.endpoint.userInfo().isEmpty()
        || m_config.endpoint.hasQuery() || m_config.endpoint.hasFragment())
        return fail(QStringLiteral("the song server address is invalid"));
    static const QRegularExpression bucket(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._-]{0,62}$"));
    if (!bucket.match(m_config.bucket).hasMatch())
        return fail(QStringLiteral("the song bucket name is invalid"));
    if (m_config.credentials.accessKeyId.isEmpty() || m_config.credentials.secretAccessKey.isEmpty())
        return fail(QStringLiteral("the song server credentials are missing"));
    return true;
}

QUrl S3Client::objectUrl(const QString& key) const
{
    QUrl url = m_config.endpoint;
    QString path = url.path();
    if (!path.endsWith(QLatin1Char('/')))
        path += QLatin1Char('/');
    path += m_config.bucket + QLatin1Char('/') + key;
    url.setPath(path);
    return url;
}

S3Result S3Client::get(const QString& key, qint64 maximumBytes)
{
    return request("GET", key, {}, maximumBytes, {}, false);
}

S3Result S3Client::head(const QString& key)
{
    return request("HEAD", key, {}, 0, {}, false);
}

S3Result S3Client::put(const QString& key, const QByteArray& bytes,
                       const QByteArray& ifMatch, bool ifNoneMatch)
{
    return request("PUT", key, bytes, 4096, ifMatch, ifNoneMatch);
}

S3Result S3Client::request(const QByteArray& method, const QString& key, const QByteArray& payload,
                           qint64 maximumBytes, const QByteArray& ifMatch, bool ifNoneMatch)
{
    S3Result result;
    QString why;
    if (!isConfigured(&why)) {
        result.error = why;
        return result;
    }
    if (key.isEmpty() || key.startsWith(QLatin1Char('/')) || key.contains(QStringLiteral(".."))) {
        result.error = QStringLiteral("the song server object name is invalid");
        return result;
    }
    const QUrl url = objectUrl(key);
    QHash<QByteArray, QByteArray> signedHeaders{{QByteArrayLiteral("host"), hostHeader(url)}};
    const QByteArray encodedPath = url.path(QUrl::FullyEncoded).toUtf8();
    const sigv4::SignedHeaders signedRequest = sigv4::sign(
        method, encodedPath, signedHeaders, payload, m_config.credentials,
        QStringLiteral("auto"), QStringLiteral("s3"), m_config.clock(), true);

    QNetworkRequest request(url);
    request.setTransferTimeout(m_config.timeoutMs);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::ManualRedirectPolicy);
    request.setRawHeader("Host", hostHeader(url));
    request.setRawHeader("x-amz-date", signedRequest.amzDate);
    request.setRawHeader("x-amz-content-sha256", signedRequest.payloadSha256);
    request.setRawHeader("Authorization", signedRequest.authorization);
    if (!ifMatch.isEmpty())
        request.setRawHeader("If-Match", ifMatch);
    if (ifNoneMatch)
        request.setRawHeader("If-None-Match", "*");

    QNetworkAccessManager manager;
    QNetworkReply* reply = nullptr;
    if (method == "GET")
        reply = manager.get(request);
    else if (method == "HEAD")
        reply = manager.head(request);
    else
        reply = manager.put(request, payload);

    QByteArray body;
    bool tooLarge = false;
    QObject::connect(reply, &QNetworkReply::readyRead, reply, [&] {
        const QByteArray chunk = reply->readAll();
        if (maximumBytes >= 0 && body.size() + chunk.size() > maximumBytes) {
            tooLarge = true;
            reply->abort();
            return;
        }
        body += chunk;
    });
    QEventLoop loop;
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    loop.exec();
    if (reply->bytesAvailable() && !tooLarge)
        body += reply->readAll();
    result.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    result.etag = reply->rawHeader("ETag");
    bool lengthOk = false;
    result.contentLength = reply->rawHeader("Content-Length").toLongLong(&lengthOk);
    if (!lengthOk)
        result.contentLength = -1;
    const QUrl redirected = reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl();
    if (!redirected.isEmpty()) {
        result.error = QStringLiteral("the song server tried to redirect the request");
    } else if (tooLarge) {
        result.error = QStringLiteral("the song server sent more data than allowed");
    } else if (reply->error() != QNetworkReply::NoError
               && (result.status == 0 || reply->error() < QNetworkReply::ContentAccessDenied)) {
        // A connection or proxy failure (Qt's codes below the HTTP content
        // range), even after a status line arrived: the body may be cut
        // short, so nothing of it is used.
        result.error = networkWords(reply);
    } else {
        result.transportOk = true;
        result.body = body;
        if (result.status < 200 || result.status >= 300)
            result.error = httpWords(result.status);
    }
    reply->deleteLater();
    return result;
}

} // namespace songs
