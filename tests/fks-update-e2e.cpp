// Windows CI only (never packaged): the program's own update code, end to
// end, against a local feed and a real installer.
//
//   fks-update-e2e <package> <current version> <new version> <updates folder> [<app>]
//   fks-update-e2e --serve <package> <new version> <port file>
//
// Windows: <package> is the installer. macOS: the update ZIP, and <app> a
// disposable installed copy to update (the real app is never touched).
//
// Serves a feed signed with the tests' key (tests/data/update), lets Updater
// check, download, verify and start the installer exactly as the program
// does, then waits for the installer's result file. Exit 0: installed.
#include "platform/EcdsaSignature.h"
#include "platform/UpdateInstall.h"
#include "update/Updater.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTextStream>
#include <QThread>

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QTextStream out(stdout);
    const QStringList args = app.arguments();
    const bool serveOnly = args.value(1) == QLatin1String("--serve");
    if ((serveOnly && args.size() != 5) || (!serveOnly && args.size() != 5 && args.size() != 6)) {
        out << "usage: fks-update-e2e <package> <current> <new> <updates folder> [<app>]\n"
               "       fks-update-e2e --serve <package> <new> <port file>\n";
        return 2;
    }
    const QString packagePath = args.at(serveOnly ? 2 : 1);
    const QString newVersion = args.at(3);
    QFile file(packagePath);
    if (!file.open(QIODevice::ReadOnly))
        return 2;
    const QByteArray installer = file.readAll();
    QTcpServer server;
    if (!server.listen(QHostAddress::LocalHost))
        return 2;
    const QString base = QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort());
    QJsonObject entry;
    entry.insert(QStringLiteral("url"), base + QStringLiteral("/") + QFileInfo(packagePath).fileName());
    entry.insert(QStringLiteral("size"), double(installer.size()));
    entry.insert(QStringLiteral("sha256"),
                 QString::fromLatin1(QCryptographicHash::hash(installer, QCryptographicHash::Sha256).toHex()));
    QJsonObject downloads;
    downloads.insert(update::platformKey(), entry);
    QJsonObject root;
    root.insert(QStringLiteral("format"), 1);
    root.insert(QStringLiteral("product"), QStringLiteral("FrankiesKaraokeStudio"));
    root.insert(QStringLiteral("version"), newVersion);
    root.insert(QStringLiteral("downloads"), downloads);
    const QByteArray manifest = QJsonDocument(root).toJson();
    const QByteArray publicKey = QByteArray::fromHex(FKS_TEST_PUBLIC_KEY);
    const QByteArray signature = ecdsa::signP256Sha256ForTesting(QByteArray::fromHex(FKS_TEST_PRIVATE_KEY), publicKey, manifest);
    QObject::connect(&server, &QTcpServer::newConnection, [&] {
        while (QTcpSocket* socket = server.nextPendingConnection()) {
            QObject::connect(socket, &QTcpSocket::readyRead, socket, [&, socket] {
                const QByteArray request = socket->readAll();
                const QByteArray path = request.mid(4, request.indexOf(' ', 4) - 4);
                const QByteArray body = path.endsWith(".sig") ? signature
                    : path.endsWith(".json")                  ? manifest
                                                               : installer;
                socket->write("HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(body.size())
                              + "\r\nConnection: close\r\n\r\n");
                socket->write(body);
                socket->disconnectFromHost();
            });
            QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        }
    });

    if (serveOnly) {
        QFile portFile(args.at(4));
        if (!portFile.open(QIODevice::WriteOnly | QIODevice::Truncate)
            || portFile.write(QByteArray::number(server.serverPort())) < 1) {
            out << "could not write port file\n";
            return 2;
        }
        portFile.close();
        out << "serving signed update feed on " << base << "\n";
        out.flush();
        return app.exec();
    }

    Updater::Config config = Updater::releaseConfig(QString(), args.at(2));
    config.manifestUrl = QUrl(base + QStringLiteral("/fks-update.json"));
    config.signatureUrl = QUrl(base + QStringLiteral("/fks-update.json.sig"));
    config.trustedKeys = {publicKey};
    config.rules.allowedHosts = {};
    config.rules.allowLocalHttp = true;
    config.updatesFolder = args.at(4);
#ifdef Q_OS_MACOS
    // The swap goes into the disposable app given, once this helper (standing
    // in for the program) has exited.
    const QString target = args.value(5);
    config.canInstallHere = [](QString*) { return true; };
    config.start = [target](const QString& archive, const QByteArray& sha256, const QString& folder,
                            const QString& version, QString* error) {
        return updateinstall::startSwap(archive, sha256, target, folder, version, QCoreApplication::applicationPid(),
                                        false, error);
    };
#endif
    Updater updater(config);
    QElapsedTimer timer;
    timer.start();
    const auto waitFor = [&](Updater::State state) {
        while (updater.state() != state && updater.state() != Updater::State::Failed && timer.elapsed() < 120000)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        out << "state " << QVariant::fromValue(updater.state()).toString() << " " << updater.message() << "\n";
        out.flush();
        return updater.state() == state;
    };
    updater.check();
    if (!waitFor(Updater::State::Available))
        return 1;
    updater.download();
    if (!waitFor(Updater::State::Ready))
        return 1;
    QString error;
    if (!updater.startInstall(&error)) {
        out << "could not start: " << error << "\n";
        return 1;
    }
#ifdef Q_OS_MACOS
    // The helper waits for this process to end, as for the program: the
    // result is checked by the caller.
    out << "started; exiting so the update can go ahead\n";
    return 0;
#endif
    // The installer runs on; its result comes back in the updates folder.
    while (!QFile::exists(Updater::resultFile(config.updatesFolder)) && timer.elapsed() < 300000)
        QThread::msleep(250);
    QThread::msleep(500);
    const auto result = Updater::takeLastResult(config.updatesFolder);
    if (!result) {
        out << "no result from the installer\n";
        return 1;
    }
    out << "installer: version " << result->version << " installed " << result->installed << " "
        << result->detail << "\n";
    return result->installed && result->version == args.at(3) ? 0 : 1;
}
