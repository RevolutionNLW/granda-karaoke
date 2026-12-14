// Song Sharing screens against the in-memory S3 server (FakeS3.h): Settings
// on the sending and the receiving computer, Finish / Finish & Push and Push
// to Frankie's Laptop in the Song Maker, Check for New Songs, and the main
// window's button. Synthetic media only; secrets live in a memory store.

#include "FakeS3.h"
#include "TestMedia.h"

#include "AppPreferences.h"
#include "KaraokePlayer.h"
#include "LibraryController.h"
#include "MainWindow.h"
#include "ReceiveSongsDialog.h"
#include "SettingsDialog.h"
#include "SongMakerDialog.h"
#include "SongSettings.h"
#include "SongSharing.h"
#include "library/ContentIdentity.h"
#include "maker/KaraokeProject.h"
#include "SongEditor.h"
#include "maker/SongLyrics.h"
#include "maker/SongSaver.h"
#include "platform/SongsSecretStore.h"
#include "playlist/PlaylistTypes.h"
#include "songs/SongDelivery.h"
#include "songs/SongManifest.h"

#include <QCheckBox>
#include <QDeadlineTimer>
#include <QDir>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QTreeWidget>

#include <chrono>
#include <future>

using namespace fakes3;

namespace {

constexpr int kWait = 30000;

QUrl serverUrl(const FakeS3& server)
{
    return QUrl(QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort()));
}

songs::Connection connectionFor(const FakeS3& server, bool sending)
{
    songs::Connection connection;
    connection.endpoint = serverUrl(server);
    connection.bucket = QStringLiteral("bucket");
    connection.accessKeyId = QString::fromLatin1(sending ? server.access : server.readAccess);
    connection.secretAccessKey = QString::fromLatin1(sending ? server.secret : server.readSecret);
    connection.signingPublicKey = kPublic;
    if (sending)
        connection.signingPrivateKey = kPrivate;
    return connection;
}

// A memory secret store holding a connection, as Settings would leave it.
std::shared_ptr<MemorySongsSecretStore> storeFor(const FakeS3& server, bool sending)
{
    auto store = std::make_shared<MemorySongsSecretStore>();
    if (!songs::storeConnection(connectionFor(server, sending), *store))
        qFatal("test connection could not be stored");
    if (sending)
        store->save(QStringLiteral("signing-public-key"), kPublic, nullptr);
    return store;
}

SongSharing::Setup setupFor(std::shared_ptr<ISongsSecretStore> secrets, const QString& root)
{
    SongSharing::Setup setup;
    setup.dataFolder = QDir(root).filePath(QStringLiteral("data"));
    setup.secrets = std::move(secrets);
    setup.receivedFolder = QDir(root).filePath(QStringLiteral("Karaoke Songs Received"));
    setup.allowLocalHttp = true;
    return setup;
}

// A finished Song Maker song (with the FKS opening) in songsFolder.
maker::SavedSong makeSong(const QString& root, const QString& songsFolder, const QString& title,
                          const QString& songId, char source)
{
    QDir().mkpath(root);
    const QString music = QDir(root).filePath(title + QStringLiteral(".input.mp3"));
    if (!testmedia::writeMp3(music, 6000))
        qFatal("synthetic MP3 could not be made");
    maker::KaraokeProject project;
    project.lyrics.title = title;
    project.lyrics.artist = QStringLiteral("Synthetic Singers");
    project.lyrics.durationMs = 6000;
    project.lyrics.lines = maker::linesFromText(QStringLiteral("one line\nanother line"));
    project.lyrics.lines[0].startMs = 1000;
    project.lyrics.lines[0].endMs = 2500;
    project.lyrics.lines[1].startMs = 3000;
    project.lyrics.lines[1].endMs = 5000;
    project.sourceSha256 = QByteArray(32, source);
    project.created = QDateTime::fromString(QStringLiteral("2026-12-13T10:00:00Z"), Qt::ISODate);
    project.songId = songId;
    maker::SavedSong saved;
    QString error;
    if (!maker::saveNewSong(project, music, songsFolder, &saved, &error))
        qFatal("saved song could not be made: %s", qPrintable(error));
    return saved;
}

