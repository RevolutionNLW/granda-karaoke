#include "update/UpdateManifest.h"

#include "platform/EcdsaSignature.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSysInfo>

namespace update {

std::optional<Version> Version::parse(const QString& text)
{
    static const QRegularExpression pattern(QStringLiteral("^(0|[1-9]\\d{0,4})\\.(0|[1-9]\\d{0,4})\\.(0|[1-9]\\d{0,4})$"));
    const QRegularExpressionMatch match = pattern.match(text);
    if (!match.hasMatch())
        return std::nullopt;
    return Version{match.captured(1).toInt(), match.captured(2).toInt(), match.captured(3).toInt()};
}

QString Version::toString() const
{
    return QStringLiteral("%1.%2.%3").arg(major).arg(minor).arg(patch);
}

QString platformKey()
{
#if defined(Q_OS_WIN)
    return QSysInfo::buildCpuArchitecture() == QLatin1String("x86_64") ? QStringLiteral("windows-x64") : QString();
#elif defined(Q_OS_MACOS)
    const QString arch = QSysInfo::buildCpuArchitecture();
    if (arch == QLatin1String("arm64"))
        return QStringLiteral("macos-arm64");
    if (arch == QLatin1String("x86_64"))
        return QStringLiteral("macos-x86_64");
    return {};
#else
    return {};
#endif
}

QStringList githubReleaseHosts()
{
    return {QStringLiteral("github.com"), QStringLiteral("objects.githubusercontent.com"),
            QStringLiteral("release-assets.githubusercontent.com"),
            QStringLiteral("github-releases.githubusercontent.com")};
}

bool urlAllowed(const QUrl& url, const QStringList& allowedHosts, bool allowLocalHttp)
{
    if (!url.isValid() || !url.userInfo().isEmpty() || !url.fragment().isEmpty())
        return false;
    const QString host = url.host().toLower();
    if (allowLocalHttp && url.scheme() == QLatin1String("http") && host == QLatin1String("127.0.0.1"))
        return true;
    if (url.scheme() != QLatin1String("https") || (url.port() != -1 && url.port() != 443))
        return false;
    return allowedHosts.contains(host);
}

std::optional<Manifest> verifyAndRead(const QByteArray& manifestBytes, const QByteArray& signature,
                                      const QList<QByteArray>& trustedKeys, const Rules& rules,
                                      QString* error, bool* upToDate)
{
    if (upToDate)
        *upToDate = false;
    const auto fail = [error](const QString& why) {
        if (error)
            *error = why;
        return std::nullopt;
    };
    if (manifestBytes.isEmpty() || manifestBytes.size() > kMaximumManifestBytes)
        return fail(QStringLiteral("the update information has the wrong size"));
    if (signature.isEmpty() || signature.size() > kMaximumSignatureBytes)
        return fail(QStringLiteral("the update information is not signed"));
    bool signedByUs = false;
    for (const QByteArray& key : trustedKeys)
        signedByUs = signedByUs || ecdsa::verifyP256Sha256(key, manifestBytes, signature);
    if (!signedByUs)
        return fail(QStringLiteral("the update information is not signed by Frankie's Karaoke Studio"));

    QJsonParseError parse;
    const QJsonDocument document = QJsonDocument::fromJson(manifestBytes, &parse);
    if (parse.error != QJsonParseError::NoError || !document.isObject())
        return fail(QStringLiteral("the update information cannot be read"));
    const QJsonObject root = document.object();
    if (root.value(QStringLiteral("format")).toInt(-1) != 1)
        return fail(QStringLiteral("the update information is in a newer form; download the update from the website"));
    if (root.value(QStringLiteral("product")).toString() != QLatin1String("FrankiesKaraokeStudio"))
        return fail(QStringLiteral("the update information is for another program"));
    const std::optional<Version> version = Version::parse(root.value(QStringLiteral("version")).toString());
    if (!version)
        return fail(QStringLiteral("the update information has no valid version"));
    if (*version < rules.newestSeen)
        return fail(QStringLiteral("the update information is older than information seen before"));
    if (*version <= rules.current) {
        if (upToDate)
            *upToDate = true;
        if (error)
            error->clear();
        return std::nullopt;
    }
    const QJsonObject entry = root.value(QStringLiteral("downloads")).toObject()
                                  .value(rules.platform).toObject();
    if (rules.platform.isEmpty() || entry.isEmpty())
        return fail(QStringLiteral("version %1 has no download for this computer").arg(version->toString()));
    Manifest manifest;
    manifest.version = *version;
    manifest.notes = root.value(QStringLiteral("notes")).toString().left(2000);
    manifest.released = root.value(QStringLiteral("released")).toString().left(40);
    manifest.download.url = QUrl(entry.value(QStringLiteral("url")).toString(), QUrl::StrictMode);
    manifest.download.size = qint64(entry.value(QStringLiteral("size")).toDouble(-1));
    manifest.download.sha256 = QByteArray::fromHex(entry.value(QStringLiteral("sha256")).toString().toLatin1());
    static const QRegularExpression hex(QStringLiteral("^[0-9a-f]{64}$"));
    if (!urlAllowed(manifest.download.url, rules.allowedHosts, rules.allowLocalHttp))
        return fail(QStringLiteral("the update would come from somewhere other than Frankie's Karaoke Studio's releases"));
    if (manifest.download.size <= 0 || manifest.download.size > rules.maximumDownload
        || entry.value(QStringLiteral("size")).toDouble() != double(manifest.download.size))
        return fail(QStringLiteral("the update has an impossible size"));
    if (!hex.match(entry.value(QStringLiteral("sha256")).toString()).hasMatch())
        return fail(QStringLiteral("the update has no valid checksum"));
    return manifest;
}

} // namespace update
