#pragma once

// An in-memory S3-compatible server for Song Sharing tests: it verifies every
// request's AWS Signature Version 4 with its own, separate implementation,
// knows a read-write and a read-only token, and can inject faults.

#include <QCryptographicHash>
#include <QHash>
#include <QMessageAuthenticationCode>
#include <QTcpServer>
#include <QTcpSocket>

#include <functional>

namespace fakes3 {

// A P-256 test key pair (never used outside tests).
const QByteArray kPrivate = QByteArray::fromHex(
    "ce055aa02cc7a23f9cdb0ddf727673c8a116ecd21c9bdbf5d1d44210406d4443");
const QByteArray kPublic = QByteArray::fromHex(
    "04d51127b7cad20eea7f005120d95b00d32c2c4e259b9b11175ad9ee24bbd7937d"
    "4d466479956a6f1ef6946e3f3ca2be68bb8100d5dfbc55754dd1fe5b38ded234");
// A second test pair, for a change of signing key.
const QByteArray kOtherPrivate = QByteArray::fromHex(
    "d896bff69c1f1f06307e20b5807eec59a3a77fe33d9df01875b9375514b7ff26");
const QByteArray kOtherPublic = QByteArray::fromHex(
    "0448e7ebd05a2451fa8327792f1f31aefbe995d098c5206a5621fdbc8fe63badab"
    "84b3f2829cab94d2246507d1ccc1a9044c6eb60c7344efd8f9cd6ad7877a2c7f");

inline QByteArray hmac(const QByteArray& key, const QByteArray& data)
{
    return QMessageAuthenticationCode::hash(data, key, QCryptographicHash::Sha256);
}

inline QByteArray independentSignature(const QByteArray& method, const QByteArray& path,
                                const QHash<QByteArray, QByteArray>& headers,
                                const QByteArray& signedNames, const QByteArray& payload,
                                const QByteArray& secret, const QByteArray& scope,
                                const QByteArray& amzDate)
{
    QByteArray canonicalHeaders;
    for (const QByteArray& name : signedNames.split(';'))
        canonicalHeaders += name + ':' + headers.value(name).trimmed() + '\n';
    const QByteArray payloadHash = QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex();
    const QByteArray canonical = method + '\n' + path + "\n\n" + canonicalHeaders + '\n'
        + signedNames + '\n' + payloadHash;
    const QByteArray stringToSign = "AWS4-HMAC-SHA256\n" + amzDate + '\n' + scope + '\n'
        + QCryptographicHash::hash(canonical, QCryptographicHash::Sha256).toHex();
    const QList<QByteArray> parts = scope.split('/');
    QByteArray key = hmac("AWS4" + secret, parts.at(0));
    key = hmac(key, parts.at(1));
    key = hmac(key, parts.at(2));
    key = hmac(key, "aws4_request");
    return hmac(key, stringToSign).toHex();
}

class FakeS3 : public QTcpServer {
public:
    QHash<QByteArray, QByteArray> objects;
    int verifiedRequests = 0;
    QByteArray access = "WRITEKEY";
    QByteArray secret = "WRITESECRET";
    // A bucket-scoped read-only token, as the laptop has: GET/HEAD only.
    QByteArray readAccess = "READKEY";
    QByteArray readSecret = "READSECRET";
    // Fault injection, after a request is verified: >0 answers with that
    // status and changes nothing; <0 cuts the connection (a GET first sends
    // the status line and half of the object).
    std::function<int(const QByteArray& method, const QByteArray& key)> fault;

