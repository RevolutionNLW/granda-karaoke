#pragma once

#include "songs/SigV4.h"

#include <QByteArray>
#include <QDateTime>
#include <QString>
#include <QUrl>

#include <functional>

namespace songs {

struct S3Config {
    QUrl endpoint;
    QString bucket;
    sigv4::Credentials credentials;
    int timeoutMs = 30000;
    bool allowLocalHttp = false;
    std::function<QDateTime()> clock;
};

struct S3Result {
    bool transportOk = false;
    int status = 0;
    QByteArray body;
    QByteArray etag;
    qint64 contentLength = -1;
    QString error;

    bool successful() const { return transportOk && status >= 200 && status < 300; }
    bool notFound() const { return transportOk && status == 404; }
    bool preconditionFailed() const { return transportOk && status == 412; }
};

// Small synchronous S3 client. Its methods are intended to run in a
// BackgroundWork job or a command-line process, never while painting UI.
class S3Client {
public:
    explicit S3Client(S3Config config);

    bool isConfigured(QString* error = nullptr) const;
    S3Result get(const QString& key, qint64 maximumBytes);
    S3Result head(const QString& key);
    S3Result put(const QString& key, const QByteArray& bytes,
                 const QByteArray& ifMatch = {}, bool ifNoneMatch = false);

private:
    S3Result request(const QByteArray& method, const QString& key, const QByteArray& payload,
                     qint64 maximumBytes, const QByteArray& ifMatch, bool ifNoneMatch);
    QUrl objectUrl(const QString& key) const;

    S3Config m_config;
};

} // namespace songs
