// Updates: signatures (made by OpenSSL, as releases are, and by the
// system's crypto), versions, the feed's rules, and checking and
// downloading over a local test server: nothing is believed unless it is
// signed by a trusted key, comes from an allowed place and has the size and
// checksum the signed feed gives. Test-only keys; no real network.

#include "BackgroundWork.h"
#include "AppPreferences.h"
#include "BusTestPlayer.h"
#include "LibraryController.h"
#include "MainWindow.h"
#include "MetadataReviewDialog.h"
#include "SettingsDialog.h"
#include "SongSettings.h"
#include "TestMedia.h"
#include "platform/EcdsaSignature.h"
#include "platform/UpdateInstall.h"
#include "update/UpdateKeys.h"
#include "update/UpdateManifest.h"
#include "update/Updater.h"

#include <QApplication>
#include <QCheckBox>
#include <QCryptographicHash>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <functional>

using update::Version;

namespace {

QByteArray readFile(const QString& name)
{
    QFile file(QStringLiteral(FKS_UPDATE_TEST_DATA "/") + name);
    if (!file.open(QIODevice::ReadOnly))
        qFatal("missing test data %s", qPrintable(name));
    return file.readAll();
}

QByteArray keyA() { return QByteArray::fromHex(readFile(QStringLiteral("test-a.pub.hex")).trimmed()); }
QByteArray keyB() { return QByteArray::fromHex(readFile(QStringLiteral("test-b.pub.hex")).trimmed()); }
QByteArray privateA() { return QByteArray::fromHex(readFile(QStringLiteral("test-a.priv.hex")).trimmed()); }

QByteArray signA(const QByteArray& message)
{
    return ecdsa::signP256Sha256ForTesting(privateA(), keyA(), message);
}

update::Rules rules(const QString& current = QStringLiteral("0.1.3"))
{
    update::Rules result;
    result.platform = QStringLiteral("windows-x64");
    result.current = *Version::parse(current);
    result.allowedHosts = update::githubReleaseHosts();
    return result;
}

QByteArray manifest(const QJsonObject& download, const QString& version = QStringLiteral("0.1.4"),
                    const QString& platform = QStringLiteral("windows-x64"))
{
    QJsonObject root;
    root.insert(QStringLiteral("format"), 1);
    root.insert(QStringLiteral("product"), QStringLiteral("FrankiesKaraokeStudio"));
    root.insert(QStringLiteral("version"), version);
    root.insert(QStringLiteral("notes"), QStringLiteral("Test"));
    QJsonObject downloads;
    downloads.insert(platform, download);
    root.insert(QStringLiteral("downloads"), downloads);
    return QJsonDocument(root).toJson();
}

QJsonObject entry(const QString& url, qint64 size, const QByteArray& sha256)
{
    QJsonObject object;
    object.insert(QStringLiteral("url"), url);
    object.insert(QStringLiteral("size"), double(size));
    object.insert(QStringLiteral("sha256"), QString::fromLatin1(sha256.toHex()));
    return object;
}

// A tiny HTTP server: each path gives a canned answer; "drop" closes the
// connection half-way through the body; "stall" sends headers and then
// nothing.
class TestServer : public QObject {
public:
    struct Answer {
        int status = 200;
        QByteArray body;
        QByteArray location;
        bool drop = false;
        bool stall = false;
    };
    QHash<QByteArray, Answer> answers;
    QList<QByteArray> requested;

    TestServer()
    {
        connect(&m_server, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket* socket = m_server.nextPendingConnection()) {
                connect(socket, &QTcpSocket::readyRead, this, [this, socket] { serve(socket); });
                connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            }
        });
        m_server.listen(QHostAddress::LocalHost);
    }
    QString url(const QString& path) const
    {
        return QStringLiteral("http://127.0.0.1:%1%2").arg(m_server.serverPort()).arg(path);
    }

private:
    void serve(QTcpSocket* socket)
    {
        const QByteArray request = socket->readAll();
        const QList<QByteArray> line = request.left(request.indexOf('\r')).split(' ');
        if (line.size() < 2)
            return;
        requested.append(line.at(1));
        const Answer answer = answers.value(line.at(1), Answer{404, "not found"});
        QByteArray head = "HTTP/1.1 " + QByteArray::number(answer.status) + " X\r\n";
        if (!answer.location.isEmpty())
            head += "Location: " + answer.location + "\r\n";
        head += "Content-Length: " + QByteArray::number(answer.body.size()) + "\r\nConnection: close\r\n\r\n";
        socket->write(head);
        if (answer.stall)
            return;
        if (answer.drop) {
            socket->write(answer.body.left(answer.body.size() / 2));
            socket->flush();
            socket->disconnectFromHost();
            return;
        }
        socket->write(answer.body);
        socket->disconnectFromHost();
    }
    QTcpServer m_server;
};

} // namespace

class TestUpdater : public QObject {
    Q_OBJECT

private slots:
    void signaturesMadeByOpenSslAreRead();
    void signaturesAreStrict();
    void versionsAreThreeNumbers();
    void feedRulesRefuseAnythingDoubtful();
    void onlyReleaseHostsAndHttps();
    void releaseBuildTrustsNoTestKey();
    void checkFindsAVerifiedUpdate();
    void checkRefusesWhatIsNotOurs();
    void downloadIsVerifiedBeforeUse();
    void brokenDownloadsLeaveNothingBehind();
    void lastResultIsReportedOnce();
    void macSwapPutsTheNewAppInPlaceOrKeepsTheOld();
    void aboutPageChecksAndInstalls();
    void startupOfferOnlyBeforeSinging();
    void updateResultIsToldPlainly();

private:
    struct Fixture {
        QTemporaryDir dir;
        TestServer server;
        Updater::Config config;
        QByteArray installer;
        bool started = false;
        QString startedWith;
        QByteArray startedSha256;
    };
    static void setUp(Fixture& f, const QByteArray& installer);
    static void publish(Fixture& f, const QByteArray& manifestBytes, const QByteArray& signature);
};

void TestUpdater::setUp(Fixture& f, const QByteArray& installer)
{
    f.installer = installer;
    f.config.manifestUrl = QUrl(f.server.url(QStringLiteral("/fks-update.json")));
    f.config.signatureUrl = QUrl(f.server.url(QStringLiteral("/fks-update.json.sig")));
    f.config.trustedKeys = {keyA()};
    f.config.rules = rules();
    f.config.rules.allowedHosts = {};
    f.config.rules.allowLocalHttp = true;
    f.config.updatesFolder = f.dir.filePath(QStringLiteral("updates"));
    f.config.timeoutMs = 1500;
    f.config.canInstallHere = [](QString*) { return true; };
    f.config.prepare = [](const QString&, const QString&, const QString&, QString*) { return true; };
    f.config.start = [&f](const QString& downloaded, const QByteArray& sha256, const QString&, const QString&,
                          QString*) {
        f.started = true;
        f.startedWith = downloaded;
        f.startedSha256 = sha256;
        return true;
    };
    f.server.answers.insert("/files/Setup.exe", {200, installer});
}

