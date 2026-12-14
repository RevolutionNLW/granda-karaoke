#include "FakeS3.h"
#include "TestMedia.h"

#include "SongSettings.h"
#include "library/ContentIdentity.h"
#include "library/UserStateStore.h"
#include "maker/KaraokeProject.h"
#include "maker/SongLyrics.h"
#include "maker/SongSaver.h"
#include "platform/EcdsaSignature.h"
#include "songs/SigV4.h"
#include "songs/SongDelivery.h"
#include "songs/SongManifest.h"

#include "cdg/CdgDecoder.h"
#include "lyrics/ModernLyrics.h"
#include "maker/KaraokeExport.h"

#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QDir>
#include <QDirIterator>
#include <QJsonDocument>
#include <QJsonObject>
#include <QHostAddress>
#include <QMessageAuthenticationCode>
#include <QProcess>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>

#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <memory>

using namespace songs;
using namespace fakes3;

namespace {

const QString kSongId = QStringLiteral("0123456789abcdef0123456789abcdef");

template <typename Function>
auto runWhileServing(Function function)
{
    auto future = std::async(std::launch::async, std::move(function));
    QDeadlineTimer deadline(60000);
    while (future.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready
           && !deadline.hasExpired()) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 25);
        QTest::qWait(5);
    }
    if (future.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
        qFatal("delivery operation timed out");
    return future.get();
}

const QByteArray kIndexObject = "/bucket/fks-songs/index.signed.json";

QByteArray objectKey(int revision, const char* name)
{
    return "/bucket/fks-songs/songs/" + kSongId.toLatin1() + "/r" + QByteArray::number(revision) + '/' + name;
}

Index serverIndex(const FakeS3& server)
{
    const auto bytes = openSignedIndex(server.objects.value(kIndexObject), kPublic);
    if (!bytes)
        qFatal("the fake server has no valid signed index");
    return *readIndex(*bytes);
}

QByteArray signedIndex(const Index& index)
{
    const QByteArray bytes = writeIndex(index);
    return writeSignedIndex(bytes, ecdsa::signP256Sha256(kPrivate, kPublic, bytes));
}

QByteArray fileBytes(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

int filesIn(const QString& folder, const QString& pattern = QStringLiteral("*"))
{
    return int(QDir(folder).entryList({pattern}, QDir::Files).size());
}

// The Mac (read-write token, private signing key) and the laptop (read-only
// token, public key only) with their own data folders, against one server.
struct Rig {
    QTemporaryDir temporary;
    FakeS3 server;
    DeliveryConfig mac;
    DeliveryConfig laptop;
    QString originalMusic;  // stands in for the existing music collection

    Rig()
    {
        if (!temporary.isValid() || !server.listen(QHostAddress::LocalHost))
            qFatal("test rig could not start");
        auto tick = std::make_shared<std::atomic<int>>(0);
        DeliveryConfig base;
        base.connection.endpoint = QUrl(QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort()));
        base.connection.bucket = QStringLiteral("bucket");
        base.connection.signingPublicKey = kPublic;
        base.allowLocalHttp = true;
        base.timeoutMs = 15000;
        base.clock = [tick] {
            return QDateTime::fromString(QStringLiteral("2026-12-13T12:00:00Z"), Qt::ISODate)
                .addSecs(tick->fetch_add(1));
        };
        mac = base;
        mac.connection.accessKeyId = QString::fromLatin1(server.access);
        mac.connection.secretAccessKey = QString::fromLatin1(server.secret);
        mac.connection.signingPrivateKey = kPrivate;
        mac.dataFolder = temporary.filePath(QStringLiteral("mac-data"));
        mac.libraryFolder = temporary.filePath(QStringLiteral("mac-received"));
        laptop = base;
        laptop.connection.accessKeyId = QString::fromLatin1(server.readAccess);
        laptop.connection.secretAccessKey = QString::fromLatin1(server.readSecret);
        laptop.dataFolder = temporary.filePath(QStringLiteral("laptop-data"));
        laptop.libraryFolder = temporary.filePath(QStringLiteral("Karaoke Songs Received"));
        laptop.songSettingsPath = temporary.filePath(QStringLiteral("laptop-data/song-settings.json"));
        laptop.userStatePath = temporary.filePath(QStringLiteral("laptop-data/user-state.sqlite"));
        originalMusic = temporary.filePath(QStringLiteral("Original Music"));
        laptop.existingLibraryRoots = {originalMusic};
        QDir().mkpath(originalMusic);
        QFile mp3(QDir(originalMusic).filePath(QStringLiteral("Synthetic Singers - Delivery Test.mp3")));
        QFile cdg(QDir(originalMusic).filePath(QStringLiteral("Synthetic Singers - Delivery Test.cdg")));
        if (!mp3.open(QIODevice::WriteOnly) || mp3.write("original mp3 bytes") != 18
            || !cdg.open(QIODevice::WriteOnly) || cdg.write("original cdg bytes") != 18)
            qFatal("original music stand-in could not be written");
    }

    // Every file in the original collection, with its bytes and time.
    QStringList originalState() const
    {
        QStringList state;
        for (const QFileInfo& info : QDir(originalMusic).entryInfoList(QDir::Files, QDir::Name))
            state << info.fileName() + QLatin1Char(' ') + QString::fromLatin1(sha256(fileBytes(info.filePath())).toHex())
                    + QLatin1Char(' ') + QString::number(info.lastModified().toMSecsSinceEpoch());
        return state;
    }

    PushResult push(const QString& projectPath)
    {
        const DeliveryConfig config = mac;
        return runWhileServing([=] { return SongDelivery(config).pushProject(projectPath); });
    }
    CheckResult check()
    {
        const DeliveryConfig config = laptop;
        return runWhileServing([=] { return SongDelivery(config).check(); });
    }
    InstallResult install(bool replaceChangedHere = false)
    {
        const DeliveryConfig config = laptop;
        return runWhileServing([=] {
            return SongDelivery(config).downloadAndInstall(kSongId, replaceChangedHere);
        });
    }
};

