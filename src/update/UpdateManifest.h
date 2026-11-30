#pragma once

#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>
#include <QUrl>

#include <optional>

// The update feed: fks-update.json, published with each GitHub Release and
// signed (fks-update.json.sig) with the release key. Everything in it is
// checked before anything is downloaded or run.
namespace update {

// "1.2.3": three whole numbers, nothing else.
struct Version {
    int major = 0;
    int minor = 0;
    int patch = 0;

    static std::optional<Version> parse(const QString& text);
    QString toString() const;
    auto operator<=>(const Version&) const = default;
};

// The platform's entry in the feed: "windows-x64", "macos-arm64" or
// "macos-x86_64"; empty where updates are not offered.
QString platformKey();

struct Download {
    QUrl url;
    qint64 size = 0;
    QByteArray sha256;  // 32 bytes
};

struct Manifest {
    Version version;
    QString notes;
    QString released;
    Download download;  // for this platform
};

struct Rules {
    QString platform;                 // which download to take
    Version current;                  // only something newer is an update
    QStringList allowedHosts;         // where downloads may come from (HTTPS)
    bool allowLocalHttp = false;      // tests only: http://127.0.0.1
    qint64 maximumDownload = 1024LL * 1024 * 1024;
    // The newest version this program has already seen in a signed feed: an
    // older (genuinely signed, but replayed) feed is refused, so nobody can
    // hold the program back on an old update. Releases are never withdrawn
    // by publishing an older feed; a fix is always a newer version.
    Version newestSeen;
};

inline constexpr qint64 kMaximumManifestBytes = 64 * 1024;
inline constexpr qint64 kMaximumSignatureBytes = 1024;

// GitHub's own hosts for release downloads (the asset URL redirects).
QStringList githubReleaseHosts();

// Whether a download (or a redirect on the way) may be fetched from here.
bool urlAllowed(const QUrl& url, const QStringList& allowedHosts, bool allowLocalHttp);

// Checks the signature first (with any of the trusted keys), then the
// manifest itself. nullopt with *error saying why; a manifest whose version
// is not newer gives *upToDate = true instead of an error.
std::optional<Manifest> verifyAndRead(const QByteArray& manifestBytes, const QByteArray& signature,
                                      const QList<QByteArray>& trustedKeys, const Rules& rules,
                                      QString* error, bool* upToDate = nullptr);

} // namespace update