void TestUpdater::publish(Fixture& f, const QByteArray& manifestBytes, const QByteArray& signature)
{
    f.server.answers.insert("/fks-update.json", {200, manifestBytes});
    f.server.answers.insert("/fks-update.json.sig", {200, signature});
}

void TestUpdater::signaturesMadeByOpenSslAreRead()
{
    const QByteArray fixture = readFile(QStringLiteral("fixture-manifest.json"));
    const QByteArray signature = readFile(QStringLiteral("fixture-manifest.json.sig"));
    QVERIFY(ecdsa::verifyP256Sha256(keyA(), fixture, signature));
    QVERIFY(!ecdsa::verifyP256Sha256(keyB(), fixture, signature));  // another key
    QByteArray changed = fixture;
    changed.replace("0.1.4", "0.1.5");
    QVERIFY(!ecdsa::verifyP256Sha256(keyA(), changed, signature));
    QVERIFY(!ecdsa::verifyP256Sha256(keyA(), fixture + "\n", signature));
    // The system's own signing and checking agree with each other.
    const QByteArray message = "any message";
    const QByteArray own = signA(message);
    QVERIFY(!own.isEmpty());
    QVERIFY(ecdsa::verifyP256Sha256(keyA(), message, own));
    QVERIFY(!ecdsa::verifyP256Sha256(keyB(), message, own));
}

void TestUpdater::signaturesAreStrict()
{
    const QByteArray message = readFile(QStringLiteral("fixture-manifest.json"));
    const QByteArray good = readFile(QStringLiteral("fixture-manifest.json.sig"));
    QByteArray raw;
    QVERIFY(ecdsa::derToRaw(good, &raw));
    QCOMPARE(raw.size(), 64);
    QCOMPARE(ecdsa::derToRaw(ecdsa::rawToDer(raw), &raw), true);
    // Every single changed byte is refused.
    for (int i = 0; i < good.size(); ++i) {
        QByteArray bad = good;
        bad[i] = char(bad[i] ^ 0x01);
        QVERIFY2(!ecdsa::verifyP256Sha256(keyA(), message, bad), qPrintable(QString::number(i)));
    }
    // Malformed: empty, cut short, trailing bytes, wrong tag, long lengths.
    QVERIFY(!ecdsa::verifyP256Sha256(keyA(), message, QByteArray()));
    QVERIFY(!ecdsa::verifyP256Sha256(keyA(), message, good.left(good.size() - 1)));
    QVERIFY(!ecdsa::verifyP256Sha256(keyA(), message, good + '\0'));
    QVERIFY(!ecdsa::verifyP256Sha256(keyA(), message, raw));  // raw r||s is not DER
    QByteArray zeroR = QByteArray::fromHex("3006020100020101");
    QVERIFY(!ecdsa::derToRaw(zeroR, &raw));
    QByteArray padded = QByteArray::fromHex("300802020001020201ff");  // non-minimal r
    QVERIFY(!ecdsa::derToRaw(padded, &raw));
    // Malformed keys.
    QVERIFY(!ecdsa::verifyP256Sha256(QByteArray(), message, good));
    QVERIFY(!ecdsa::verifyP256Sha256(keyA().mid(1), message, good));
    QByteArray offCurve = keyA();
    offCurve[64] = char(offCurve[64] ^ 0x01);
    QVERIFY(!ecdsa::verifyP256Sha256(offCurve, message, good));
}

void TestUpdater::versionsAreThreeNumbers()
{
    QVERIFY(Version::parse(QStringLiteral("0.1.3")));
    QCOMPARE(Version::parse(QStringLiteral("10.20.30"))->toString(), QStringLiteral("10.20.30"));
    for (const char* bad : {"", "1", "1.2", "1.2.3.4", "01.2.3", "1.2.3-beta", " 1.2.3", "v1.2.3", "1.2.x", "-1.2.3"})
        QVERIFY2(!Version::parse(QString::fromLatin1(bad)), bad);
    QVERIFY(*Version::parse(QStringLiteral("0.1.10")) > *Version::parse(QStringLiteral("0.1.9")));
    QVERIFY(*Version::parse(QStringLiteral("0.2.0")) > *Version::parse(QStringLiteral("0.1.99")));
    QVERIFY(*Version::parse(QStringLiteral("1.0.0")) > *Version::parse(QStringLiteral("0.9.9")));
    QVERIFY(*Version::parse(QStringLiteral("0.1.3")) == *Version::parse(QStringLiteral("0.1.3")));
}