void shiftFirstLine(maker::KaraokeProject& project, int ms)
{
    project.lyrics.lines[0].startMs += ms;
    project.lyrics.lines[0].endMs += ms;
    for (maker::TimedWord& word : project.lyrics.lines[0].words) {
        if (word.startMs >= 0)
            word.startMs += ms;
        if (word.endMs >= 0)
            word.endMs += ms;
    }
}

// Pushes with the core on a worker thread while the server is served here.
songs::PushResult pushNow(const FakeS3& server, const QString& dataFolder, const QString& projectPath)
{
    songs::DeliveryConfig config;
    config.connection = connectionFor(server, true);
    config.dataFolder = dataFolder;
    config.allowLocalHttp = true;
    auto future = std::async(std::launch::async, [config, projectPath] {
        return songs::SongDelivery(config).pushProject(projectPath);
    });
    QDeadlineTimer deadline(kWait);
    while (future.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready && !deadline.hasExpired())
        QTest::qWait(10);
    if (future.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
        qFatal("push timed out");
    return future.get();
}

songs::Index serverIndex(const FakeS3& server)
{
    const auto bytes = songs::openSignedIndex(server.objects.value("/bucket/fks-songs/index.signed.json"), kPublic);
    return bytes ? songs::readIndex(*bytes).value_or(songs::Index{}) : songs::Index{};
}

QTreeWidgetItem* row(QTreeWidget* list, const QString& title)
{
    for (int i = 0; i < list->topLevelItemCount(); ++i) {
        if (list->topLevelItem(i)->text(0).endsWith(title))
            return list->topLevelItem(i);
    }
    return nullptr;
}

} // namespace