    FakeS3()
    {
        connect(this, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket* socket = nextPendingConnection()) {
                connect(socket, &QTcpSocket::readyRead, socket, [this, socket] {
                    QByteArray data = socket->property("request").toByteArray() + socket->readAll();
                    socket->setProperty("request", data);
                    const qsizetype split = data.indexOf("\r\n\r\n");
                    if (split < 0)
                        return;
                    const QList<QByteArray> lines = data.left(split).split('\n');
                    QHash<QByteArray, QByteArray> headers;
                    for (int i = 1; i < lines.size(); ++i) {
                        const qsizetype colon = lines.at(i).indexOf(':');
                        if (colon > 0)
                            headers.insert(lines.at(i).left(colon).trimmed().toLower(),
                                           lines.at(i).mid(colon + 1).trimmed());
                    }
                    const int length = headers.value("content-length").toInt();
                    if (data.size() < split + 4 + length)
                        return;
                    disconnect(socket, &QTcpSocket::readyRead, nullptr, nullptr);
                    handle(socket, lines.first().trimmed(), headers,
                           data.mid(split + 4, length));
                });
            }
        });
    }

    QByteArray etag(const QByteArray& bytes) const
    {
        return '"' + QCryptographicHash::hash(bytes, QCryptographicHash::Md5).toHex() + '"';
    }

    void reply(QTcpSocket* socket, int status, const QByteArray& body = {},
               const QByteArray& extra = {}, qint64 reportedLength = -1)
    {
        const QByteArray reason = status == 200 ? "OK" : status == 404 ? "Not Found"
            : status == 412 ? "Precondition Failed" : status == 500 ? "Internal Server Error"
                                                                  : "Forbidden";
        socket->write("HTTP/1.1 " + QByteArray::number(status) + ' ' + reason + "\r\n"
                      "Content-Length: " + QByteArray::number(reportedLength < 0 ? body.size() : reportedLength) + "\r\n"
                      "Connection: close\r\n" + extra + "\r\n" + body);
        socket->disconnectFromHost();
    }

    void handle(QTcpSocket* socket, const QByteArray& first,
                QHash<QByteArray, QByteArray> headers, const QByteArray& body)
    {
        const QList<QByteArray> request = first.split(' ');
        if (request.size() < 2) {
            reply(socket, 403);
            return;
        }
        const QByteArray authorization = headers.value("authorization");
        const qsizetype credentialAt = authorization.indexOf("Credential=");
        const qsizetype signedAt = authorization.indexOf("SignedHeaders=");
        const qsizetype signatureAt = authorization.indexOf("Signature=");
        if (credentialAt < 0 || signedAt < 0 || signatureAt < 0) {
            reply(socket, 403);
            return;
        }
        const QByteArray credential = authorization.mid(credentialAt + 11,
            authorization.indexOf(',', credentialAt) - credentialAt - 11);
        const QByteArray signedNames = authorization.mid(signedAt + 14,
            authorization.indexOf(',', signedAt) - signedAt - 14);
        const QByteArray given = authorization.mid(signatureAt + 10);
        const qsizetype slash = credential.indexOf('/');
        const QByteArray keyId = credential.left(slash);
        const QByteArray scope = credential.mid(slash + 1);
        const bool readOnly = keyId == readAccess;
        const QByteArray expected = independentSignature(request.at(0), request.at(1), headers,
            signedNames, body, readOnly ? readSecret : secret, scope, headers.value("x-amz-date"));
        if ((keyId != access && !readOnly) || expected != given
            || headers.value("x-amz-content-sha256")
                != QCryptographicHash::hash(body, QCryptographicHash::Sha256).toHex()) {
            reply(socket, 403);
            return;
        }
        ++verifiedRequests;
        const QByteArray key = request.at(1);
        if (readOnly && request.at(0) != "GET" && request.at(0) != "HEAD")
            return reply(socket, 403);
        if (fault) {
            const int injected = fault(request.at(0), key);
            if (injected > 0)
                return reply(socket, injected);
            if (injected < 0) {
                if (request.at(0) == "GET" && objects.contains(key)) {
                    const QByteArray whole = objects.value(key);
                    socket->write("HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(whole.size())
                                  + "\r\nConnection: close\r\n\r\n" + whole.left(whole.size() / 2));
                    socket->disconnectFromHost();
                } else {
                    socket->abort();
                }
                return;
            }
        }
        if (request.at(0) == "GET") {
            if (!objects.contains(key))
                return reply(socket, 404);
            return reply(socket, 200, objects.value(key), "ETag: " + etag(objects.value(key)) + "\r\n");
        }
        if (request.at(0) == "HEAD") {
            if (!objects.contains(key))
                return reply(socket, 404);
            return reply(socket, 200, {}, "ETag: " + etag(objects.value(key)) + "\r\n",
                         objects.value(key).size());
        }
        if (headers.value("if-none-match") == "*" && objects.contains(key))
            return reply(socket, 412);
        if (!headers.value("if-match").isEmpty()
            && headers.value("if-match") != etag(objects.value(key)))
            return reply(socket, 412);
        objects.insert(key, body);
        reply(socket, 200, {}, "ETag: " + etag(body) + "\r\n");
    }
};

} // namespace fakes3