void TestUpdater::feedRulesRefuseAnythingDoubtful()
{
    const QByteArray sha = QCryptographicHash::hash("x", QCryptographicHash::Sha256);
    const QString url = QStringLiteral("https://github.com/RevolutionNLW/granda-karaoke/releases/download/v0.1.4/Setup.exe");
    const auto read = [](const QByteArray& bytes, const QByteArray& signature, QString* error,
                         bool* upToDate = nullptr, const update::Rules& r = rules()) {
        return update::verifyAndRead(bytes, signature, {keyA()}, r, error, upToDate);
    };
    QString error;
    const QByteArray good = manifest(entry(url, 1000, sha));
    std::optional<update::Manifest> found = read(good, signA(good), &error);
    QVERIFY2(found, qPrintable(error));
    QCOMPARE(found->version.toString(), QStringLiteral("0.1.4"));
    QCOMPARE(found->download.size, qint64(1000));
    QCOMPARE(found->download.sha256, sha);
    QCOMPARE(found->download.url.toString(), url);

    // Not signed by a trusted key, or not at all.
    QVERIFY(!read(good, QByteArray(), &error));
    QVERIFY(!update::verifyAndRead(good, signA(good), {keyB()}, rules(), &error));
    QVERIFY(!update::verifyAndRead(good, signA(good), {}, rules(), &error));
    // The same version, or an older one: up to date, not an error.
    bool upToDate = false;
    for (const char* version : {"0.1.3", "0.1.2", "0.0.9"}) {
        const QByteArray same = manifest(entry(url, 1000, sha), QString::fromLatin1(version));
        QVERIFY(!read(same, signA(same), &error, &upToDate));
        QVERIFY2(upToDate, version);
        QVERIFY(error.isEmpty());
    }
    // A genuine but older feed than one already seen (replayed): refused,
    // whether it would offer an update or say "up to date".
    {
        update::Rules seen = rules();
        seen.newestSeen = *update::Version::parse(QStringLiteral("0.1.6"));
        for (const char* version : {"0.1.5", "0.1.4", "0.1.3"}) {
            const QByteArray older = manifest(entry(url, 1000, sha), QString::fromLatin1(version));
            bool latest = false;
            QVERIFY2(!read(older, signA(older), &error, &latest, seen), version);
            QVERIFY2(!latest && error.contains(QStringLiteral("older")), version);
        }
        const QByteArray same = manifest(entry(url, 1000, sha), QStringLiteral("0.1.6"));
        QVERIFY(read(same, signA(same), &error, nullptr, seen));
    }
    // Everything else wrong is refused even though signed.
    const auto refused = [&](const QByteArray& bytes, const char* why) {
        bool latest = false;
        QString reason;
        const bool ok = read(bytes, signA(bytes), &reason, &latest).has_value();
        if (ok || latest || reason.isEmpty())
            qWarning("not refused: %s", why);
        return !ok && !latest && !reason.isEmpty();
    };
    QVERIFY(refused(manifest(entry(QStringLiteral("http://github.com/a/Setup.exe"), 1000, sha)), "http"));
    QVERIFY(refused(manifest(entry(QStringLiteral("https://evil.example/Setup.exe"), 1000, sha)), "host"));
    QVERIFY(refused(manifest(entry(QStringLiteral("https://github.com.evil.example/Setup.exe"), 1000, sha)), "host suffix"));
    QVERIFY(refused(manifest(entry(QStringLiteral("https://user@github.com/Setup.exe"), 1000, sha)), "user info"));
    QVERIFY(refused(manifest(entry(QStringLiteral("https://github.com:8443/Setup.exe"), 1000, sha)), "port"));
    QVERIFY(refused(manifest(entry(url, 0, sha)), "empty"));
    QVERIFY(refused(manifest(entry(url, 4LL * 1024 * 1024 * 1024, sha)), "huge"));
    QVERIFY(refused(manifest(entry(url, 1000, QByteArray(31, 'a'))), "short checksum"));
    QVERIFY(refused(manifest(entry(url, 1000, sha), QStringLiteral("0.1.4"), QStringLiteral("macos-arm64")), "other platform"));
    QVERIFY(refused(manifest(entry(url, 1000, sha), QStringLiteral("0.1.4-beta")), "bad version"));
    QJsonObject fraction = entry(url, 1000, sha);
    fraction.insert(QStringLiteral("size"), 1000.5);
    QVERIFY(refused(manifest(fraction), "fractional size"));
    QJsonObject upper = entry(url, 1000, sha);
    upper.insert(QStringLiteral("sha256"), QString::fromLatin1(sha.toHex().toUpper()));
    QVERIFY(refused(manifest(upper), "checksum case"));
    QJsonObject root = QJsonDocument::fromJson(good).object();
    root.insert(QStringLiteral("product"), QStringLiteral("SomethingElse"));
    QVERIFY(refused(QJsonDocument(root).toJson(), "product"));
    root = QJsonDocument::fromJson(good).object();
    root.insert(QStringLiteral("format"), 2);
    QVERIFY(refused(QJsonDocument(root).toJson(), "format"));
    QVERIFY(refused("not json", "not json"));
    QVERIFY(refused(QByteArray(update::kMaximumManifestBytes + 1, ' '), "too large"));
}

void TestUpdater::onlyReleaseHostsAndHttps()
{
    const QStringList hosts = update::githubReleaseHosts();
    QVERIFY(update::urlAllowed(QUrl(QStringLiteral("https://github.com/x")), hosts, false));
    QVERIFY(update::urlAllowed(QUrl(QStringLiteral("https://GitHub.com/x")), hosts, false));
    QVERIFY(update::urlAllowed(QUrl(QStringLiteral("https://objects.githubusercontent.com/x")), hosts, false));
    QVERIFY(update::urlAllowed(QUrl(QStringLiteral("https://release-assets.githubusercontent.com/x")), hosts, false));
    QVERIFY(!update::urlAllowed(QUrl(QStringLiteral("https://raw.githubusercontent.com/x")), hosts, false));
    QVERIFY(!update::urlAllowed(QUrl(QStringLiteral("http://github.com/x")), hosts, false));
    QVERIFY(!update::urlAllowed(QUrl(QStringLiteral("ftp://github.com/x")), hosts, false));
    QVERIFY(!update::urlAllowed(QUrl(QStringLiteral("https://github.com/x#y")), hosts, false));
    QVERIFY(!update::urlAllowed(QUrl(QStringLiteral("http://127.0.0.1:8080/x")), hosts, false));
    QVERIFY(update::urlAllowed(QUrl(QStringLiteral("http://127.0.0.1:8080/x")), {}, true));
    QVERIFY(!update::urlAllowed(QUrl(QStringLiteral("http://localhost:8080/x")), {}, true));
}

void TestUpdater::releaseBuildTrustsNoTestKey()
{
    // The program believes exactly the owner's primary and backup keys
    // (uncompressed P-256 points), never the tests' keys.
    const QList<QByteArray> keys = update::releaseKeys();
    QCOMPARE(keys.size(), 2);
    QVERIFY(keys.at(0) != keys.at(1));
    for (const QByteArray& key : keys) {
        QVERIFY(key != keyA());
        QVERIFY(key != keyB());
        QCOMPARE(key.size(), 65);
        QCOMPARE(key.at(0), char(0x04));
    }
    QTemporaryDir dir;
    const Updater::Config config = Updater::releaseConfig(dir.path(), QStringLiteral("0.1.3"));
    QVERIFY(!config.rules.allowLocalHttp);
    QCOMPARE(config.manifestUrl,
             QUrl(QStringLiteral("https://github.com/RevolutionNLW/fks-releases/releases/latest/download/"
                                 "fks-update.json")));
    QCOMPARE(config.signatureUrl,
             QUrl(QStringLiteral("https://github.com/RevolutionNLW/fks-releases/releases/latest/download/"
                                 "fks-update.json.sig")));
    QCOMPARE(config.manifestUrl.scheme(), QStringLiteral("https"));
    QVERIFY(update::urlAllowed(config.manifestUrl, config.rules.allowedHosts, false));
    QVERIFY(update::urlAllowed(config.signatureUrl, config.rules.allowedHosts, false));
    QCOMPARE(config.trustedKeys, keys);
}

