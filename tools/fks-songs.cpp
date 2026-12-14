#include "AppStorage.h"
#include "platform/SongsSecretStore.h"
#include "songs/Connection.h"
#include "songs/SongDelivery.h"
#include "library/KnownLibraryRoots.h"

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTextStream>

namespace {

int fail(const QString& message)
{
    QTextStream(stderr) << "fks-songs: " << message << '\n';
    return 1;
}

std::optional<songs::Connection> connection(const QString& path, QString* error)
{
    if (!path.isEmpty()) {
        QTextStream(stderr) << "Warning: --connection reads plain-text credentials; use only for testing/development.\n";
        return songs::loadConnectionFile(path, error);
    }
    PlatformSongsSecretStore secrets(appstorage::folder());
    auto result = songs::loadStoredConnection(secrets, error);
    if (!result && error && error->isEmpty())
        *error = QStringLiteral("no song connection is stored; use --connection for testing");
    return result;
}

songs::DeliveryConfig configFor(const songs::Connection& connection)
{
    songs::DeliveryConfig config;
    config.connection = connection;
    config.dataFolder = appstorage::folder();
    config.libraryFolder = songs::defaultDownloadedSongsFolder();
    // The program's music folders, so received songs are never put in one.
    config.existingLibraryRoots = KnownLibraryRoots::load();
    config.songSettingsPath = QDir(config.dataFolder).filePath(QStringLiteral("song-settings.json"));
    config.userStatePath = QDir(config.dataFolder).filePath(QStringLiteral("user-state.sqlite"));
    config.allowLocalHttp = connection.endpoint.scheme() == QLatin1String("http")
        && (connection.endpoint.host() == QLatin1String("127.0.0.1")
            || connection.endpoint.host() == QLatin1String("localhost"));
    return config;
}

} // namespace

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName(QStringLiteral("Granda"));
    QCoreApplication::setApplicationName(QStringLiteral("FrankiesKaraokeStudio"));
    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Private song delivery for Frankie's Karaoke Studio"));
    parser.addHelpOption();
    parser.addPositionalArgument(QStringLiteral("command"),
                                 QStringLiteral("push, check, download, or make-connection-file"));
    parser.addPositionalArgument(QStringLiteral("argument"), QStringLiteral("project, song id, or output path"),
                                 QStringLiteral("[argument]"));
    const QCommandLineOption connectionOption(QStringLiteral("connection"),
                                              QStringLiteral("Plain test/dev connection file"),
                                              QStringLiteral("file"));
    const QCommandLineOption allOption(QStringLiteral("all"), QStringLiteral("Download all New/Updated/Missing songs"));
    const QCommandLineOption readKeyOption(QStringLiteral("read-key-id"),
                                           QStringLiteral("Read-only R2 access key id"), QStringLiteral("id"));
    const QCommandLineOption readSecretOption(QStringLiteral("read-secret-stdin"),
                                              QStringLiteral("Read the read-only R2 secret from standard input"));
    parser.addOptions({connectionOption, allOption, readKeyOption, readSecretOption});
    parser.process(app);
    const QStringList positional = parser.positionalArguments();
    if (positional.isEmpty())
        parser.showHelp(1);
    const QString command = positional.first();
    QString error;
    const auto loaded = connection(parser.value(connectionOption), &error);
    if (!loaded)
        return fail(error);

    if (command == QLatin1String("make-connection-file")) {
        if (positional.size() != 2 || parser.value(readKeyOption).isEmpty()
            || !parser.isSet(readSecretOption))
            return fail(QStringLiteral("usage: make-connection-file <out> --read-key-id <id> --read-secret-stdin"));
        QTextStream input(stdin);
        const QString secret = input.readLine();
        if (secret.isEmpty())
            return fail(QStringLiteral("no read-only secret was supplied on standard input"));
        if (parser.value(readKeyOption).trimmed() == loaded->accessKeyId)
            return fail(QStringLiteral("that is the read-write key; make a separate read-only key for the laptop"));
        songs::Connection readOnly = *loaded;
        readOnly.accessKeyId = parser.value(readKeyOption).trimmed();
        readOnly.secretAccessKey = secret;
        readOnly.signingPrivateKey.clear();
        if (!songs::saveConnectionFile(positional.at(1), readOnly, false, &error))
            return fail(error);
        QTextStream(stdout) << "Read-only connection file written. Treat it as a password and transfer it privately.\n";
        return 0;
    }

    songs::SongDelivery delivery(configFor(*loaded));
    if (command == QLatin1String("push")) {
        if (positional.size() != 2)
            return fail(QStringLiteral("usage: push <projectPath>"));
        const songs::PushResult result = delivery.pushProject(positional.at(1));
        QTextStream(result.confirmed ? stdout : stderr) << result.message << '\n';
        return result.confirmed ? 0 : 1;
    }
    if (command == QLatin1String("check")) {
        const songs::CheckResult result = delivery.check();
        if (!result.ok)
            return fail(result.message);
        QTextStream out(stdout);
        out << "Generation " << result.generation << '\n';
        for (const songs::AvailableSong& song : result.songs) {
            out << songs::localStatusName(song.status) << ": " << song.remote.artist;
            if (!song.remote.artist.isEmpty())
                out << " - ";
            out << song.remote.title << " [" << song.remote.songId << ", r" << song.remote.revision << "]\n";
        }
        return 0;
    }
    if (command == QLatin1String("download")) {
        const songs::CheckResult checked = delivery.check();
        if (!checked.ok)
            return fail(checked.message);
        QStringList ids;
        if (parser.isSet(allOption)) {
            for (const songs::AvailableSong& song : checked.songs) {
                if (song.status != songs::LocalStatus::UpToDate
                    && song.status != songs::LocalStatus::ChangedHere)
                    ids.append(song.remote.songId);
            }
        } else if (positional.size() == 2) {
            ids.append(positional.at(1));
        } else {
            return fail(QStringLiteral("usage: download <songId>|--all"));
        }
        for (const QString& id : ids) {
            const songs::InstallResult result = delivery.downloadAndInstall(id);
            if (!result.installed)
                return fail(result.message);
            QTextStream(stdout) << id << ": " << result.message << '\n';
        }
        return 0;
    }
    return fail(QStringLiteral("unknown command: %1").arg(command));
}
