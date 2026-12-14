#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QHash>
#include <QString>

namespace songs::sigv4 {

struct Credentials {
    QString accessKeyId;
    QString secretAccessKey;
};

struct SignedHeaders {
    QByteArray authorization;
    QByteArray amzDate;
    QByteArray payloadSha256;
    QByteArray canonicalRequest;
    QByteArray stringToSign;
    QByteArray signature;
};

// `path` is an already URI-encoded absolute path. Header names are
// case-insensitive; values are trimmed and internal whitespace is folded.
// The payload hash is always the real SHA-256. `includeContentHashHeader`
// exists only for the published non-S3 AWS test vector; S3 callers pass true.
SignedHeaders sign(const QByteArray& method, const QByteArray& path,
                   const QHash<QByteArray, QByteArray>& headers, const QByteArray& payload,
                   const Credentials& credentials, const QString& region,
                   const QString& service, const QDateTime& when,
                   bool includeContentHashHeader = true);

} // namespace songs::sigv4