void TestUpdater::checkFindsAVerifiedUpdate()
{
    Fixture f;
    const QByteArray installer = QByteArray("pretend installer ").repeated(5000);
    setUp(f, installer);
    const QByteArray bytes = manifest(entry(f.server.url(QStringLiteral("/files/Setup.exe")), installer.size(),
                                            QCryptographicHash::hash(installer, QCryptographicHash::Sha256)));
    publish(f, bytes, signA(bytes));
    Updater updater(f.config);
    QCOMPARE(updater.state(), Updater::State::Idle);
    updater.check();
    QCOMPARE(updater.state(), Updater::State::Checking);
    QTRY_COMPARE(updater.state(), Updater::State::Available);
    QCOMPARE(updater.available()->version.toString(), QStringLiteral("0.1.4"));
    QVERIFY(!f.server.requested.contains("/files/Setup.exe"));  // nothing downloaded unasked

    updater.download();
    QTRY_COMPARE(updater.state(), Updater::State::Ready);
    QCOMPARE(updater.progressPercent(), 100);
    QFile saved(updater.downloadedFile());
    QVERIFY(saved.open(QIODevice::ReadOnly));
    QCOMPARE(saved.readAll(), installer);
    QVERIFY(saved.fileName().startsWith(f.config.updatesFolder));
    QVERIFY(!QFile::exists(updater.downloadedFile() + QStringLiteral(".partial")));
    QVERIFY(!f.started);
    QVERIFY(updater.startInstall());
    QVERIFY(f.started);
    // The installer is started with the signed feed's digest, to check again.
    QCOMPARE(f.startedWith, updater.downloadedFile());
    QCOMPARE(f.startedSha256, QCryptographicHash::hash(installer, QCryptographicHash::Sha256));
    // The newest version seen is remembered (for refusing replayed feeds).
    QCOMPARE(updater.config().rules.newestSeen.toString(), QStringLiteral("0.1.4"));

    // Remembered for the next start, and a replayed older feed is refused.
    {
        Fixture replay;
        setUp(replay, installer);
        QString remembered;
        replay.config.rememberNewest = [&remembered](const update::Version& v) { remembered = v.toString(); };
        const QByteArray newer = manifest(entry(replay.server.url(QStringLiteral("/files/Setup.exe")), installer.size(),
                                                QCryptographicHash::hash(installer, QCryptographicHash::Sha256)),
                                          QStringLiteral("0.1.7"));
        publish(replay, newer, signA(newer));
        Updater first(replay.config);
        first.check();
        QTRY_COMPARE(first.state(), Updater::State::Available);
        QCOMPARE(remembered, QStringLiteral("0.1.7"));
        replay.config.rules.newestSeen = *update::Version::parse(remembered);
        publish(replay, bytes, signA(bytes));  // the old 0.1.4 feed again
        Updater later(replay.config);
        later.check();
        QTRY_COMPARE(later.state(), Updater::State::Failed);
        QVERIFY(later.message().contains(QStringLiteral("older")));
        QVERIFY(!later.available());
    }

    // Already the newest: up to date.
    Fixture latest;
    setUp(latest, installer);
    const QByteArray same = manifest(entry(latest.server.url(QStringLiteral("/files/Setup.exe")), installer.size(),
                                           QCryptographicHash::hash(installer, QCryptographicHash::Sha256)),
                                     QStringLiteral("0.1.3"));
    publish(latest, same, signA(same));
    Updater current(latest.config);
    current.check();
    QTRY_COMPARE(current.state(), Updater::State::UpToDate);
}

void TestUpdater::checkRefusesWhatIsNotOurs()
{
    const QByteArray installer = "x";
    const auto outcome = [&](const std::function<void(Fixture&)>& arrange) {
        Fixture f;
        setUp(f, installer);
        arrange(f);
        Updater updater(f.config);
        updater.check();
        (void)QTest::qWaitFor([&] { return updater.state() != Updater::State::Checking; }, 10000);
        return std::make_pair(updater.state(), updater.message());
    };
    const auto signedManifest = [&](Fixture& f) {
        return manifest(entry(f.server.url(QStringLiteral("/files/Setup.exe")), 1,
                              QCryptographicHash::hash(installer, QCryptographicHash::Sha256)));
    };
    // Signed by a key we do not trust.
    auto [state, message] = outcome([&](Fixture& f) {
        const QByteArray bytes = signedManifest(f);
        publish(f, bytes, ecdsa::signP256Sha256ForTesting(privateA(), keyA(), bytes));
        f.config.trustedKeys = {keyB()};
    });
    QCOMPARE(state, Updater::State::Failed);
    QVERIFY2(message.contains(QLatin1String("not signed")), qPrintable(message));
    // Changed after signing.
    std::tie(state, message) = outcome([&](Fixture& f) {
        const QByteArray bytes = signedManifest(f);
        QByteArray changed = bytes;
        changed.replace("0.1.4", "0.1.9");
        publish(f, changed, signA(bytes));
    });
    QCOMPARE(state, Updater::State::Failed);
    // No signature published.
    std::tie(state, message) = outcome([&](Fixture& f) {
        const QByteArray bytes = signedManifest(f);
        f.server.answers.insert("/fks-update.json", {200, bytes});
    });
    QCOMPARE(state, Updater::State::Failed);
    // Redirected somewhere not allowed.
    std::tie(state, message) = outcome([&](Fixture& f) {
        f.server.answers.insert("/fks-update.json", {302, {}, "https://evil.example/fks-update.json"});
    });
    QCOMPARE(state, Updater::State::Failed);
    QVERIFY2(message.contains(QLatin1String("unknown place")), qPrintable(message));
    // A redirect within allowed places is followed.
    std::tie(state, message) = outcome([&](Fixture& f) {
        const QByteArray bytes = signedManifest(f);
        publish(f, bytes, signA(bytes));
        f.server.answers.insert("/latest", {302, {}, f.server.url(QStringLiteral("/fks-update.json")).toLatin1()});
        f.config.manifestUrl = QUrl(f.server.url(QStringLiteral("/latest")));
    });
    QCOMPARE(state, Updater::State::Available);
    // Server errors and a server that stops answering: plain failures.
    std::tie(state, message) = outcome([&](Fixture&) {});
    QCOMPARE(state, Updater::State::Failed);
    QVERIFY2(message.contains(QLatin1String("no update information")), qPrintable(message));
    std::tie(state, message) = outcome([&](Fixture& f) {
        f.server.answers.insert("/fks-update.json", {200, "x", {}, false, true});
    });
    QCOMPARE(state, Updater::State::Failed);
    // A feed address outside the allowed places is never asked.
    std::tie(state, message) = outcome([&](Fixture& f) {
        f.config.manifestUrl = QUrl(QStringLiteral("https://evil.example/fks-update.json"));
    });
    QCOMPARE(state, Updater::State::Failed);
}

