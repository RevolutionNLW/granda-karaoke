#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QList>
#include <QString>

#include <optional>

namespace songs {

inline constexpr qint64 kMaximumIndexBytes = 1024 * 1024;
inline constexpr qint64 kMaximumSongJsonBytes = 64 * 1024;
inline constexpr qint64 kMaximumSongFileBytes = 200LL * 1024 * 1024;

struct FileEntry {
    QString name;
    QString role;
    qint64 size = 0;
    QByteArray sha256;
    bool operator==(const FileEntry&) const = default;
};

struct SongManifest {
    QString songId;
    int revision = 0;
    QString title;
    QString artist;
    QString originalKey;
    qint64 durationMs = 0;
    QString lyricsMode;
    QDateTime pushed;
    QList<FileEntry> files;
};

struct IndexSong {
    QString songId;
    int revision = 0;
    QString title;
    QString artist;
    QString originalKey;
    QByteArray songJsonSha256;
    qint64 songJsonSize = 0;
};

struct Index {
    quint64 generation = 0;
    QDateTime updated;
    QList<IndexSong> songs;
};

QByteArray writeSongManifest(const SongManifest& song);
QByteArray writeIndex(const Index& index);
std::optional<SongManifest> readSongManifest(const QByteArray& json, QString* error = nullptr);
std::optional<Index> readIndex(const QByteArray& json, QString* error = nullptr);

// The published index is ONE object: the exact index bytes and their
// signature together (base64 in a small JSON envelope), so a reader can never
// see a new index with an old signature or the other way round, and a failed
// upload leaves the previous signed index in force.
inline constexpr qint64 kMaximumSignedIndexBytes = 2 * kMaximumIndexBytes;
QByteArray writeSignedIndex(const QByteArray& indexBytes, const QByteArray& signature);
// The index bytes inside a signed envelope, only if the signature verifies
// with publicKey (ECDSA P-256/SHA-256); nullopt with *error otherwise.
std::optional<QByteArray> openSignedIndex(const QByteArray& envelope, const QByteArray& publicKey,
                                          QString* error = nullptr);

QString revisionPrefix(const QString& songId, int revision);
bool validSongId(const QString& songId);
QByteArray sha256(const QByteArray& bytes);

} // namespace songs
