#pragma once

#include "songs/Connection.h"
#include "songs/S3Client.h"
#include "songs/SongManifest.h"

#include <QList>
#include <QStringList>

#include <functional>

namespace songs {

enum class LocalStatus { New, Updated, UpToDate, ChangedHere, Missing };

struct AvailableSong {
    IndexSong remote;
    LocalStatus status = LocalStatus::New;
    QString localBaseName;
};

struct CheckResult {
    bool ok = false;
    QString message;
    quint64 generation = 0;
    QList<AvailableSong> songs;
};

struct PushResult {
    bool confirmed = false;
    bool alreadyUpToDate = false;
    // Not confirmed, but the new song list may have reached the server
    // (a later step failed): a retry is safe, "nothing changed" is not said.
    bool mayHaveArrived = false;
    QString message;
    QString songId;
    int revision = 0;
};

struct InstallResult {
    bool installed = false;
    QString message;
    QString songId;
    int revision = 0;
    QString mp3Path;
};

struct DeliveryConfig {
    Connection connection;
    QString dataFolder;
    QString libraryFolder;
    QStringList existingLibraryRoots;
    // Where Key/Tempo and play history are kept, for carrying them from an
    // installed song's old content identity to its new one (command-line
    // tool, tests). The running program passes carryOverIdentity instead, so
    // its own live stores do it (a second copy of a store could be
    // overwritten by the program's in-memory one).
    QString songSettingsPath;
    QString userStatePath;
    std::function<bool(const QString& oldIdentity, const QString& newIdentity, const QString& newMp3,
                       const QString& newCdg, QString* error)> carryOverIdentity;
    bool allowLocalHttp = false;
    int timeoutMs = 30000;
    std::function<QDateTime()> clock;
    // S2 supplies LibraryController::addMusicFolder on the GUI thread after
    // install. A CLI may leave this empty and report the documented action.
    std::function<bool(const QString&, QString*)> addLibraryRoot;
};

QString defaultDownloadedSongsFolder();

class SongDelivery {
public:
    explicit SongDelivery(DeliveryConfig config);

    PushResult pushProject(const QString& projectPath);
    CheckResult check();
    InstallResult downloadAndInstall(const QString& songId,
                                     bool replaceEvenThoughChangedHere = false);

private:
    struct FetchedIndex;
    struct InstalledState;
    struct PreparedPush;

    FetchedIndex fetchIndex(bool enforceRollback);
    std::optional<PreparedPush> preparePush(const QString& projectPath, int revision,
                                            QString* error);
    InstalledState readInstalled(QString* error = nullptr) const;
    void accept(InstalledState* state, const FetchedIndex& fetched) const;
    bool writeInstalled(const InstalledState& state, QString* error) const;
    bool recordPush(const SongManifest& song, const QByteArray& projectSha256, QString* error) const;
    S3Client storage() const;

    DeliveryConfig m_config;
};

QString localStatusName(LocalStatus status);

// What this computer last confirmed sending for a saved song (its project
// file), from <dataFolder>/maker/pushed-songs.json: revision 0 when never.
// changedSince: the song was saved again after that push.
struct PushedRecord {
    int revision = 0;
    bool changedSince = false;
};
PushedRecord pushedRecord(const QString& dataFolder, const QString& projectPath);

} // namespace songs