void TestUpdater::downloadIsVerifiedBeforeUse()
{
    const QByteArray installer = QByteArray("pretend installer ").repeated(4000);
    const QByteArray sha = QCryptographicHash::hash(installer, QCryptographicHash::Sha256);
    const auto attempt = [&](const std::function<void(Fixture&, QByteArray&)>& arrange, QString* message,
                             QStringList* left) {
        Fixture f;
        setUp(f, installer);
        QByteArray bytes = manifest(entry(f.server.url(QStringLiteral("/files/Setup.exe")), installer.size(), sha));
        arrange(f, bytes);
        publish(f, bytes, signA(bytes));
        Updater updater(f.config);
        updater.check();
        if (!QTest::qWaitFor([&] { return updater.state() == Updater::State::Available; }, 10000))
            return Updater::State::Idle;
        updater.download();
        (void)QTest::qWaitFor([&] {
            return updater.state() == Updater::State::Ready || updater.state() == Updater::State::Failed;
        }, 10000);
        *message = updater.message();
        *left = QDir(f.config.updatesFolder).entryList(QDir::Files);
        // A failed download can never be installed.
        if (updater.state() == Updater::State::Failed && (updater.startInstall() || f.started))
            return Updater::State::Ready;
        return updater.state();
    };
    QString message;
    QStringList left;
    // Something else served under the right name.
    QCOMPARE(attempt([](Fixture& f, QByteArray&) {
        f.server.answers.insert("/files/Setup.exe", {200, QByteArray("evil installer ").repeated(4800)});
    }, &message, &left), Updater::State::Failed);
    QVERIFY(left.isEmpty());
    // Same size, different bytes.
    QCOMPARE(attempt([&](Fixture& f, QByteArray&) {
        QByteArray changed = installer;
        changed[100] = 'X';
        f.server.answers.insert("/files/Setup.exe", {200, changed});
    }, &message, &left), Updater::State::Failed);
    QVERIFY2(message.contains(QLatin1String("not the one")), qPrintable(message));
    QVERIFY(left.isEmpty());
    // Longer than the feed says.
    QCOMPARE(attempt([&](Fixture& f, QByteArray&) {
        f.server.answers.insert("/files/Setup.exe", {200, installer + "more"});
    }, &message, &left), Updater::State::Failed);
    QVERIFY(left.isEmpty());
    // The download redirected somewhere not allowed.
    QCOMPARE(attempt([&](Fixture& f, QByteArray&) {
        f.server.answers.insert("/files/Setup.exe", {302, {}, "https://evil.example/Setup.exe"});
    }, &message, &left), Updater::State::Failed);
    QVERIFY(left.isEmpty());
    // And the good one, for comparison.
    QCOMPARE(attempt([](Fixture&, QByteArray&) {}, &message, &left), Updater::State::Ready);
    QCOMPARE(left, QStringList({QStringLiteral("Setup.exe")}));
}

void TestUpdater::brokenDownloadsLeaveNothingBehind()
{
    const QByteArray installer = QByteArray("pretend installer ").repeated(40000);
    const QByteArray sha = QCryptographicHash::hash(installer, QCryptographicHash::Sha256);
    for (const bool stall : {false, true}) {
        Fixture f;
        setUp(f, installer);
        const QByteArray bytes = manifest(entry(f.server.url(QStringLiteral("/files/Setup.exe")), installer.size(), sha));
        publish(f, bytes, signA(bytes));
        f.server.answers.insert("/files/Setup.exe", {200, installer, {}, !stall, stall});
        Updater updater(f.config);
        updater.check();
        QTRY_COMPARE(updater.state(), Updater::State::Available);
        updater.download();
        QTRY_COMPARE_WITH_TIMEOUT(updater.state(), Updater::State::Failed, 10000);
        QVERIFY(QDir(f.config.updatesFolder).entryList(QDir::Files).isEmpty());
        QVERIFY(!updater.startInstall());
        QVERIFY(!f.started);
        // Tried again (the server now complete): it works.
        f.server.answers.insert("/files/Setup.exe", {200, installer});
        updater.download();
        QTRY_COMPARE_WITH_TIMEOUT(updater.state(), Updater::State::Ready, 10000);
    }
}

void TestUpdater::lastResultIsReportedOnce()
{
    QTemporaryDir dir;
    QVERIFY(!Updater::takeLastResult(dir.path()));
    QVERIFY(!Updater::takeLastResult(QString()));
    QFile file(Updater::resultFile(dir.path()));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(R"({"version":"0.1.4","installed":true,"detail":""})");
    file.close();
    const auto result = Updater::takeLastResult(dir.path());
    QVERIFY(result);
    QCOMPARE(result->version, QStringLiteral("0.1.4"));
    QVERIFY(result->installed);
    QVERIFY(!Updater::takeLastResult(dir.path()));  // once
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(R"({"version":"0.1.4","installed":false,"detail":"the program did not close"})");
    file.close();
    const auto failed = Updater::takeLastResult(dir.path());
    QVERIFY(failed && !failed->installed);
    QCOMPARE(failed->detail, QStringLiteral("the program did not close"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("garbage");
    file.close();
    QVERIFY(!Updater::takeLastResult(dir.path()));
    QVERIFY(!QFile::exists(Updater::resultFile(dir.path())));

    // What an update leaves behind goes: everything once it has finished,
    // otherwise only what is over a day old.
    const auto make = [&](const QString& name, int ageDays) {
        QFile f(dir.filePath(name));
        if (!f.open(QIODevice::WriteOnly))
            return false;
        f.write("x");
        f.close();
        if (!f.open(QIODevice::ReadWrite))
            return false;
        return f.setFileTime(QDateTime::currentDateTime().addDays(-ageDays), QFileDevice::FileModificationTime);
    };
    QVERIFY(make(QStringLiteral("Setup-new.exe"), 0));
    QVERIFY(make(QStringLiteral("Setup-old.exe"), 3));
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("staged/App.app")));
    Updater::removeLeftovers(dir.path(), false);
    QVERIFY(QFile::exists(dir.filePath(QStringLiteral("Setup-new.exe"))));
    QVERIFY(!QFile::exists(dir.filePath(QStringLiteral("Setup-old.exe"))));
    Updater::removeLeftovers(dir.path(), true);
    QVERIFY(QDir(dir.path()).isEmpty());
    QVERIFY(make(QStringLiteral("update-health-check.txt"), 3));
    Updater::removeLeftovers(dir.path(), true);
    QCOMPARE(QDir(dir.path()).entryList(QDir::Files), QStringList({QStringLiteral("update-health-check.txt")}));
    Updater::removeLeftovers(QString(), true);  // nothing at all
}

