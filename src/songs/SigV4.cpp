#include "songs/SigV4.h"

#include <QCryptographicHash>
#include <QMessageAuthenticationCode>

#include <algorithm>

namespace songs::sigv4 {

namespace {

QByteArray hash(const QByteArray& bytes)
{
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
}

QByteArray hmac(const QByteArray& key, const QByteArray& bytes)
{
    return QMessageAuthenticationCode::hash(bytes, key, QCryptographicHash::Sha256);
}

QByteArray folded(QByteArray value)
{
    value = value.trimmed();
    QByteArray result;
    bool space = false;
    for (const char c : value) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            space = !result.isEmpty();
        } else {
            if (space)
                result.append(' ');
            result.append(c);
            space = false;
        }
    }
    return result;
}

} // namespace

SignedHeaders sign(const QByteArray& method, const QByteArray& path,
                   const QHash<QByteArray, QByteArray>& headers, const QByteArray& payload,
                   const Credentials& credentials, const QString& region,
                   const QString& service, const QDateTime& when,
                   bool includeContentHashHeader)
{
    SignedHeaders result;
    result.amzDate = when.toUTC().toString(QStringLiteral("yyyyMMdd'T'HHmmss'Z'")).toLatin1();
    const QByteArray shortDate = result.amzDate.left(8);
    result.payloadSha256 = hash(payload).toHex();

    QHash<QByteArray, QByteArray> normalized;
    for (auto it = headers.cbegin(); it != headers.cend(); ++it)
        normalized.insert(it.key().toLower(), folded(it.value()));
    normalized.insert("x-amz-date", result.amzDate);
    if (includeContentHashHeader)
        normalized.insert("x-amz-content-sha256", result.payloadSha256);

    QList<QByteArray> names = normalized.keys();
    std::sort(names.begin(), names.end());
    QByteArray canonicalHeaders;
    for (const QByteArray& name : names)
        canonicalHeaders += name + ':' + normalized.value(name) + '\n';
    const QByteArray signedNames = QList<QByteArray>(names).join(';');
    result.canonicalRequest = method.toUpper() + '\n' + path + "\n\n" + canonicalHeaders + '\n'
        + signedNames + '\n' + result.payloadSha256;

    const QByteArray scope = shortDate + '/' + region.toUtf8() + '/' + service.toUtf8()
        + "/aws4_request";
    result.stringToSign = "AWS4-HMAC-SHA256\n" + result.amzDate + '\n' + scope + '\n'
        + hash(result.canonicalRequest).toHex();
    const QByteArray dateKey = hmac("AWS4" + credentials.secretAccessKey.toUtf8(), shortDate);
    const QByteArray regionKey = hmac(dateKey, region.toUtf8());
    const QByteArray serviceKey = hmac(regionKey, service.toUtf8());
    const QByteArray signingKey = hmac(serviceKey, "aws4_request");
    result.signature = hmac(signingKey, result.stringToSign).toHex();
    result.authorization = "AWS4-HMAC-SHA256 Credential=" + credentials.accessKeyId.toUtf8() + '/'
        + scope + ", SignedHeaders=" + signedNames + ", Signature=" + result.signature;
    return result;
}

} // namespace songs::sigv4