maker::SavedSong makeSavedSong(const QString& root)
{
    const QString music = QDir(root).filePath(QStringLiteral("input.mp3"));
    if (!testmedia::writeMp3(music, 6000))
        qFatal("synthetic MP3 could not be made");
    maker::KaraokeProject project;
    project.lyrics.title = QStringLiteral("Delivery Test");
    project.lyrics.artist = QStringLiteral("Synthetic Singers");
    project.lyrics.durationMs = 6000;
    project.lyrics.lines = maker::linesFromText(QStringLiteral("one line\nanother line"));
    project.lyrics.lines[0].startMs = 1000;
    project.lyrics.lines[0].endMs = 2500;
    project.lyrics.lines[1].startMs = 3000;
    project.lyrics.lines[1].endMs = 5000;
    project.sourceSha256 = QByteArray(32, '\x42');
    project.created = QDateTime::fromString(QStringLiteral("2026-12-13T10:00:00Z"), Qt::ISODate);
    project.songId = kSongId;
    maker::SavedSong saved;
    QString error;
    if (!maker::saveNewSong(project, music, QDir(root).filePath(QStringLiteral("maker-songs")),
                            &saved, &error))
        qFatal("saved song could not be made: %s", qPrintable(error));
    return saved;
}

} // namespace

class TestSongDelivery : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { gst_init(nullptr, nullptr); }

    void sigV4PublishedAndIndependentVectors()
    {
        const QDateTime when = QDateTime::fromString(QStringLiteral("2015-08-30T12:36:00Z"), Qt::ISODate);
        const sigv4::Credentials credentials{QStringLiteral("AKIDEXAMPLE"),
            QStringLiteral("wJalrXUtnFEMI/K7MDENG+bPxRfiCYEXAMPLEKEY")};
        const auto vanilla = sigv4::sign("GET", "/", {{"host", "example.amazonaws.com"}}, {},
                                         credentials, QStringLiteral("us-east-1"),
                                         QStringLiteral("service"), when, false);
        QCOMPARE(vanilla.signature,
                 QByteArray("5fa00fa31553b73ebf1942676e86291e8372ff2a2260956d9b8aae1d763fbf31"));
        const auto put = sigv4::sign("PUT", "/test-bucket/fks-songs/test.bin",
                                     {{"host", "example.r2.cloudflarestorage.com"}},
                                     "hello from FKS\n", credentials, QStringLiteral("auto"),
                                     QStringLiteral("s3"), when, true);
        QProcess python;
        python.start(QStringLiteral("python3"), {QStringLiteral(FKS_SIGV4_REFERENCE)});
        QVERIFY(python.waitForFinished(10000));
        QCOMPARE(python.exitCode(), 0);
        // Python on Windows ends its lines with CR LF.
        const QList<QByteArray> lines = python.readAllStandardOutput().trimmed().split('\n');
        QCOMPARE(lines.size(), 2);
        QCOMPARE(lines.at(0).trimmed(), vanilla.signature);
        QCOMPARE(lines.at(1).trimmed(), put.signature);
    }

    void manifestsAreCanonicalAndStrict()
    {
        SongManifest song{kSongId, 2, QStringLiteral("Title"),
                          QStringLiteral("Artist"), QStringLiteral("F#m"), 12345,
                          QStringLiteral("cdg"),
                          QDateTime::fromString(QStringLiteral("2026-12-13T12:00:00Z"), Qt::ISODate),
                          {{QStringLiteral("song.mp3"), QStringLiteral("audio"), 4, sha256("mp3x")},
                           {QStringLiteral("song.cdg"), QStringLiteral("cdg"), 4, sha256("cdgx")}}};
        const QByteArray json = writeSongManifest(song);
        QVERIFY(json.endsWith('\n'));
        QVERIFY(readSongManifest(json));
        QByteArray bad = json;
        bad.replace("song.mp3", "other.mp3");
        QVERIFY(!readSongManifest(bad));
    }

    void signedIndexEnvelopeIsStrict()
    {
        Index index;
        index.generation = 3;
        index.updated = QDateTime::fromString(QStringLiteral("2026-12-13T12:00:00Z"), Qt::ISODate);
        const QByteArray envelope = signedIndex(index);
        const auto opened = openSignedIndex(envelope, kPublic);
        QVERIFY(opened);
        QCOMPARE(readIndex(*opened)->generation, quint64(3));
        // The index changed after signing: refused.
        Index other = index;
        other.generation = 4;
        QJsonObject tampered = QJsonDocument::fromJson(envelope).object();
        tampered.insert(QStringLiteral("index"), QString::fromLatin1(writeIndex(other).toBase64()));
        QString why;
        QVERIFY(!openSignedIndex(QJsonDocument(tampered).toJson(QJsonDocument::Compact) + '\n', kPublic, &why));
        QVERIFY2(why.contains(QStringLiteral("not signed")), qPrintable(why));
        QVERIFY(!openSignedIndex("not json", kPublic));
        // Exactly the written form: no other field, no field twice, no
        // other spacing.
        QJsonObject extra = QJsonDocument::fromJson(envelope).object();
        extra.insert(QStringLiteral("note"), QStringLiteral("x"));
        QVERIFY(!openSignedIndex(QJsonDocument(extra).toJson(QJsonDocument::Compact) + '\n', kPublic));
        QByteArray twice = envelope;
        twice.replace("{\"format\":1,", "{\"format\":1,\"format\":1,");
        QVERIFY(twice != envelope);
        QVERIFY(!openSignedIndex(twice, kPublic));
        QVERIFY(!openSignedIndex(QJsonDocument::fromJson(envelope).toJson(QJsonDocument::Indented), kPublic));
        QVERIFY(!openSignedIndex(envelope, QByteArray(65, '\x04')));
    }

    // Mac push -> laptop download -> corrected lyrics, changed key and a
    // revised instrumental pushed and installed as updates of one song.
    void pushDownloadAndUpdatesEndToEnd()
    {
        Rig rig;
        const maker::SavedSong saved = makeSavedSong(rig.temporary.path());
        const QString source = rig.temporary.filePath(QStringLiteral("input.mp3"));
        const QByteArray sourceBytes = fileBytes(source);
        const QDateTime sourceTime = QFileInfo(source).lastModified();
        const QStringList original = rig.originalState();

        const PushResult first = rig.push(saved.projectPath);
        QVERIFY2(first.confirmed, qPrintable(first.message));
        QVERIFY(!first.alreadyUpToDate);
        QCOMPARE(first.revision, 1);
        // Only the finished playback files and their description go up.
        QStringList uploaded;
        for (auto it = rig.server.objects.cbegin(); it != rig.server.objects.cend(); ++it)
            uploaded << QString::fromLatin1(it.key());
        uploaded.sort();
        QCOMPARE(uploaded, (QStringList{QString::fromLatin1(kIndexObject),
                                        QString::fromLatin1(objectKey(1, "song.cdg")),
                                        QString::fromLatin1(objectKey(1, "song.fkslyrics")),
                                        QString::fromLatin1(objectKey(1, "song.json")),
                                        QString::fromLatin1(objectKey(1, "song.mp3"))}));
        QVERIFY(QFileInfo::exists(QDir(rig.mac.dataFolder).filePath(QStringLiteral("maker/pushed-songs.json"))));
        const auto description = readSongManifest(rig.server.objects.value(objectKey(1, "song.json")));
        QVERIFY(description);
        QCOMPARE(description->title, QStringLiteral("Delivery Test"));
        QCOMPARE(description->artist, QStringLiteral("Synthetic Singers"));
        QCOMPARE(description->lyricsMode, QStringLiteral("modern"));
        QVERIFY(description->durationMs > 6000);

        const int objectCount = rig.server.objects.size();
        const PushResult again = rig.push(saved.projectPath);
        QVERIFY2(again.confirmed && again.alreadyUpToDate, qPrintable(again.message));
        QCOMPARE(again.revision, 1);
        QCOMPARE(rig.server.objects.size(), objectCount);
        QCOMPARE(serverIndex(rig.server).generation, quint64(1));

        // The laptop: a new song, installed, then up to date; again is a no-op.
        CheckResult available = rig.check();
        QVERIFY2(available.ok, qPrintable(available.message));
        QCOMPARE(available.songs.size(), 1);
        QCOMPARE(available.songs.first().status, LocalStatus::New);
        const InstallResult installed = rig.install();
        QVERIFY2(installed.installed, qPrintable(installed.message));
        const QString mp3 = installed.mp3Path;
        const QString cdg = QDir(rig.laptop.libraryFolder).filePath(QFileInfo(mp3).completeBaseName() + QStringLiteral(".cdg"));
        const QString modern = QDir(rig.laptop.libraryFolder).filePath(QFileInfo(mp3).completeBaseName() + QStringLiteral(".fkslyrics"));
        QVERIFY(QFileInfo::exists(cdg));
        QVERIFY(QFileInfo::exists(modern));
        QCOMPARE(rig.check().songs.first().status, LocalStatus::UpToDate);
        QVERIFY(rig.install().installed);
        QCOMPARE(filesIn(rig.laptop.libraryFolder), 3);
        QVERIFY(!QFileInfo::exists(QDir(rig.laptop.dataFolder).filePath(QStringLiteral("song-sharing/downloading/%1-r1").arg(kSongId))));

        // Key/Tempo and play history on the installed song.
        const QString identity1 = contentIdentity(mp3, cdg);
        QVERIFY(!identity1.isEmpty());
        {
            SongSettingsStore settings(rig.laptop.songSettingsPath);
            QVERIFY(settings.store(identity1, SongSettings{2, 112}, SongPair{mp3, cdg}));
        }
        {
            UserStateStore history(rig.laptop.userStatePath);
            QString error;
            QVERIFY2(history.open(&error), qPrintable(error));
            QVERIFY2(history.recordPlay(PlayHistoryEntry{identity1, 0, 0, rig.laptop.libraryFolder,
                                                         QFileInfo(mp3).fileName(), QFileInfo(mp3).size(),
                                                         QFileInfo(cdg).size()}, 123456, nullptr, &error),
                     qPrintable(error));
        }

        // Revision 2: corrected lyrics (and a corrected title).
        maker::SavedSong current;
        QString error;
        QVERIFY2(maker::editSavedSongDetails(saved.projectPath,
                     maker::SongDetails{QStringLiteral("Delivery Test Renamed"),
                                        QStringLiteral("Synthetic Singers"), 7},
                     &current, &error), qPrintable(error));
        maker::KaraokeProject project;
        QVERIFY2(maker::loadProject(current.projectPath, &project, &error), qPrintable(error));
        project.lyrics.lines[0].startMs += 200;
        project.lyrics.lines[0].endMs += 200;
        for (maker::TimedWord& word : project.lyrics.lines[0].words) {
            if (word.startMs >= 0)
                word.startMs += 200;
            if (word.endMs >= 0)
                word.endMs += 200;
        }
        QVERIFY2(maker::updateSavedSong(project, current.projectPath, &error), qPrintable(error));
        const PushResult second = rig.push(current.projectPath);
        QVERIFY2(second.confirmed, qPrintable(second.message));
        QCOMPARE(second.revision, 2);
        available = rig.check();
        QCOMPARE(available.songs.size(), 1);
        QCOMPARE(available.songs.first().status, LocalStatus::Updated);
        QCOMPARE(available.songs.first().remote.title, QStringLiteral("Delivery Test Renamed"));
        const QByteArray modern1 = fileBytes(modern);
        const InstallResult update2 = rig.install();
        QVERIFY2(update2.installed, qPrintable(update2.message));
        QCOMPARE(update2.mp3Path, mp3); // the title changed; the file (and playlists) did not
        QVERIFY(fileBytes(modern) != modern1);
        const QString identity2 = contentIdentity(mp3, cdg);
        QVERIFY(identity2 != identity1);

        // Revision 3: a changed original key.
        QVERIFY2(maker::editSavedSongDetails(current.projectPath,
                     maker::SongDetails{QStringLiteral("Delivery Test Renamed"),
                                        QStringLiteral("Synthetic Singers"), 9},
                     &current, &error), qPrintable(error));
        const PushResult third = rig.push(current.projectPath);
        QVERIFY2(third.confirmed, qPrintable(third.message));
        QCOMPARE(third.revision, 3);
        available = rig.check();
        QCOMPARE(available.songs.first().status, LocalStatus::Updated);
        QVERIFY(available.songs.first().remote.originalKey != description->originalKey);
        const InstallResult update3 = rig.install();
        QVERIFY2(update3.installed, qPrintable(update3.message));
        QCOMPARE(update3.mp3Path, mp3);

        // Revision 4: a revised instrumental.
        const QString remade = rig.temporary.filePath(QStringLiteral("remade.mp3"));
        QVERIFY(testmedia::writeMp3(remade, 5990));
        QVERIFY2(maker::loadProject(current.projectPath, &project, &error), qPrintable(error));
        QVERIFY2(maker::updateSavedSong(project, current.projectPath, &error, remade), qPrintable(error));
        const QByteArray mp3Before = fileBytes(mp3);
        const PushResult fourth = rig.push(current.projectPath);
        QVERIFY2(fourth.confirmed, qPrintable(fourth.message));
        QCOMPARE(fourth.revision, 4);
        const InstallResult update4 = rig.install();
        QVERIFY2(update4.installed, qPrintable(update4.message));
        QCOMPARE(update4.mp3Path, mp3);
        QVERIFY(fileBytes(mp3) != mp3Before);
        QCOMPARE(rig.check().songs.first().status, LocalStatus::UpToDate);
        QCOMPARE(filesIn(rig.laptop.libraryFolder), 3); // never a duplicate
        QCOMPARE(serverIndex(rig.server).songs.size(), 1);

        // Key/Tempo and play history followed every update.
        const QString identity4 = contentIdentity(mp3, cdg);
        {
            SongSettingsStore settings(rig.laptop.songSettingsPath);
            QCOMPARE(settings.settingsFor(identity1), (SongSettings{2, 112}));
            QCOMPARE(settings.settingsFor(identity4), (SongSettings{2, 112}));
        }
        {
            UserStateStore history(rig.laptop.userStatePath);
            QVERIFY2(history.open(&error), qPrintable(error));
            QCOMPARE(history.playHistoryFor(identity4).playCount, 1);
        }
        // Each replaced revision was kept for recovery.
        const QDir replaced(QDir(rig.laptop.dataFolder).filePath(QStringLiteral("song-sharing/replaced")));
        QCOMPARE(replaced.entryList(QDir::Dirs | QDir::NoDotAndDotDot).size(), 3);

        // Offline: with the server gone, the installed song is complete and valid.
        rig.server.close();
        const QByteArray playable = fileBytes(mp3);
        QVERIFY(maker::mp3DurationMs(maker::mp3Audio(playable)) > 5000);
        const QByteArray graphics = fileBytes(cdg);
        cdg::CdgDecoder decoder;
        decoder.setData(std::vector<std::uint8_t>(graphics.begin(), graphics.end()));
        QVERIFY(decoder.graphicsPacketCount() > 0);
        QByteArray lyricsBytes;
        lyrics::ModernLyrics lyricsParsed;
        QString why;
        QVERIFY2(lyrics::readSidecar(modern, &lyricsBytes, &why) && lyrics::parse(lyricsBytes, &lyricsParsed, &why),
                 qPrintable(why));
        QCOMPARE(lyricsParsed.audioSha256, sha256(maker::mp3Audio(playable)));

        // Nothing of the original music or the Song Maker source was touched.
        QCOMPARE(rig.originalState(), original);
        QCOMPARE(fileBytes(source), sourceBytes);
        QCOMPARE(QFileInfo(source).lastModified(), sourceTime);
    }

    void changedHereIsNeverReplacedSilently()
    {
        Rig rig;
        const maker::SavedSong saved = makeSavedSong(rig.temporary.path());
        QVERIFY(rig.push(saved.projectPath).confirmed);
        const InstallResult installed = rig.install();
        QVERIFY2(installed.installed, qPrintable(installed.message));
        const QString cdg = QDir(rig.laptop.libraryFolder).filePath(QFileInfo(installed.mp3Path).completeBaseName() + QStringLiteral(".cdg"));
        QFile changed(cdg);
        QVERIFY(changed.open(QIODevice::Append));
        QCOMPARE(changed.write("changed here"), qint64(12));
        changed.close();
        const QByteArray changedBytes = fileBytes(cdg);

        maker::SavedSong current;
        QString error;
        QVERIFY2(maker::renameSavedSong(saved.projectPath, QStringLiteral("Delivery Test Two"),
                                        QStringLiteral("Synthetic Singers"), &current, &error), qPrintable(error));
        QVERIFY(rig.push(current.projectPath).confirmed);
        QCOMPARE(rig.check().songs.first().status, LocalStatus::ChangedHere);
        const InstallResult refused = rig.install();
        QVERIFY(!refused.installed);
        QVERIFY(refused.message.contains(QStringLiteral("explicit permission")));
        QCOMPARE(fileBytes(cdg), changedBytes);

        // With explicit permission the change is replaced and kept for recovery.
        const InstallResult replacedNow = rig.install(true);
        QVERIFY2(replacedNow.installed, qPrintable(replacedNow.message));
        QVERIFY(fileBytes(cdg) != changedBytes);
        QCOMPARE(rig.check().songs.first().status, LocalStatus::UpToDate);
        bool kept = false;
        QDirIterator recovery(QDir(rig.laptop.dataFolder).filePath(QStringLiteral("song-sharing/replaced")),
                              {QStringLiteral("*.cdg")}, QDir::Files, QDirIterator::Subdirectories);
        while (recovery.hasNext())
            kept = kept || fileBytes(recovery.next()) == changedBytes;
        QVERIFY(kept);
    }

    void failedPushesAreRetryableAndNeverFalselyConfirmed()
    {
        Rig rig;
        const maker::SavedSong saved = makeSavedSong(rig.temporary.path());
        const QString record = QDir(rig.mac.dataFolder).filePath(QStringLiteral("maker/pushed-songs.json"));

        // A file upload fails: nothing is published or recorded.
        rig.server.fault = [](const QByteArray& method, const QByteArray& key) {
            return method == "PUT" && key.endsWith("/song.cdg") ? 500 : 0;
        };
        PushResult result = rig.push(saved.projectPath);
        QVERIFY(!result.confirmed);
        QVERIFY(!rig.server.objects.contains(kIndexObject));
        QVERIFY(!QFileInfo::exists(record));

        // The index upload is cut off.
        rig.server.fault = [](const QByteArray& method, const QByteArray& key) {
            return method == "PUT" && key == kIndexObject ? -1 : 0;
        };
        result = rig.push(saved.projectPath);
        QVERIFY(!result.confirmed);
        QVERIFY(!rig.server.objects.contains(kIndexObject));
        QVERIFY(!QFileInfo::exists(record));

        // The read-back after publishing fails: not confirmed, even though
        // the index did reach the server.
        auto indexGets = std::make_shared<int>(0);
        rig.server.fault = [indexGets](const QByteArray& method, const QByteArray& key) {
            return method == "GET" && key == kIndexObject && ++*indexGets == 2 ? 500 : 0;
        };
        result = rig.push(saved.projectPath);
        QVERIFY(!result.confirmed);
        QVERIFY(rig.server.objects.contains(kIndexObject));
        QVERIFY(!QFileInfo::exists(record));

        // Retried with the server working: confirmed, one song, revision 1.
        rig.server.fault = {};
        result = rig.push(saved.projectPath);
        QVERIFY2(result.confirmed, qPrintable(result.message));
        QCOMPARE(result.revision, 1);
        QCOMPARE(serverIndex(rig.server).songs.size(), 1);
        QCOMPARE(serverIndex(rig.server).generation, quint64(1));

        // Someone else changed the index at the same moment (412): retried.
        maker::SavedSong current;
        QString error;
        QVERIFY2(maker::renameSavedSong(saved.projectPath, QStringLiteral("Delivery Test Two"),
                                        QStringLiteral("Synthetic Singers"), &current, &error), qPrintable(error));
        auto indexPuts = std::make_shared<int>(0);
        rig.server.fault = [indexPuts](const QByteArray& method, const QByteArray& key) {
            return method == "PUT" && key == kIndexObject && ++*indexPuts == 1 ? 412 : 0;
        };
        result = rig.push(current.projectPath);
        QVERIFY2(result.confirmed, qPrintable(result.message));
        QCOMPARE(result.revision, 2);
        QCOMPARE(*indexPuts, 2);
        QCOMPARE(serverIndex(rig.server).songs.size(), 1);
        QVERIFY(QFileInfo::exists(record));

        // The laptop's read-only token cannot publish anything.
        rig.server.fault = {};
        const auto objects = rig.server.objects;
        maker::SavedSong third;
        QVERIFY2(maker::renameSavedSong(current.projectPath, QStringLiteral("Delivery Test Three"),
                                        QStringLiteral("Synthetic Singers"), &third, &error), qPrintable(error));
        DeliveryConfig readOnly = rig.laptop;
        readOnly.connection.signingPrivateKey = kPrivate;
        readOnly.dataFolder = rig.temporary.filePath(QStringLiteral("read-only-data"));
        const QString thirdPath = third.projectPath;
        result = runWhileServing([=] { return SongDelivery(readOnly).pushProject(thirdPath); });
        QVERIFY(!result.confirmed);
        QVERIFY2(result.message.contains(QStringLiteral("refused these credentials")), qPrintable(result.message));
        QCOMPARE(rig.server.objects, objects);
    }

    void interruptedAndDamagedDownloadsInstallNothing()
    {
        Rig rig;
        const maker::SavedSong saved = makeSavedSong(rig.temporary.path());
        QVERIFY(rig.push(saved.projectPath).confirmed);
        const QString downloading = QDir(rig.laptop.dataFolder).filePath(QStringLiteral("song-sharing/downloading"));

        // Cut off half-way through the MP3.
        rig.server.fault = [](const QByteArray& method, const QByteArray& key) {
            return method == "GET" && key.endsWith("/song.mp3") ? -1 : 0;
        };
        InstallResult result = rig.install();
        QVERIFY(!result.installed);
        QCOMPARE(filesIn(rig.laptop.libraryFolder), 0);
        QCOMPARE(filesIn(downloading + QStringLiteral("/%1-r1").arg(kSongId)), 0);
        QCOMPARE(rig.check().songs.first().status, LocalStatus::New);

        // A damaged object on the server.
        rig.server.fault = {};
        const QByteArray goodCdg = rig.server.objects.value(objectKey(1, "song.cdg"));
        QByteArray badCdg = goodCdg;
        badCdg[100] = char(badCdg.at(100) ^ 0x55);
        rig.server.objects[objectKey(1, "song.cdg")] = badCdg;
        result = rig.install();
        QVERIFY(!result.installed);
        QVERIFY(result.message.contains(QStringLiteral("song.cdg")));
        QCOMPARE(filesIn(rig.laptop.libraryFolder), 0);

        // Retried once the server is right: installed.
        rig.server.objects[objectKey(1, "song.cdg")] = goodCdg;
        result = rig.install();
        QVERIFY2(result.installed, qPrintable(result.message));
        const QString mp3 = result.mp3Path;
        const QByteArray installedMp3 = fileBytes(mp3);

        // An interrupted update leaves the installed song exactly as it was.
        maker::SavedSong current;
        QString error;
        QVERIFY2(maker::renameSavedSong(saved.projectPath, QStringLiteral("Delivery Test Two"),
                                        QStringLiteral("Synthetic Singers"), &current, &error), qPrintable(error));
        QVERIFY(rig.push(current.projectPath).confirmed);
        rig.server.fault = [](const QByteArray& method, const QByteArray& key) {
            return method == "GET" && key.endsWith("/r2/song.mp3") ? -1 : 0;
        };
        result = rig.install();
        QVERIFY(!result.installed);
        QCOMPARE(fileBytes(mp3), installedMp3);
        QCOMPARE(filesIn(rig.laptop.libraryFolder), 3);
        QCOMPARE(rig.check().songs.first().status, LocalStatus::Updated);
        rig.server.fault = {};
        result = rig.install();
        QVERIFY2(result.installed, qPrintable(result.message));
        QCOMPARE(result.mp3Path, mp3);
        QVERIFY(fileBytes(mp3) != installedMp3);
    }

    void rollbackRemovalAndTamperingAreSafe()
    {
        Rig rig;
        const maker::SavedSong saved = makeSavedSong(rig.temporary.path());
        QVERIFY(rig.push(saved.projectPath).confirmed);
        const QByteArray generation1 = rig.server.objects.value(kIndexObject);
        const InstallResult installed = rig.install();
        QVERIFY2(installed.installed, qPrintable(installed.message));
        maker::SavedSong current;
        QString error;
        QVERIFY2(maker::renameSavedSong(saved.projectPath, QStringLiteral("Delivery Test Two"),
                                        QStringLiteral("Synthetic Singers"), &current, &error), qPrintable(error));
        QVERIFY(rig.push(current.projectPath).confirmed);
        QVERIFY(rig.check().ok); // generation 2 is now known on the laptop

        // An older (validly signed) index is refused.
        const QByteArray generation2 = rig.server.objects.value(kIndexObject);
        rig.server.objects[kIndexObject] = generation1;
        CheckResult checked = rig.check();
        QVERIFY(!checked.ok);
        QVERIFY2(checked.message.contains(QStringLiteral("older")), qPrintable(checked.message));
        QVERIFY(!rig.install().installed);

        // A tampered index is refused.
        Index index = serverIndex(rig.server);
        index.generation = 7;
        QJsonObject tampered = QJsonDocument::fromJson(generation2).object();
        tampered.insert(QStringLiteral("index"), QString::fromLatin1(writeIndex(index).toBase64()));
        rig.server.objects[kIndexObject] = QJsonDocument(tampered).toJson(QJsonDocument::Compact) + '\n';
        checked = rig.check();
        QVERIFY(!checked.ok);
        QVERIFY2(checked.message.contains(QStringLiteral("not signed")), qPrintable(checked.message));

        // The song is taken off the server: it stays installed here.
        rig.server.objects[kIndexObject] = generation2;
        index = serverIndex(rig.server);
        index.generation = 3;
        index.songs.clear();
        rig.server.objects[kIndexObject] = signedIndex(index);
        checked = rig.check();
        QVERIFY2(checked.ok, qPrintable(checked.message));
        QVERIFY(checked.songs.isEmpty());
        QVERIFY(QFileInfo::exists(installed.mp3Path));
        QCOMPARE(filesIn(rig.laptop.libraryFolder), 3);
    }

    // Every revision object is written once: a push that finds revision 1
    // already used by something else (another push of the song that met
    // this one) takes the next number and never spoils the other's files.
    void twoPushesOfOneSongNeverSpoilEachOther()
    {
        Rig rig;
        const maker::SavedSong saved = makeSavedSong(rig.temporary.path());
        rig.server.objects[objectKey(1, "song.mp3")] = "another push's bytes";
        const PushResult result = rig.push(saved.projectPath);
        QVERIFY2(result.confirmed, qPrintable(result.message));
        QCOMPARE(result.revision, 2);
        QCOMPARE(rig.server.objects.value(objectKey(1, "song.mp3")), QByteArray("another push's bytes"));
        QCOMPARE(serverIndex(rig.server).songs.first().revision, 2);
        const InstallResult installed = rig.install();
        QVERIFY2(installed.installed, qPrintable(installed.message));
        QCOMPARE(installed.revision, 2);
    }

    // A song list that went missing, older or was swapped on the server is
    // never taken as a new start: the Mac carries on from its own copy or
    // refuses; the laptop refuses another list of the age it accepted.
    void aMissingOrSwappedSongListIsNeverTakenAsNew()
    {
        Rig rig;
        const maker::SavedSong saved = makeSavedSong(rig.temporary.path());
        QVERIFY(rig.push(saved.projectPath).confirmed);
        maker::SavedSong current;
        QString error;
        QVERIFY2(maker::renameSavedSong(saved.projectPath, QStringLiteral("Delivery Test Two"),
                                        QStringLiteral("Synthetic Singers"), &current, &error), qPrintable(error));
        QVERIFY(rig.push(current.projectPath).confirmed);
        QVERIFY(rig.check().ok);  // generation 2 accepted on the laptop
        const QByteArray generation2 = rig.server.objects.value(kIndexObject);

        // Missing: the next push goes on from generation 2, keeping the song.
        rig.server.objects.remove(kIndexObject);
        QVERIFY2(maker::renameSavedSong(current.projectPath, QStringLiteral("Delivery Test Three"),
                                        QStringLiteral("Synthetic Singers"), &current, &error), qPrintable(error));
        PushResult pushed = rig.push(current.projectPath);
        QVERIFY2(pushed.confirmed, qPrintable(pushed.message));
        QCOMPARE(pushed.revision, 3);
        QCOMPARE(serverIndex(rig.server).generation, quint64(3));
        QCOMPARE(serverIndex(rig.server).songs.size(), 1);
        QVERIFY(rig.check().ok);
        const QByteArray generation3 = rig.server.objects.value(kIndexObject);

        // Older: the Mac does not build on it.
        rig.server.objects[kIndexObject] = generation2;
        QVERIFY2(maker::renameSavedSong(current.projectPath, QStringLiteral("Delivery Test Four"),
                                        QStringLiteral("Synthetic Singers"), &current, &error), qPrintable(error));
        pushed = rig.push(current.projectPath);
        QVERIFY(!pushed.confirmed);
        QVERIFY2(pushed.message.contains(QStringLiteral("older")), qPrintable(pushed.message));
        QCOMPARE(rig.server.objects.value(kIndexObject), generation2);

        // Swapped for another validly signed list of the same generation:
        // the laptop refuses it, and so does the Mac.
        Index swapped = *readIndex(*openSignedIndex(generation3, kPublic));
        swapped.songs.clear();
        rig.server.objects[kIndexObject] = signedIndex(swapped);
        const CheckResult checked = rig.check();
        QVERIFY(!checked.ok);
        QVERIFY2(checked.message.contains(QStringLiteral("replaced")), qPrintable(checked.message));
        pushed = rig.push(current.projectPath);
        QVERIFY(!pushed.confirmed);
        QVERIFY2(pushed.message.contains(QStringLiteral("not the one")), qPrintable(pushed.message));
    }

    // The installed song is looked at again just before it is replaced: a
    // change made here while the update downloaded is never overwritten.
    void aSongChangedHereDuringTheDownloadIsKept()
    {
        Rig rig;
        const maker::SavedSong saved = makeSavedSong(rig.temporary.path());
        QVERIFY(rig.push(saved.projectPath).confirmed);
        const InstallResult installed = rig.install();
        QVERIFY2(installed.installed, qPrintable(installed.message));
        const QString cdg = QFileInfo(installed.mp3Path).dir().filePath(
            QFileInfo(installed.mp3Path).completeBaseName() + QStringLiteral(".cdg"));
        maker::SavedSong current;
        QString error;
        QVERIFY2(maker::renameSavedSong(saved.projectPath, QStringLiteral("Delivery Test Two"),
                                        QStringLiteral("Synthetic Singers"), &current, &error), qPrintable(error));
        QVERIFY(rig.push(current.projectPath).confirmed);
        QCOMPARE(rig.check().songs.first().status, LocalStatus::Updated);

        const QByteArray changed = fileBytes(cdg) + QByteArray(24, '\0');
        rig.server.fault = [cdg, changed](const QByteArray& method, const QByteArray& key) {
            if (method == "GET" && key.endsWith("/r2/song.mp3"))
                testmedia::writeFile(cdg, changed);  // changed here meanwhile
            return 0;
        };
        const InstallResult refused = rig.install();
        QVERIFY(!refused.installed);
        QVERIFY2(refused.message.contains(QStringLiteral("explicit permission")), qPrintable(refused.message));
        QCOMPARE(fileBytes(cdg), changed);

        // Deleted here meanwhile: also a change, never replaced unasked.
        rig.server.fault = {};
        QVERIFY(QFile::remove(cdg));
        QCOMPARE(rig.check().songs.first().status, LocalStatus::Missing);
        // (Missing at the check: installing it back is what was asked.)
        QVERIFY(rig.install().installed);
        QVERIFY(QFileInfo::exists(cdg));
        QVERIFY2(maker::renameSavedSong(current.projectPath, QStringLiteral("Delivery Test Three"),
                                        QStringLiteral("Synthetic Singers"), &current, &error), qPrintable(error));
        QVERIFY(rig.push(current.projectPath).confirmed);
        QCOMPARE(rig.check().songs.first().status, LocalStatus::Updated);
        rig.server.fault = [cdg](const QByteArray& method, const QByteArray& key) {
            if (method == "GET" && key.endsWith("/r3/song.mp3"))
                QFile::remove(cdg);  // deleted here meanwhile
            return 0;
        };
        const InstallResult refusedAgain = rig.install();
        QVERIFY(!refusedAgain.installed);
        QVERIFY2(refusedAgain.message.contains(QStringLiteral("explicit permission")), qPrintable(refusedAgain.message));
        QVERIFY(!QFileInfo::exists(cdg));
    }

    // A new signing key (the old one was lost: a new bucket and connection
    // file): songs already here are offered again as updates, and update
    // in place, never hidden as "up to date" by their old version numbers.
    void aNewSigningKeyOffersEverySongAgain()
    {
        Rig rig;
        const maker::SavedSong saved = makeSavedSong(rig.temporary.path());
        QVERIFY(rig.push(saved.projectPath).confirmed);
        maker::SavedSong current;
        QString error;
        QVERIFY2(maker::renameSavedSong(saved.projectPath, QStringLiteral("Delivery Test Two"),
                                        QStringLiteral("Synthetic Singers"), &current, &error), qPrintable(error));
        QVERIFY(rig.push(current.projectPath).confirmed);
        const InstallResult installed = rig.install();
        QVERIFY2(installed.installed, qPrintable(installed.message));
        QCOMPARE(installed.revision, 2);

        // A second fixed key: Windows does not make keys (songs are sent from macOS).
        const QByteArray newPrivate = fakes3::kOtherPrivate;
        const QByteArray newPublic = fakes3::kOtherPublic;
        rig.server.objects.clear();  // a new, empty bucket
        rig.mac.connection.signingPrivateKey = newPrivate;
        rig.mac.connection.signingPublicKey = newPublic;
        rig.laptop.connection.signingPublicKey = newPublic;
        QVERIFY2(maker::renameSavedSong(current.projectPath, QStringLiteral("Delivery Test Three"),
                                        QStringLiteral("Synthetic Singers"), &current, &error), qPrintable(error));
        const PushResult pushed = rig.push(current.projectPath);
        QVERIFY2(pushed.confirmed, qPrintable(pushed.message));
        QCOMPARE(pushed.revision, 1);
        const CheckResult checked = rig.check();
        QVERIFY2(checked.ok, qPrintable(checked.message));
        QCOMPARE(checked.songs.first().status, LocalStatus::Updated);
        const InstallResult again = rig.install();
        QVERIFY2(again.installed, qPrintable(again.message));
        QCOMPARE(again.mp3Path, installed.mp3Path);
        QCOMPARE(filesIn(rig.laptop.libraryFolder), 3);
        QCOMPARE(rig.check().songs.first().status, LocalStatus::UpToDate);
    }

    // Key/Tempo is carried only from this song's own earlier files, never
    // from another song that sits under its name.
    void settingsComeOnlyFromTheSongsOwnFiles()
    {
        Rig rig;
        const maker::SavedSong saved = makeSavedSong(rig.temporary.path());
        QVERIFY(rig.push(saved.projectPath).confirmed);
        const InstallResult installed = rig.install();
        QVERIFY2(installed.installed, qPrintable(installed.message));
        const QString mp3 = installed.mp3Path;
        const QString cdg = QFileInfo(mp3).dir().filePath(QFileInfo(mp3).completeBaseName() + QStringLiteral(".cdg"));
        // Another song now has these names here, with its own Key/Tempo.
        QVERIFY(QFile::remove(mp3));
        QVERIFY(testmedia::writeMp3(mp3, 3000));
        const QString otherIdentity = contentIdentity(mp3, cdg);
        QVERIFY(!otherIdentity.isEmpty());
        {
            SongSettingsStore settings(rig.laptop.songSettingsPath);
            QVERIFY(settings.store(otherIdentity, SongSettings{-3, 90}, SongPair{mp3, cdg}));
        }
        const QByteArray otherBytes = fileBytes(mp3);
        maker::SavedSong current;
        QString error;
        QVERIFY2(maker::renameSavedSong(saved.projectPath, QStringLiteral("Delivery Test Two"),
                                        QStringLiteral("Synthetic Singers"), &current, &error), qPrintable(error));
        QVERIFY(rig.push(current.projectPath).confirmed);
        const InstallResult replaced = rig.install(true);
        QVERIFY2(replaced.installed, qPrintable(replaced.message));
        const QString newCdg = QFileInfo(replaced.mp3Path).dir().filePath(
            QFileInfo(replaced.mp3Path).completeBaseName() + QStringLiteral(".cdg"));
        const QString newIdentity = contentIdentity(replaced.mp3Path, newCdg);
        QVERIFY(!newIdentity.isEmpty());
        SongSettingsStore settings(rig.laptop.songSettingsPath);
        QVERIFY(!settings.hasSettingsFor(newIdentity));
        QCOMPARE(settings.settingsFor(otherIdentity), (SongSettings{-3, 90}));
        QVERIFY(QFileInfo::exists(mp3));
        if (replaced.mp3Path != mp3)
            QCOMPARE(fileBytes(mp3), otherBytes);  // the other song was left where it was
    }

    // A damaged record of what this Mac published stops the push and is
    // kept as it is (never quietly replaced).
    void aDamagedPublishedRecordStopsThePush()
    {
        Rig rig;
        const maker::SavedSong saved = makeSavedSong(rig.temporary.path());
        const QString record = QDir(rig.mac.dataFolder).filePath(QStringLiteral("song-sharing/published.json"));
        QVERIFY(QDir().mkpath(QFileInfo(record).absolutePath()));
        QVERIFY(testmedia::writeFile(record, "{damaged"));
        const PushResult result = rig.push(saved.projectPath);
        QVERIFY(!result.confirmed);
        QVERIFY2(result.message.contains(QStringLiteral("damaged")), qPrintable(result.message));
        QVERIFY(!rig.server.objects.contains(kIndexObject));
        QCOMPARE(fileBytes(record), QByteArray("{damaged"));
    }

    void receivedSongsStayOutOfTheMusicCollection()
    {
        Rig rig;
        const maker::SavedSong saved = makeSavedSong(rig.temporary.path());
        QVERIFY(rig.push(saved.projectPath).confirmed);
        const QStringList original = rig.originalState();
        rig.laptop.libraryFolder = QDir(rig.originalMusic).filePath(QStringLiteral("Received"));
        const InstallResult inside = rig.install();
        QVERIFY(!inside.installed);
        QVERIFY(inside.message.contains(QStringLiteral("separate")));
        QVERIFY(!QFileInfo::exists(rig.laptop.libraryFolder));
        QCOMPARE(rig.originalState(), original);

        // A file of another song already has the name: the received song
        // gets its own name, the other file is untouched, and the record
        // follows the name really used.
        rig.laptop.libraryFolder = rig.temporary.filePath(QStringLiteral("Karaoke Songs Received"));
        QDir().mkpath(rig.laptop.libraryFolder);
        const QString otherMp3 = QDir(rig.laptop.libraryFolder).filePath(QStringLiteral("Synthetic Singers - Delivery Test.mp3"));
        QVERIFY(QFile::copy(QDir(rig.originalMusic).filePath(QStringLiteral("Synthetic Singers - Delivery Test.mp3")), otherMp3));
        const QByteArray otherBytes = fileBytes(otherMp3);
        const InstallResult result = rig.install();
        QVERIFY2(result.installed, qPrintable(result.message));
        QVERIFY(result.mp3Path != otherMp3);
        QCOMPARE(fileBytes(otherMp3), otherBytes);
        QCOMPARE(rig.check().songs.first().status, LocalStatus::UpToDate);
    }
};

QTEST_MAIN(TestSongDelivery)
#include "tst_songdelivery.moc"