void TestUpdater::macSwapPutsTheNewAppInPlaceOrKeepsTheOld()
{
#ifndef Q_OS_MACOS
    QSKIP("the app swap helper is for macOS");
#else
    QTemporaryDir dir;
    const auto makeApp = [&](const QString& path, const QString& version) {
        QDir().mkpath(path + QStringLiteral("/Contents/MacOS"));
        QFile plist(path + QStringLiteral("/Contents/Info.plist"));
        if (!plist.open(QIODevice::WriteOnly))
            return false;
        plist.write(QStringLiteral(R"(<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict><key>CFBundleIdentifier</key><string>test.fks.swap</string>
<key>CFBundleShortVersionString</key><string>%1</string><key>CFBundleExecutable</key><string>run</string></dict></plist>
)").arg(version).toUtf8());
        plist.close();
        QFile exe(path + QStringLiteral("/Contents/MacOS/run"));
        if (!exe.open(QIODevice::WriteOnly))
            return false;
        exe.write("#!/bin/sh\nexit 0\n");
        exe.close();
        exe.setPermissions(exe.permissions() | QFileDevice::ExeOwner);
        return QProcess::execute(QStringLiteral("/usr/bin/codesign"), {QStringLiteral("-s"), QStringLiteral("-"), path}) == 0;
    };
    const auto versionOf = [](const QString& app) {
        QProcess p;
        p.start(QStringLiteral("/usr/bin/plutil"), {QStringLiteral("-extract"), QStringLiteral("CFBundleShortVersionString"),
                                                    QStringLiteral("raw"), app + QStringLiteral("/Contents/Info.plist")});
        p.waitForFinished();
        return QString::fromUtf8(p.readAllStandardOutput()).trimmed();
    };
    const QString updates = dir.filePath(QStringLiteral("updates"));
    QVERIFY(QDir().mkpath(updates));
    const QString target = dir.filePath(QStringLiteral("Applications/Test.app"));
    // An update archive as the release has it: a ZIP of the app.
    const auto makeZip = [&](const QString& name, const QString& version, bool damaged) {
        const QString build = dir.filePath(QStringLiteral("build-%1/Test.app").arg(name));
        QDir(build).removeRecursively();
        if (!makeApp(build, version))
            return QString();
        if (damaged) {  // changed after signing
            QFile exe(build + QStringLiteral("/Contents/MacOS/run"));
            if (!exe.open(QIODevice::Append))
                return QString();
            exe.write("# changed\n");
        }
        const QString zip = dir.filePath(name + QStringLiteral(".zip"));
        QFile::remove(zip);
        if (QProcess::execute(QStringLiteral("/usr/bin/ditto"),
                              {QStringLiteral("-c"), QStringLiteral("-k"), QStringLiteral("--keepParent"), build, zip})
            != 0)
            return QString();
        return zip;
    };
    const auto sha256Of = [](const QString& path) {
        QFile file(path);
        QCryptographicHash hash(QCryptographicHash::Sha256);
        if (file.open(QIODevice::ReadOnly))
            hash.addData(&file);
        return hash.result();
    };
    const QString good = makeZip(QStringLiteral("good"), QStringLiteral("0.1.4"), false);
    const QString damaged = makeZip(QStringLiteral("damaged"), QStringLiteral("0.1.4"), true);
    const QString wrongVersion = makeZip(QStringLiteral("wrong-version"), QStringLiteral("0.1.6"), false);
    QVERIFY(!good.isEmpty() && !damaged.isEmpty() && !wrongVersion.isEmpty());

    enum class Case { Installs, Damaged, WrongVersion, ChangedAfterCheck, InterruptedEarlierSwap };
    for (const Case c : {Case::Installs, Case::Damaged, Case::WrongVersion, Case::ChangedAfterCheck,
                         Case::InterruptedEarlierSwap}) {
        QDir(target).removeRecursively();
        QDir(target + QStringLiteral(".previous")).removeRecursively();
        QDir(target + QStringLiteral(".new")).removeRecursively();
        QVERIFY(makeApp(target, QStringLiteral("0.1.3")));
        if (c == Case::InterruptedEarlierSwap) {
            // The power failed between an earlier update's two renames: no
            // app, the old one aside, and a half-copied new one.
            QVERIFY(QDir().rename(target, target + QStringLiteral(".previous")));
            QVERIFY(QDir().mkpath(target + QStringLiteral(".new/Contents")));
        }
        const QString archive = c == Case::Damaged ? damaged : c == Case::WrongVersion ? wrongVersion : good;
        const QByteArray sha256 = c == Case::ChangedAfterCheck ? sha256Of(damaged) : sha256Of(archive);
        const bool installs = c == Case::Installs || c == Case::InterruptedEarlierSwap;
        // The "program" the helper waits for: still running for a moment.
        QProcess program;
        program.start(QStringLiteral("/bin/sleep"), {QStringLiteral("1")});
        QVERIFY(program.waitForStarted());
        QString error;
        QVERIFY2(updateinstall::startSwap(archive, sha256, target, updates, QStringLiteral("0.1.4"),
                                          program.processId(), false, &error),
                 qPrintable(error));
        QTest::qWait(300);
        if (c != Case::InterruptedEarlierSwap)
            QCOMPARE(versionOf(target), QStringLiteral("0.1.3"));  // not before the program closed
        QVERIFY(program.waitForFinished());
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(Updater::resultFile(updates)), 15000);
        const auto result = Updater::takeLastResult(updates);
        QVERIFY(result);
        QCOMPARE(result->installed, installs);
        if (c == Case::ChangedAfterCheck)
            QVERIFY2(result->detail.contains(QStringLiteral("changed")), qPrintable(result->detail));
        QCOMPARE(versionOf(target), installs ? QStringLiteral("0.1.4") : QStringLiteral("0.1.3"));
        QVERIFY(!QFileInfo::exists(target + QStringLiteral(".previous")));
        QVERIFY(!QFileInfo::exists(target + QStringLiteral(".new")));
        QVERIFY(QDir(updates).entryList({QStringLiteral("swap.*")}, QDir::Dirs).isEmpty());
        QCOMPARE(QProcess::execute(QStringLiteral("/usr/bin/codesign"),
                                   {QStringLiteral("--verify"), QStringLiteral("--deep"), QStringLiteral("--strict"), target}),
                 0);
    }
    // The early check (before the program closes) refuses the same things,
    // and leaves nothing unpacked behind.
    QString error;
    QVERIFY2(updateinstall::prepare(good, updates, QStringLiteral("0.1.4"), &error), qPrintable(error));
    QVERIFY(!QFileInfo::exists(QDir(updates).filePath(QStringLiteral("staged"))));
    QVERIFY(!updateinstall::prepare(wrongVersion, updates, QStringLiteral("0.1.4"), &error));  // not the version promised
    QVERIFY(!updateinstall::prepare(damaged, updates, QStringLiteral("0.1.4"), &error));
    QVERIFY(!updateinstall::prepare(dir.filePath(QStringLiteral("missing.zip")), updates, QStringLiteral("0.1.4"),
                                    &error));
    QVERIFY(!QFileInfo::exists(QDir(updates).filePath(QStringLiteral("staged"))));
#endif
}

namespace {

SettingsDialog* openAbout(MainWindow& window)
{
    SettingsDialog* dialog = window.openSettings();
    dialog->showPage(QStringLiteral("About"));
    QCoreApplication::processEvents();
    return dialog;
}

} // namespace