class TestSongSharing : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QString error;
        QVERIFY2(KaraokePlayer::initializeGStreamer(&error), qPrintable(error));
    }

    void settingsSetUpSendingAndMakeTheLaptopFile()
    {
#ifndef Q_OS_MACOS
        QSKIP("Signing keys are made on macOS, where songs are sent from.");
#endif
        QTemporaryDir temporary;
        FakeS3 server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        auto secrets = std::make_shared<MemorySongsSecretStore>();
        SongSharing sharing(setupFor(secrets, temporary.path()));
        QVERIFY(!sharing.isConnected());
        AppPreferences preferences;
        SettingsDialog::Context context;
        context.preferences = &preferences;
        context.songSharing = &sharing;
        context.openSongMaker = [] {};
        SettingsDialog dialog(context);
        const QString file = temporary.filePath(QStringLiteral("laptop.fks-songs.json"));
        dialog.setSharingFileChooser([file](QWidget*, bool save) { return save ? file : QString(); });
        dialog.setReadKeyQuestion([&server](QString* id, QString* secret) {
            *id = QString::fromLatin1(server.readAccess);
            *secret = QString::fromLatin1(server.readSecret);
            return true;
        });
        QVERIFY(dialog.pageNames().contains(QStringLiteral("Song Sharing")));
        dialog.showPage(QStringLiteral("Song Sharing"));
        auto* account = dialog.findChild<QLineEdit*>(QStringLiteral("sharingAccount"));
        auto* bucket = dialog.findChild<QLineEdit*>(QStringLiteral("sharingBucket"));
        auto* keyId = dialog.findChild<QLineEdit*>(QStringLiteral("sharingKeyId"));
        auto* secret = dialog.findChild<QLineEdit*>(QStringLiteral("sharingSecret"));
        auto* status = dialog.findChild<QLabel*>(QStringLiteral("sharingStatus"));
        auto* message = dialog.findChild<QLabel*>(QStringLiteral("sharingMessage"));
        QVERIFY(account && bucket && keyId && secret && status && message);
        QCOMPARE(secret->echoMode(), QLineEdit::Password);
        QVERIFY(status->text().contains(QStringLiteral("not set up")));
        QVERIFY(!dialog.findChild<QPushButton*>(QStringLiteral("sharingTest"))->isEnabled());

        account->setText(serverUrl(server).toString());
        bucket->setText(QStringLiteral("bucket"));
        keyId->setText(QString::fromLatin1(server.access));
        secret->setText(QString::fromLatin1(server.secret));
        dialog.findChild<QPushButton*>(QStringLiteral("sharingSave"))->click();
        QVERIFY2(sharing.canSend(), qPrintable(message->text()));
        QVERIFY(secret->text().isEmpty());  // never shown again
        QVERIFY(status->text().contains(QStringLiteral("set up")));
        QCOMPARE(secrets->load(QStringLiteral("signing-private-key"), nullptr).size(), 32);
        QVERIFY(!sharing.receives());

        dialog.findChild<QPushButton*>(QStringLiteral("sharingTest"))->click();
        QTRY_VERIFY_WITH_TIMEOUT(message->text().startsWith(QStringLiteral("Connected")), kWait);

        dialog.findChild<QPushButton*>(QStringLiteral("sharingMakeFile"))->click();
        QVERIFY2(message->text().contains(QStringLiteral("Give it only to Frankie's laptop")),
                 qPrintable(message->text()));
        QString why;
        const auto laptop = songs::loadConnectionFile(file, &why);
        QVERIFY2(laptop, qPrintable(why));
        QCOMPARE(laptop->accessKeyId, QString::fromLatin1(server.readAccess));
        QVERIFY(laptop->signingPrivateKey.isEmpty());
        QCOMPARE(laptop->signingPublicKey, secrets->load(QStringLiteral("signing-public-key"), nullptr));
        QFile written(file);
        QVERIFY(written.open(QIODevice::ReadOnly));
        QVERIFY(!written.readAll().contains(server.secret));
        // The read-write key is refused for the laptop.
        QVERIFY(!sharing.makeReceivingConnectionFile(file, QString::fromLatin1(server.access),
                                                     QStringLiteral("x"), &why));
    }

    void settingsConnectAndDisconnectTheLaptop()
    {
        QTemporaryDir temporary;
        FakeS3 server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        SongSharing sharing(setupFor(std::make_shared<MemorySongsSecretStore>(), temporary.path()));
        AppPreferences preferences;
        SettingsDialog::Context context;
        context.preferences = &preferences;
        context.songSharing = &sharing;
        SettingsDialog dialog(context);
        QString chosen;
        bool answer = true;
        QStringList asked;
        dialog.setSharingFileChooser([&chosen](QWidget*, bool) { return chosen; });
        dialog.setSharingQuestion([&](const QString& text) {
            asked << text;
            return answer;
        });
        dialog.showPage(QStringLiteral("Song Sharing"));
        auto* status = dialog.findChild<QLabel*>(QStringLiteral("sharingStatus"));
        auto* message = dialog.findChild<QLabel*>(QStringLiteral("sharingMessage"));
        auto* connectButton = dialog.findChild<QPushButton*>(QStringLiteral("sharingConnect"));
        auto* disconnectButton = dialog.findChild<QPushButton*>(QStringLiteral("sharingDisconnect"));
        auto* automatic = dialog.findChild<QCheckBox*>(QStringLiteral("checkForSongsAtStart"));
        QVERIFY(status && message && connectButton && disconnectButton && automatic);
        QVERIFY(dialog.findChild<QLineEdit*>(QStringLiteral("sharingAccount")) == nullptr);
        QCOMPARE(status->text(), QStringLiteral("Not connected."));
        QVERIFY(!connectButton->isHidden());
        QVERIFY(disconnectButton->isHidden());

        // A file with the private key is for the sending computer only.
        chosen = temporary.filePath(QStringLiteral("sender.json"));
        QVERIFY(songs::saveConnectionFile(chosen, connectionFor(server, true), true));
        connectButton->click();
        QVERIFY(!sharing.isConnected());
        QVERIFY(message->text().contains(QStringLiteral("sends songs")));

        chosen = temporary.filePath(QStringLiteral("laptop.fks-songs.json"));
        QVERIFY(songs::saveConnectionFile(chosen, connectionFor(server, false), false));
        connectButton->click();
        QVERIFY(sharing.receives());
        QCOMPARE(asked.size(), 1);
        QVERIFY(asked.first().contains(QStringLiteral("Delete the connection file")));
        QVERIFY(!QFileInfo::exists(chosen));
        QVERIFY(status->text().startsWith(QStringLiteral("Connected")));
        QVERIFY(connectButton->isHidden());
        QVERIFY(!disconnectButton->isHidden());
        QVERIFY(automatic->isChecked());
        automatic->setChecked(false);
        QVERIFY(!preferences.flag(pref::CheckForSongs, true));

        answer = false;
        disconnectButton->click();
        QVERIFY(sharing.receives());
        answer = true;
        disconnectButton->click();
        QVERIFY(!sharing.isConnected());
        QVERIFY(message->text().contains(QStringLiteral("stay in the library")));
    }

    void songMakerPushesSavedSongs()
    {
        QTemporaryDir temporary;
        FakeS3 server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        SongSharing sharing(setupFor(storeFor(server, true), temporary.path()));
        QVERIFY(sharing.canSend());
        SongMakerDialog::Context context;
        context.dataFolder = temporary.filePath(QStringLiteral("data"));
        context.sharing = &sharing;
        context.ask = [](const QString&, QMessageBox::StandardButtons) { return QMessageBox::Yes; };
        const maker::SavedSong saved =
            makeSong(temporary.path(), QDir(context.dataFolder).filePath(QStringLiteral("My Karaoke Songs")),
                     QStringLiteral("Push Test"), QStringLiteral("0123456789abcdef0123456789abcdef"), 'A');
        SongMakerDialog dialog(context);
        QCOMPARE(dialog.songList()->count(), 1);
        dialog.songList()->setCurrentRow(0);
        QCOMPARE(dialog.pushStatusLabel()->text(), QStringLiteral("Not sent"));
        QCOMPARE(dialog.pushButton()->text(), QStringLiteral("Push to Frankie's Laptop"));
        QVERIFY(dialog.pushButton()->isEnabled());

        // A failed push: said plainly, nothing recorded, and it can be tried again.
        server.fault = [](const QByteArray& method, const QByteArray& key) {
            return method == "PUT" && key.endsWith("/song.cdg") ? 500 : 0;
        };
        dialog.pushButton()->click();
        QVERIFY(dialog.pushing());
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.pushing(), kWait);
        QVERIFY2(dialog.statusLabel()->text().contains(QStringLiteral("Nothing was changed for Frankie")),
                 qPrintable(dialog.statusLabel()->text()));
        QCOMPARE(dialog.pushStatusLabel()->text(), QStringLiteral("Not sent"));
        QVERIFY(dialog.pushButton()->isEnabled());
        server.fault = {};
        dialog.pushButton()->click();
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.pushing(), kWait);
        QCOMPARE(dialog.statusLabel()->text(), QStringLiteral("Sent to Frankie: “Push Test” (version 1)."));
        QCOMPARE(dialog.pushStatusLabel()->text(), QStringLiteral("Sent (version 1)"));
        QVERIFY(!dialog.pushButton()->isEnabled());
        QCOMPARE(dialog.pushButton()->toolTip(), QStringLiteral("Already sent"));
        QCOMPARE(serverIndex(server).songs.size(), 1);

        // Finish & Push: saved, then sent as version 2.
        QVERIFY(dialog.editSong(saved.projectPath));
        QCOMPARE(dialog.page(), SongMakerDialog::Page::Review);
        QVERIFY(!dialog.finishAndPushButton()->isHidden());
        QCOMPARE(dialog.saveButton()->text(), QStringLiteral("Finish"));
        dialog.editor()->edit(QStringLiteral("Later"), [](maker::KaraokeProject& project) {
            shiftFirstLine(project, 200);
            return true;
        });
        dialog.finishAndPushButton()->click();
        QTRY_VERIFY_WITH_TIMEOUT(dialog.statusLabel()->text().startsWith(QStringLiteral("Sent to Frankie")), kWait);
        QCOMPARE(dialog.page(), SongMakerDialog::Page::Songs);
        QCOMPARE(dialog.statusLabel()->text(), QStringLiteral("Sent to Frankie: “Push Test” (version 2)."));
        QCOMPARE(serverIndex(server).songs.first().revision, 2);

        // Finish: saved only; the Songs page then offers Push Update.
        QVERIFY(dialog.editSong(saved.projectPath));
        dialog.editor()->edit(QStringLiteral("Later"), [](maker::KaraokeProject& project) {
            shiftFirstLine(project, 200);
            return true;
        });
        dialog.saveButton()->click();
        QCOMPARE(dialog.statusLabel()->text(), QStringLiteral("Saved."));
        QTest::qWait(300);
        QCOMPARE(serverIndex(server).songs.first().revision, 2);
        dialog.songList()->setCurrentRow(0);
        QCOMPARE(dialog.pushButton()->text(), QStringLiteral("Push Update"));
        QVERIFY(dialog.pushButton()->isEnabled());
        QCOMPARE(dialog.pushStatusLabel()->text(), QStringLiteral("Changed since sent (version 2 was sent)"));
        dialog.pushButton()->click();
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.pushing(), kWait);
        QCOMPARE(dialog.statusLabel()->text(), QStringLiteral("Sent to Frankie: “Push Test” (version 3)."));

        // A push still running for a window that was closed: another Song
        // Maker window does not save over the song until it has ended.
        SongMakerDialog other(context);
        QVERIFY(other.editSong(saved.projectPath));
        other.editor()->edit(QStringLiteral("Later"), [](maker::KaraokeProject& project) {
            shiftFirstLine(project, 200);
            return true;
        });
        bool pushedAgain = false;
        sharing.push(saved.projectPath, [&pushedAgain](const songs::PushResult&) { pushedAgain = true; });
        QVERIFY(sharing.sending());
        const QByteArray before = [&] {
            QFile file(saved.projectPath);
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        }();
        other.saveButton()->click();
        QVERIFY2(other.statusLabel()->text().contains(QStringLiteral("Please wait")),
                 qPrintable(other.statusLabel()->text()));
        QFile project(saved.projectPath);
        QVERIFY(project.open(QIODevice::ReadOnly));
        QCOMPARE(project.readAll(), before);
        QTRY_VERIFY_WITH_TIMEOUT(pushedAgain, kWait);
        QVERIFY(!sharing.sending());
    }

    // Key/Tempo for an updated song that the program closed before moving
    // is moved at the next start.
    void unfinishedCarryOverIsDoneAtTheNextStart()
    {
        QTemporaryDir temporary;
        const QString mp3 = temporary.filePath(QStringLiteral("Song.mp3"));
        const QString cdg = temporary.filePath(QStringLiteral("Song.cdg"));
        QVERIFY(testmedia::writeMp3(mp3, 2000));
        QVERIFY(testmedia::writeFile(cdg, QByteArray(24 * 300, '\0')));
        const QString oldIdentity = QStringLiteral("v1:") + QString(64, QLatin1Char('a'));
        const QString newIdentity = QStringLiteral("v1:") + QString(64, QLatin1Char('b'));
        SongSettingsStore keyTempo(temporary.filePath(QStringLiteral("song-settings.json")));
        QVERIFY(keyTempo.store(oldIdentity, SongSettings{1, 105}, SongPair{mp3, cdg}));
        const QString pending = temporary.filePath(QStringLiteral("data/song-sharing/pending.json"));
        QVERIFY(QDir().mkpath(QFileInfo(pending).absolutePath()));
        // Built by append: MSVC takes QJsonArray{QJsonArray{...}} as a copy.
        QJsonArray carry;
        carry.append(QJsonArray{oldIdentity, newIdentity, mp3, cdg});
        QVERIFY(testmedia::writeFile(pending, QJsonDocument(QJsonObject{
            {QStringLiteral("format"), 1},
            {QStringLiteral("showInLibrary"), false},
            {QStringLiteral("carry"), carry}}).toJson()));
        SongSharing::Setup setup;
        setup.dataFolder = temporary.filePath(QStringLiteral("data"));
        setup.songSettings = &keyTempo;
        SongSharing sharing(setup);
        sharing.resumeUnfinished();
        QCOMPARE(keyTempo.settingsFor(newIdentity), (SongSettings{1, 105}));
        QVERIFY(!QFileInfo::exists(pending));
        // A damaged list is kept as it is, never emptied.
        QVERIFY(testmedia::writeFile(pending, "{damaged"));
        sharing.resumeUnfinished();
        QFile damaged(pending);
        QVERIFY(damaged.open(QIODevice::ReadOnly));
        QCOMPARE(damaged.readAll(), QByteArray("{damaged"));
    }

    void finishAndPushWithoutSharingStillSaves()
    {
        QTemporaryDir temporary;
        SongSharing sharing(setupFor(std::make_shared<MemorySongsSecretStore>(), temporary.path()));
        SongMakerDialog::Context context;
        context.dataFolder = temporary.filePath(QStringLiteral("data"));
        context.sharing = &sharing;
        context.ask = [](const QString&, QMessageBox::StandardButtons) { return QMessageBox::Yes; };
        const maker::SavedSong saved =
            makeSong(temporary.path(), QDir(context.dataFolder).filePath(QStringLiteral("My Karaoke Songs")),
                     QStringLiteral("Not Set Up"), QStringLiteral("11111111111111111111111111111111"), 'B');
        SongMakerDialog dialog(context);
        QVERIFY(dialog.editSong(saved.projectPath));
        dialog.editor()->edit(QStringLiteral("Later"), [](maker::KaraokeProject& project) {
            shiftFirstLine(project, 200);
            return true;
        });
        dialog.finishAndPushButton()->click();
        QCOMPARE(dialog.page(), SongMakerDialog::Page::Songs);
        QVERIFY2(dialog.statusLabel()->text().contains(QStringLiteral("not set up yet")),
                 qPrintable(dialog.statusLabel()->text()));
        maker::KaraokeProject project;
        QVERIFY(maker::loadProject(saved.projectPath, &project, nullptr));
        QCOMPARE(project.lyrics.lines[0].startMs, 1200);  // saved

        // No Song Sharing at all: no Finish & Push or Push buttons.
        SongMakerDialog::Context without = context;
        without.sharing = nullptr;
        SongMakerDialog plain(without);
        QVERIFY(plain.pushButton()->isHidden());
        QVERIFY(plain.editSong(saved.projectPath));
        QVERIFY(plain.finishAndPushButton()->isHidden());
    }

    void checkForNewSongsDownloadsIntoTheLibrary()
    {
        QTemporaryDir temporary;
        FakeS3 server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        const QString mac = temporary.filePath(QStringLiteral("mac"));
        const QString makerSongs = QDir(mac).filePath(QStringLiteral("My Karaoke Songs"));
        const maker::SavedSong songA = makeSong(mac, makerSongs, QStringLiteral("Song A"),
                                                QStringLiteral("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"), 'a');
        const maker::SavedSong songB = makeSong(mac, makerSongs, QStringLiteral("Song B"),
                                                QStringLiteral("bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"), 'b');
        const maker::SavedSong songC = makeSong(mac, makerSongs, QStringLiteral("Song C"),
                                                QStringLiteral("cccccccccccccccccccccccccccccccc"), 'c');
        const maker::SavedSong songD = makeSong(mac, makerSongs, QStringLiteral("Song D"),
                                                QStringLiteral("dddddddddddddddddddddddddddddddd"), 'd');
        for (const maker::SavedSong& song : {songA, songC, songD})
            QVERIFY(pushNow(server, mac, song.projectPath).confirmed);

        // The laptop: its own library, Key/Tempo and play history.
        const QString laptop = temporary.filePath(QStringLiteral("laptop"));
        QDir().mkpath(laptop);
        LibraryController library(QDir(laptop).filePath(QStringLiteral("library.sqlite")), {},
                                  QDir(laptop).filePath(QStringLiteral("overrides.sqlite")), nullptr, {},
                                  QDir(laptop).filePath(QStringLiteral("user-state.sqlite")));
        QVERIFY(library.isAvailable());
        SongSettingsStore keyTempo(QDir(laptop).filePath(QStringLiteral("song-settings.json")));
        SongSharing::Setup setup = setupFor(storeFor(server, false), laptop);
        setup.library = &library;
        setup.songSettings = &keyTempo;
        SongSharing sharing(setup);
        QVERIFY(sharing.receives());
        int received = 0;
        connect(&sharing, &SongSharing::songsReceived, this, [&received](int n) { received += n; });

        bool done = false;
        QList<songs::InstallResult> first;
        sharing.download({{QStringLiteral("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa")},
                          {QStringLiteral("cccccccccccccccccccccccccccccccc")},
                          {QStringLiteral("dddddddddddddddddddddddddddddddd")}},
                         [&first](int, const songs::InstallResult& result) { first << result; },
                         [&done](const QStringList&) { done = true; });
        QTRY_VERIFY_WITH_TIMEOUT(done, kWait);
        QCOMPARE(first.size(), 3);
        for (const songs::InstallResult& result : first)
            QVERIFY2(result.installed, qPrintable(result.message));
        QCOMPARE(received, 3);
        const QString folder = sharing.receivedFolder();
        const QString fileA = QStringLiteral("Synthetic Singers - Song A.mp3");
        QTRY_VERIFY_WITH_TIMEOUT(library.findSongByMp3Path(folder, fileA) > 0, kWait);
        const qint64 idA = library.findSongByMp3Path(folder, fileA);
        const QString mp3A = QDir(folder).filePath(fileA);
        const QString cdgA = QDir(folder).filePath(QStringLiteral("Synthetic Singers - Song A.cdg"));
        const QString identityA = contentIdentity(mp3A, cdgA);
        QVERIFY(keyTempo.store(identityA, SongSettings{-2, 95}, SongPair{mp3A, cdgA}));
        PlaylistEntry inPlaylist;
        inPlaylist.songId = idA;
        inPlaylist.rootPath = folder;
        inPlaylist.mp3RelPath = fileA;

        // Changed on this computer; then A corrected and B new on the Mac.
        {
            QFile changed(QDir(folder).filePath(QStringLiteral("Synthetic Singers - Song C.cdg")));
            QVERIFY(changed.open(QIODevice::Append));
            changed.write("changed here");
        }
        maker::KaraokeProject project;
        QVERIFY(maker::loadProject(songA.projectPath, &project, nullptr));
        shiftFirstLine(project, 200);
        QString error;
        QVERIFY2(maker::updateSavedSong(project, songA.projectPath, &error), qPrintable(error));
        QCOMPARE(pushNow(server, mac, songA.projectPath).revision, 2);
        QVERIFY(pushNow(server, mac, songB.projectPath).confirmed);

        bool active = false;
        bool answer = false;
        QStringList asked;
        ReceiveSongsDialog::Context context;
        context.sharing = &sharing;
        context.songActive = [&active] { return active; };
        context.confirm = [&](const QString& text) {
            asked << text;
            return answer;
        };
        ReceiveSongsDialog dialog(context);
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.working(), kWait);
        QTreeWidget* list = dialog.songList();
        QCOMPARE(list->topLevelItemCount(), 3);  // D is already here: not listed
        QCOMPARE(row(list, QStringLiteral("Song B"))->text(1), QStringLiteral("New"));
        QCOMPARE(row(list, QStringLiteral("Song B"))->checkState(0), Qt::Checked);
        QCOMPARE(row(list, QStringLiteral("Song A"))->text(1), QStringLiteral("Updated"));
        QCOMPARE(row(list, QStringLiteral("Song A"))->checkState(0), Qt::Checked);
        QCOMPARE(row(list, QStringLiteral("Song C"))->text(1), QStringLiteral("Changed on this computer"));
        QCOMPARE(row(list, QStringLiteral("Song C"))->checkState(0), Qt::Unchecked);
        QVERIFY(dialog.downloadButton()->isEnabled());

        active = true;
        dialog.downloadButton()->click();
        QCOMPARE(dialog.messageLabel()->text(), QStringLiteral("Please stop the song first, then press Download."));
        QVERIFY(!dialog.working());
        active = false;

        dialog.downloadButton()->click();
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.working(), kWait);
        QCOMPARE(dialog.messageLabel()->text(), QStringLiteral("1 new song and 1 updated song are in your library."));
        QVERIFY(asked.isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(library.findSongByMp3Path(folder, QStringLiteral("Synthetic Singers - Song B.mp3")) > 0,
                                 kWait);
        // A updated in place: same file, its playlist entry still plays it,
        // and its Key/Tempo came along to the new content.
        const QString identityA2 = contentIdentity(mp3A, cdgA);
        QVERIFY(identityA2 != identityA);
        QCOMPARE(keyTempo.settingsFor(identityA2), (SongSettings{-2, 95}));
        QTRY_VERIFY_WITH_TIMEOUT(bool(library.resolvePlaylistSong(inPlaylist)), kWait);

        // C only with a yes.
        row(list, QStringLiteral("Song C"))->setCheckState(0, Qt::Checked);
        dialog.downloadButton()->click();
        QCOMPARE(asked.size(), 1);
        QVERIFY(asked.first().contains(QStringLiteral("Song C")));
        QVERIFY(!dialog.working());
        answer = true;
        dialog.downloadButton()->click();
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.working(), kWait);
        QCOMPARE(dialog.messageLabel()->text(), QStringLiteral("0 new songs and 1 updated song are in your library."));
        QVERIFY(library.stopScanner(10000));
    }

    void mainWindowButtonAndStartUpCount()
    {
        QTemporaryDir temporary;
        FakeS3 server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        const QString mac = temporary.filePath(QStringLiteral("mac"));
        const QString makerSongs = QDir(mac).filePath(QStringLiteral("My Karaoke Songs"));
        QVERIFY(pushNow(server, mac, makeSong(mac, makerSongs, QStringLiteral("One"),
                                              QStringLiteral("eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee"), 'e').projectPath).confirmed);
        QVERIFY(pushNow(server, mac, makeSong(mac, makerSongs, QStringLiteral("Two"),
                                              QStringLiteral("ffffffffffffffffffffffffffffffff"), 'f').projectPath).confirmed);

        KaraokePlayer player;
        SongSettingsStore store(temporary.filePath(QStringLiteral("song-settings.json")));
        AppPreferences preferences;
        MainWindow window(&player, &store, nullptr, nullptr, &preferences);
        window.setShowErrorDialogs(false);
        QVERIFY(window.checkSongsButton()->isHidden());  // no Song Sharing

        SongSharing sender(setupFor(storeFor(server, true), temporary.filePath(QStringLiteral("sender"))));
        window.setSongSharing(&sender);
        QVERIFY(window.checkSongsButton()->isHidden());  // the computer that sends

        SongSharing receiver(setupFor(storeFor(server, false), temporary.filePath(QStringLiteral("receiver"))));
        window.setSongSharing(&receiver);
        QVERIFY(!window.checkSongsButton()->isHidden());
        QCOMPARE(window.checkSongsButton()->text(), QStringLiteral("Check for New Songs"));

        preferences.setFlag(pref::CheckForSongs, false);
        window.scheduleSongCheck(0);
        QTest::qWait(500);
        QVERIFY(!receiver.busy());
        QCOMPARE(window.checkSongsButton()->text(), QStringLiteral("Check for New Songs"));

        preferences.setFlag(pref::CheckForSongs, true);
        window.scheduleSongCheck(0);
        QTRY_COMPARE_WITH_TIMEOUT(window.checkSongsButton()->text(), QStringLiteral("New Songs (2)"), kWait);
        QVERIFY(window.findChildren<ReceiveSongsDialog*>().isEmpty());  // nothing opens by itself

        ReceiveSongsDialog* dialog = window.openReceiveSongs();
        QVERIFY(dialog);
        QTRY_VERIFY_WITH_TIMEOUT(!dialog->working(), kWait);
        QCOMPARE(dialog->songList()->topLevelItemCount(), 2);
        dialog->close();

        QVERIFY(receiver.disconnect(nullptr));
        QVERIFY(window.checkSongsButton()->isHidden());
    }
};

QTEST_MAIN(TestSongSharing)
#include "tst_songsharing.moc"
