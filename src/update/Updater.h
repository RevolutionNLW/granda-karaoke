#pragma once

#include "update/UpdateManifest.h"

#include <QObject>
#include <QPointer>
#include <QString>

#include <functional>

#include <optional>

class QNetworkAccessManager;
class QNetworkReply;
class QFile;
class QCryptographicHash;

// Updates from our GitHub Releases (see docs/design/v0.1.3-installer-updater.md):
// check() fetches and verifies the signed feed; download() fetches this
// platform's installer and checks its size and SHA-256; startInstall()
// starts it, after which the program must close (the installer waits for
// that, installs, and opens the program again). Nothing is installed
// without the user asking, and nothing outside the updates folder is written.
class Updater : public QObject {
    Q_OBJECT

public:
    enum class State {
        NotConfigured,  // no release key in this build, or no download for this computer
        Idle,
        Checking,
        UpToDate,
        Available,      // available() says which
        Downloading,    // progressPercent()
        Preparing,      // macOS: unpacking and checking the new app
        Ready,          // startInstall() may be called
        Failed,         // message() says why, in plain words
    };
    Q_ENUM(State)

    struct Config {
        QUrl manifestUrl;
        QUrl signatureUrl;
        QList<QByteArray> trustedKeys;
        update::Rules rules;
        QString updatesFolder;     // in the program's data folder
        int timeoutMs = 30000;     // no data for this long: give up
        // Keeps rules.newestSeen for the next start (optional).
        std::function<void(const update::Version&)> rememberNewest;
        // The platform steps (updateinstall::); tests give their own.
        std::function<bool(QString* why)> canInstallHere;
        // An early look at the download (macOS: the app inside it), so a bad
        // update is reported before the program closes.
        std::function<bool(const QString& downloaded, const QString& folder, const QString& version,
                           QString* error)> prepare;
        // sha256 is the signed feed's: start() checks the file again with it.
        std::function<bool(const QString& downloaded, const QByteArray& sha256, const QString& folder,
                           const QString& version, QString* error)> start;
    };

    // The program's own settings: our GitHub Releases, the release keys.
    static Config releaseConfig(const QString& dataFolder, const QString& currentVersion);

    explicit Updater(Config config, QObject* parent = nullptr);
    ~Updater() override;

    State state() const { return m_state; }
    QString message() const { return m_message; }
    std::optional<update::Manifest> available() const { return m_available; }
    int progressPercent() const { return m_progress; }
    QString downloadedFile() const { return m_downloaded; }
    const Config& config() const { return m_config; }

    void check();
    void download();
    // True once the installer (Windows) or the replacing helper (macOS) has
    // been started: the program must now close normally.
    bool startInstall(QString* error = nullptr);

    // What the last update did (written by the installer or helper), read
    // once at start-up and then removed.
    struct Result {
        QString version;
        bool installed = false;
        QString detail;
    };
    static std::optional<Result> takeLastResult(const QString& updatesFolder);
    static QString resultFile(const QString& updatesFolder);
    // Removes what an update left in the updates folder: everything after a
    // finished update (afterUpdate), otherwise only what is over a day old
    // (an update still being installed is never disturbed).
    static void removeLeftovers(const QString& updatesFolder, bool afterUpdate);

signals:
    void stateChanged();

private:
    QNetworkReply* get(const QUrl& url);
    void setState(State state, const QString& message = {});
    void fail(const QString& message);
    void finishDownload();
    void prepare();

    Config m_config;
    QNetworkAccessManager* m_network;
    State m_state = State::Idle;
    QString m_message;
    std::optional<update::Manifest> m_available;
    int m_progress = 0;
    QString m_downloaded;
    QPointer<QNetworkReply> m_reply;
    QFile* m_file = nullptr;
    QCryptographicHash* m_hash = nullptr;
    qint64 m_received = 0;
};
