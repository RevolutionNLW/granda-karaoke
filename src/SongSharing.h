#pragma once

#include "songs/Connection.h"
#include "songs/SongDelivery.h"

#include <QObject>
#include <QString>

#include <array>
#include <functional>
#include <memory>
#include <optional>

class ISongSettingsStore;
class ISongsSecretStore;
class LibraryController;

// Song Sharing (docs/design/song-delivery.md), the program's side of it:
// sending finished Song Maker songs from the computer that makes them, and
// receiving them on the computer that plays them. It is separate from
// program updates (other code, wording, settings and storage).
//
// One operation at a time. Every network step runs in the background; its
// result comes back on the GUI thread, where the library, Key/Tempo and play
// history are told about received songs.
class SongSharing : public QObject {
    Q_OBJECT

public:
    struct Setup {
        QString dataFolder;  // the program's data folder
        // Where the connection and the signing key are kept (the Keychain on
        // macOS, a protected file on Windows; tests give a memory store).
        std::shared_ptr<ISongsSecretStore> secrets;
        LibraryController* library = nullptr;
        ISongSettingsStore* songSettings = nullptr;
        // Where received songs go; empty: songs::defaultDownloadedSongsFolder().
        QString receivedFolder;
        bool allowLocalHttp = false;  // tests only (a server on this computer)
    };

    explicit SongSharing(Setup setup, QObject* parent = nullptr);
    ~SongSharing() override;

    // A connection is kept on this computer (to receive songs, or to send).
    bool isConnected() const { return m_connection.has_value(); }
    // This computer sends songs (it has the private signing key).
    bool canSend() const;
    // This computer receives songs: connected, and not the one that sends.
    bool receives() const { return isConnected() && !canSend(); }
    QString receivedFolder() const { return m_setup.receivedFolder; }
    QString bucket() const;
    QString accountId() const;

    // The receiving computer: takes the connection from a file made on the
    // sending computer (checked, then kept protected). The file is left as
    // it is: the caller offers to delete it.
    bool connectWithFile(const QString& path, QString* error);
    // Forgets the connection. Received songs stay in the library; the
    // signing key (on the sending computer) is kept.
    bool disconnect(QString* error);

    // The sending computer: the storage account, bucket and read-write key.
    // A signing key is made (once) and kept in secure storage when there is
    // none. accountId: the Cloudflare account ID (32 hex digits); tests may
    // give a local http:// address instead.
    bool setUpSending(const QString& accountId, const QString& bucket, const QString& keyId,
                      const QString& secret, QString* error);
    bool hasSigningKey() const;
    // The file for the receiving computer: this connection with the given
    // READ-ONLY key instead, and never the private signing key.
    bool makeReceivingConnectionFile(const QString& path, const QString& readKeyId,
                                     const QString& readSecret, QString* error);

    // What was last confirmed sent for a saved song (its project file).
    songs::PushedRecord pushedRecord(const QString& projectPath) const;

    // One operation at a time, whichever window asked: while a song is
    // being sent, saved songs are not changed (the Song Maker asks this).
    bool busy() const { return m_busy; }
    bool sending() const { return m_busy && m_sending; }

    // Finishes what an earlier download left (the program closed before
    // Key/Tempo and play history moved to updated songs, or before the
    // folder joined the library). Called at start-up, once the library is
    // there.
    void resumeUnfinished();

    // Each calls done once, later, on the GUI thread (never at once). While
    // busy, or not set up, done says so instead.
    void testConnection(std::function<void(bool ok, const QString& message)> done);
    void push(const QString& projectPath, std::function<void(const songs::PushResult&)> done);
    void check(std::function<void(const songs::CheckResult&)> done);
    struct Download {
        QString songId;
        bool replaceChangedHere = false;  // only after asking
    };
    // Downloads and installs songs one after the other: each(i, result) as
    // each one ends, then done(notes). The library is told once at the end;
    // notes: what could not be done after installing (Key/Tempo, history,
    // the library), in words for the screen.
    void download(QList<Download> songs,
                  std::function<void(int index, const songs::InstallResult& result)> each,
                  std::function<void(const QStringList& notes)> done);

signals:
    void connectionChanged();
    // Received songs were installed (and the library told).
    void songsReceived(int count);

private:
    songs::DeliveryConfig deliveryConfig() const;
    void reload();
    bool start(const QString& name, std::function<void()> job);
    QStringList finishPending();

    Setup m_setup;
    std::optional<songs::Connection> m_connection;
    bool m_busy = false;
    bool m_sending = false;
};