void TestUpdater::aboutPageChecksAndInstalls()
{
    QString error;
    QVERIFY2(KaraokePlayer::initializeGStreamer(&error), qPrintable(error));
    QTemporaryDir temporary;
    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    {
        // A build without a release key: said plainly, nothing to press.
        MainWindow window(&player, &settings);
        Updater unconfigured(Updater::releaseConfig(QString(), QStringLiteral("0.1.3")));
        window.setUpdater(&unconfigured);
        window.show();
        SettingsDialog* dialog = openAbout(window);
        auto* status = dialog->findChild<QLabel*>(QStringLiteral("updateStatus"));
        QVERIFY(status);
        QVERIFY2(status->text().contains(QLatin1String("not set up")), qPrintable(status->text()));
        QVERIFY(!dialog->findChild<QPushButton*>(QStringLiteral("checkForUpdates"))->isEnabled());
        QVERIFY(dialog->findChild<QPushButton*>(QStringLiteral("installUpdate"))->isHidden());
        dialog->close();
    }
    Fixture f;
    const QByteArray installer = QByteArray("pretend installer ").repeated(3000);
    setUp(f, installer);
    const QByteArray bytes = manifest(entry(f.server.url(QStringLiteral("/files/Setup.exe")), installer.size(),
                                            QCryptographicHash::hash(installer, QCryptographicHash::Sha256)));
    publish(f, bytes, signA(bytes));
    Updater updater(f.config);
    MainWindow window(&player, &settings);
    window.setShowErrorDialogs(false);
    window.setUpdater(&updater);
    window.show();
    SettingsDialog* dialog = openAbout(window);
    auto* status = dialog->findChild<QLabel*>(QStringLiteral("updateStatus"));
    auto* check = dialog->findChild<QPushButton*>(QStringLiteral("checkForUpdates"));
    auto* install = dialog->findChild<QPushButton*>(QStringLiteral("installUpdate"));
    auto* automatic = dialog->findChild<QCheckBox*>(QStringLiteral("checkForUpdatesAtStart"));
    QVERIFY(status && check && install && automatic);
    QCOMPARE(install->text(), QStringLiteral("Update & Restart"));
    QVERIFY(automatic->isChecked());  // on unless turned off
    QVERIFY(install->isHidden());
    check->click();
    QTRY_COMPARE(updater.state(), Updater::State::Available);
    QVERIFY2(status->text().contains(QLatin1String("0.1.4")), qPrintable(status->text()));
    QVERIFY(!install->isHidden() && install->isEnabled());

    // Not while a song is being sung.
    const QString song = temporary.filePath(QStringLiteral("song.mp3"));
    QVERIFY(testmedia::writeMp3(song, 3000));
    QVERIFY(testmedia::writeCdg(temporary.filePath(QStringLiteral("song.cdg")), testmedia::markerCdg(3000, 500)));
    QVERIFY(window.openSong(song));
    window.playButton()->click();
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    updater.stateChanged();  // the page looks again
    QVERIFY(!install->isEnabled());
    window.installUpdate();
    QVERIFY(!f.started);
    QCOMPARE(updater.state(), Updater::State::Available);
    player.stop();
    updater.stateChanged();
    QVERIFY(install->isEnabled());

    // Install: downloaded, checked, started; the program closes for it.
    install->click();
    QTRY_VERIFY(f.started);
    QTRY_VERIFY(!window.isVisible());
}

void TestUpdater::startupOfferOnlyBeforeSinging()
{
    QString error;
    QVERIFY2(KaraokePlayer::initializeGStreamer(&error), qPrintable(error));
    QTemporaryDir temporary;
    const QByteArray installer = "x";
    const QString song = temporary.filePath(QStringLiteral("song.mp3"));
    QVERIFY(testmedia::writeMp3(song, 3000));
    QVERIFY(testmedia::writeCdg(temporary.filePath(QStringLiteral("song.cdg")), testmedia::markerCdg(3000, 500)));

    const auto publishUpdate = [&](Fixture& f) {
        setUp(f, installer);
        const QByteArray bytes = manifest(entry(f.server.url(QStringLiteral("/files/Setup.exe")), 1,
                                                QCryptographicHash::hash(installer, QCryptographicHash::Sha256)));
        publish(f, bytes, signA(bytes));
    };
    const auto showAndSchedule = [](MainWindow& window) {
        window.show();
        window.activateWindow();
        QCoreApplication::processEvents();
        window.scheduleUpdateCheck(10);
    };

    // The automatic offer has Frankie's exact wording and choices. Later
    // starts nothing and does not offer again in this session.
    {
        Fixture f;
        publishUpdate(f);
        Updater updater(f.config);
        BusTestPlayer player;
        SongSettingsStore settings(temporary.filePath(QStringLiteral("later-settings.json")));
        MainWindow window(&player, &settings);
        window.setUpdater(&updater);
        showAndSchedule(window);
        QTRY_VERIFY_WITH_TIMEOUT(window.findChild<QPushButton*>(QStringLiteral("updateNow")), 5000);
        QPushButton* now = window.findChild<QPushButton*>(QStringLiteral("updateNow"));
        QPushButton* later = window.findChild<QPushButton*>(QStringLiteral("updateLater"));
        QVERIFY(now && later);
        QCOMPARE(now->text(), QStringLiteral("Update & Restart"));
        QCOMPARE(later->text(), QStringLiteral("Later"));
        auto* offer = qobject_cast<QMessageBox*>(now->window());
        QVERIFY(offer);
        QVERIFY2(offer->text().contains(QStringLiteral("A new version of Frankie's Karaoke Studio is ready "
                                                       "(version 0.1.4).")),
                 qPrintable(offer->text()));
        QVERIFY(offer->text().contains(QLatin1String("open again in about a minute")));
        QCOMPARE(offer->defaultButton(), now);
        later->click();
        QTRY_VERIFY(!window.findChild<QPushButton*>(QStringLiteral("updateLater")));
        QVERIFY(!f.started);
        QCOMPARE(updater.state(), Updater::State::Available);
        window.scheduleUpdateCheck(10);  // the one automatic attempt is spent
        QTest::qWait(100);
        QVERIFY(!window.findChild<QPushButton*>(QStringLiteral("updateNow")));
    }

    // Accepting the start-up offer uses the same verified download/start path
    // as Settings, then closes the main window for the installer.
    {
        Fixture f;
        publishUpdate(f);
        Updater updater(f.config);
        BusTestPlayer player;
        SongSettingsStore settings(temporary.filePath(QStringLiteral("accept-settings.json")));
        MainWindow window(&player, &settings);
        window.setUpdater(&updater);
        showAndSchedule(window);
        QTRY_VERIFY_WITH_TIMEOUT(window.findChild<QPushButton*>(QStringLiteral("updateNow")), 5000);
        window.findChild<QPushButton*>(QStringLiteral("updateNow"))->click();
        QTRY_VERIFY_WITH_TIMEOUT(f.started, 10000);
        // The installer is started with the signed feed's SHA-256, on the
        // verified file, and the main window closes for it.
        QCOMPARE(f.startedSha256, QCryptographicHash::hash(installer, QCryptographicHash::Sha256));
        QFile started(f.startedWith);
        QVERIFY(started.open(QIODevice::ReadOnly));
        QCOMPARE(started.readAll(), installer);
        QTRY_VERIFY(!window.isVisible());
    }

    // "Update & Restart" while a song is playing starts nothing.
    {
        Fixture f;
        publishUpdate(f);
        Updater updater(f.config);
        BusTestPlayer player;
        SongSettingsStore settings(temporary.filePath(QStringLiteral("press-while-playing.json")));
        MainWindow window(&player, &settings);
        window.setUpdater(&updater);
        showAndSchedule(window);
        QTRY_VERIFY_WITH_TIMEOUT(window.findChild<QPushButton*>(QStringLiteral("updateNow")), 5000);
        QPushButton* now = window.findChild<QPushButton*>(QStringLiteral("updateNow"));
        QVERIFY(window.openSong(song));
        window.playButton()->click();
        QCOMPARE(player.state(), KaraokePlayer::State::Playing);
        now->click();
        QTest::qWait(300);
        QVERIFY(!f.started);
        QCOMPARE(updater.state(), Updater::State::Available);
        QVERIFY(window.isVisible());
        player.stop();
    }

    // Once anything has been sung, including a currently playing or paused
    // song, the automatic check and offer stay out of the way.
    for (const int songState : {0, 1, 2}) {
        Fixture f;
        publishUpdate(f);
        Updater updater(f.config);
        BusTestPlayer player;
        SongSettingsStore settings(temporary.filePath(QStringLiteral("song-state-%1-settings.json").arg(songState)));
        MainWindow window(&player, &settings);
        window.setUpdater(&updater);
        showAndSchedule(window);
        QVERIFY(window.openSong(song));
        window.playButton()->click();
        QCOMPARE(player.state(), KaraokePlayer::State::Playing);
        if (songState == 1) {
            window.pauseButton()->click();
            QCOMPARE(player.state(), KaraokePlayer::State::Paused);
        } else if (songState == 2) {
            player.stop();
            QCOMPARE(player.state(), KaraokePlayer::State::Stopped);
        }
        QTest::qWait(100);
        QCOMPARE(updater.state(), Updater::State::Idle);
        QVERIFY(!window.findChild<QPushButton*>(QStringLiteral("updateNow")));
        if (player.state() != KaraokePlayer::State::Stopped)
            player.stop();
    }

    // Turning the automatic check off is enforced by MainWindow as well as
    // main.cpp.
    {
        Fixture f;
        publishUpdate(f);
        Updater updater(f.config);
        BusTestPlayer player;
        SongSettingsStore settings(temporary.filePath(QStringLiteral("automatic-off.json")));
        AppPreferences preferences;
        QVERIFY(preferences.setFlag(pref::CheckForUpdates, false));
        MainWindow window(&player, &settings, nullptr, nullptr, &preferences);
        window.setUpdater(&updater);
        window.show();
        window.activateWindow();
        QCoreApplication::processEvents();
        window.scheduleUpdateCheck(10);
        QTest::qWait(100);
        QCOMPARE(updater.state(), Updater::State::Idle);
        QVERIFY(f.server.requested.isEmpty());
    }

    // Settings does not stop the small automatic check, but the available
    // version is never offered over that window.
    {
        Fixture f;
        publishUpdate(f);
        Updater updater(f.config);
        BusTestPlayer player;
        SongSettingsStore settings(temporary.filePath(QStringLiteral("settings-open.json")));
        MainWindow window(&player, &settings);
        window.setUpdater(&updater);
        window.show();
        window.activateWindow();
        QCoreApplication::processEvents();
        window.openSettings();
        window.scheduleUpdateCheck(10);
        QTRY_COMPARE_WITH_TIMEOUT(updater.state(), Updater::State::Available, 5000);
        QVERIFY(!window.findChild<QPushButton*>(QStringLiteral("updateNow")));
    }

    // Metadata Review is modeless: the offer must not appear while it is
    // open, whichever window is active (MainWindow checks it explicitly, so
    // FKS not being the focused application cannot let the offer through).
    {
        Fixture f;
        publishUpdate(f);
        Updater updater(f.config);
        BusTestPlayer player;
        SongSettingsStore settings(temporary.filePath(QStringLiteral("review-open.json")));
        LibraryController controller(temporary.filePath(QStringLiteral("review-library.sqlite")));
        MainWindow window(&player, &settings, &controller);
        window.setUpdater(&updater);
        window.show();
        MetadataReviewDialog* review = window.openMetadataReview();
        QVERIFY(review && review->isVisible());
        window.scheduleUpdateCheck(10);
        QTRY_COMPARE_WITH_TIMEOUT(updater.state(), Updater::State::Available, 5000);
        QVERIFY(!window.findChild<QPushButton*>(QStringLiteral("updateNow")));
    }

    // A failed automatic fetch is logged by Updater but has no dialog or
    // status message in the main window.
    {
        Fixture f;
        setUp(f, installer);  // no feed answer: 404
        Updater updater(f.config);
        BusTestPlayer player;
        SongSettingsStore settings(temporary.filePath(QStringLiteral("failed-settings.json")));
        MainWindow window(&player, &settings);
        window.setUpdater(&updater);
        showAndSchedule(window);
        QTRY_COMPARE_WITH_TIMEOUT(updater.state(), Updater::State::Failed, 5000);
        QVERIFY(!window.findChild<QMessageBox*>());
        QVERIFY(!window.statusText().contains(QLatin1String("update"), Qt::CaseInsensitive));
    }
}

void TestUpdater::updateResultIsToldPlainly()
{
    QTemporaryDir temporary;
    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings);
    window.setShowErrorDialogs(false);
    const QString current = QCoreApplication::applicationVersion();
    window.showUpdateResult(true, current, {});
    QVERIFY2(window.statusText().contains(QStringLiteral("updated to version %1").arg(current)),
             qPrintable(window.statusText()));
    window.showUpdateResult(false, QStringLiteral("9.9.9"), QStringLiteral("the program did not close"));
    QVERIFY(window.statusText().contains(QLatin1String("could not be installed (the program did not close)")));
    QVERIFY(window.statusText().contains(QStringLiteral("Version %1 is still installed").arg(current)));
    // "Installed", but the program is not that version: not a success.
    window.showUpdateResult(true, QStringLiteral("9.9.9"), {});
    QVERIFY(window.statusText().contains(QLatin1String("could not be installed")));
}

QTEST_MAIN(TestUpdater)
#include "tst_updater.moc"
