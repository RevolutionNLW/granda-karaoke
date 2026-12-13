#include "AppPreferences.h"
#include "AppStorage.h"
#include "BackgroundWork.h"
#include "KaraokePlayer.h"
#include "LibraryController.h"
#include "Logging.h"
#include "MainWindow.h"
#include "SelfCheck.h"
#include "SongMakerCheck.h"
#include "Shutdown.h"
#include "SongSettings.h"
#include "library/Catalogue.h"
#include "library/KnownLibraryRoots.h"
#include "platform/SingleInstance.h"
#include "update/Updater.h"
#include "playlist/PlaylistStore.h"
#include "ui/Splash.h"
#include "ui/Theme.h"

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QMessageBox>
#include <QPushButton>
#include <QScreen>
#include <QSysInfo>
#include <QTimer>

#include <cstring>
#include <cstdlib>

namespace {

bool componentSelfCheckRequested(int argc, char* argv[])
{
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--self-check") == 0)
            return i + 2 >= argc || argv[i + 2][0] == '\0';
    }
    return false;
}

class ScopedSelfCheckWatchdog {
public:
    explicit ScopedSelfCheckWatchdog(bool armed)
        : m_armed(armed)
    {
    }
    ~ScopedSelfCheckWatchdog()
    {
        if (m_armed)
            selfcheck::disarmProcessWatchdog();
    }

private:
    bool m_armed = false;
};

} // namespace

int main(int argc, char* argv[])
{
    const bool boundedSelfCheck = componentSelfCheckRequested(argc, argv);
    if (boundedSelfCheck)
        selfcheck::armProcessWatchdog();
    const ScopedSelfCheckWatchdog selfCheckWatchdog(boundedSelfCheck);
    QElapsedTimer launch;
    launch.start();
    QApplication app(argc, argv);
    const QStringList launchArguments = QCoreApplication::arguments();
    if (boundedSelfCheck) {
        const qsizetype check = launchArguments.indexOf(QStringLiteral("--self-check"));
        selfcheck::setProcessWatchdogReportPath(launchArguments.value(check + 1));
    }
    QApplication::setOrganizationName(QStringLiteral("Granda"));
    QApplication::setApplicationName(QStringLiteral("FrankiesKaraokeStudio"));
    QApplication::setApplicationDisplayName(QStringLiteral("Frankie's Karaoke Studio"));
    QApplication::setApplicationVersion(QStringLiteral(FKS_VERSION));
    theme::apply(app);
    // The window icon is the application's own (the bundle's .icns on macOS,
    // the executable's icon resource on Windows).

    // Everything the program writes lives in its own folder (see AppStorage).
    // Nothing is written anywhere until it is certain that folder is not
    // inside a music folder (only a system that moved it there could do that).
    // A music folder given on the command line (automated checks) counts too.
    const QString appDataPath = appstorage::folder();
    QStringList musicFolders = KnownLibraryRoots::load();
    if (const qsizetype option = launchArguments.indexOf(QStringLiteral("--music-folder"));
        option >= 0 && !launchArguments.value(option + 1).isEmpty())
        musicFolders.append(launchArguments.value(option + 1));
    for (const QString& root : std::as_const(musicFolders)) {
        if (!appDataPath.isEmpty() && Catalogue::mayBeInsideOrEqual(appDataPath, root)) {
            QMessageBox::critical(
                nullptr, QStringLiteral("Frankie's Karaoke Studio"),
                QStringLiteral("Frankie's Karaoke Studio cannot start: its own data folder\n\n%1\n\n"
                               "is inside the music folder\n\n%2\n\nNothing has been changed.")
                    .arg(QDir::toNativeSeparators(appDataPath), QDir::toNativeSeparators(root)));
            return 1;
        }
    }

    // Installation check: FrankiesKaraokeStudio --self-check <report> [<song.mp3>]
    // Without a song it is the installer's component check, which must end
    // within two minutes; with a song it runs as long as it needs.
    if (const qsizetype check = launchArguments.indexOf(QStringLiteral("--self-check")); check >= 0) {
        const QString report = launchArguments.value(check + 1);
        const QString song = launchArguments.value(check + 2);
        return selfcheck::run(report, song, musicFolders);
    }

    if (appDataPath.isEmpty() || !QDir().mkpath(appDataPath)) {
        QMessageBox::critical(nullptr, QStringLiteral("Frankie's Karaoke Studio"),
                              QStringLiteral("Frankie's Karaoke Studio cannot create its data folder"
                                             "\n\n%1\n\nThe program will close without changing anything.")
                                  .arg(QDir::toNativeSeparators(appDataPath)));
        return 1;
    }

    // One copy at a time. Windows does not stop a second copy when the icon
    // is opened twice, and two copies would share the same databases and log.
    // --single-instance-probe (automated checks): exit 3 if a copy is
    // running, 0 if not, without showing anything.
    const bool probe = launchArguments.contains(QStringLiteral("--single-instance-probe"));
    SingleInstance instance(appDataPath);
    switch (instance.acquire()) {
    case SingleInstance::Result::Acquired:
        break;
    case SingleInstance::Result::AlreadyRunning:
        if (probe)
            return 3;
        QMessageBox::information(nullptr, QStringLiteral("Frankie's Karaoke Studio"),
                                 QStringLiteral("Frankie's Karaoke Studio is already open."));
        return 0;
    case SingleInstance::Result::Failed:
        QMessageBox::critical(nullptr, QStringLiteral("Frankie's Karaoke Studio"),
                              QStringLiteral("Frankie's Karaoke Studio cannot safely use its data folder"
                                             "\n\n%1\n\nThe program will close without changing anything.")
                                  .arg(QDir::toNativeSeparators(appDataPath)));
        return 1;
    }
    if (probe)
        return 0;

    // Whole Song Maker check (testing a packaged copy without its window):
    // FrankiesKaraokeStudio --song-maker-check <music file> <export folder> [<lyrics file>]
    if (const qsizetype check = launchArguments.indexOf(QStringLiteral("--song-maker-check")); check >= 0)
        return songmakercheck::run(appDataPath, launchArguments.value(check + 1), launchArguments.value(check + 2),
                                   launchArguments.value(check + 3));

    const QString logFile = logging::install();
    qCInfo(lcApp) << "Frankie's Karaoke Studio" << FKS_VERSION << "starting; Qt" << qVersion()
                  << "log file:" << (logFile.isEmpty() ? QStringLiteral("(none)") : logFile);
    qCInfo(lcApp).noquote() << "System:" << QSysInfo::prettyProductName()
                            << "kernel" << QSysInfo::kernelVersion()
                            << QSysInfo::currentCpuArchitecture()
                            << "| platform" << QGuiApplication::platformName();
    qCInfo(lcApp).noquote() << "Program folder:" << QCoreApplication::applicationDirPath();
    qCInfo(lcApp).noquote() << "Program data folder:" << appDataPath;
    if (const QScreen* primary = QGuiApplication::primaryScreen()) {
        qCInfo(lcApp) << "Primary screen" << primary->size() << "available" << primary->availableGeometry()
                      << "device pixel ratio" << primary->devicePixelRatio()
                      << "logical DPI" << primary->logicalDotsPerInch()
                      << "screens" << QGuiApplication::screens().size();
    }

    QString error;
    if (!KaraokePlayer::initializeGStreamer(&error)) {
        QMessageBox::critical(nullptr, QStringLiteral("Frankie's Karaoke Studio"),
                              error + QStringLiteral("\n\nThe program will now close."));
        return 1;
    }

    int result = 0;
    {
        KaraokePlayer player;
        const QString settingsPath = QDir(appDataPath).filePath(
            QStringLiteral("song-settings.json"));
        SongSettingsStore settingsStore(settingsPath);
        const QString cataloguePath = QDir(appDataPath).filePath(QStringLiteral("library.sqlite"));
        const QString playlistsPath = QDir(appDataPath).filePath(
            QStringLiteral("playlists.sqlite"));
        const QString overridesPath = QDir(appDataPath).filePath(
            QStringLiteral("metadata-overrides.sqlite"));
        // Play history and preferences: user state that outlives the catalogue.
        const QString userStatePath = QDir(appDataPath).filePath(
            QStringLiteral("user-state.sqlite"));
        // Library roots are also remembered in app-owned settings, outside the
        // catalogue: every database path is checked against them before SQLite
        // opens it, so no database inside a music folder is ever opened for writing.
        LibraryController libraryController(
            cataloguePath, {}, overridesPath, nullptr, KnownLibraryRoots::load(), userStatePath);
        auto rememberRoots = [&libraryController] {
            KnownLibraryRoots::remember(libraryController.libraryRoots());
        };
        rememberRoots();
        QObject::connect(&libraryController, &LibraryController::catalogueChanged,
                         &libraryController, rememberRoots);
        QObject::connect(&libraryController, &LibraryController::libraryReady,
                         &libraryController, rememberRoots);
        libraryController.setProtectedStoragePaths(
            {playlistsPath, overridesPath, settingsPath, userStatePath});
        PlaylistStore playlistStore(playlistsPath);
        if (!playlistStore.open(&error, libraryController.libraryRoots()))
            qCWarning(lcApp).noquote() << "Playlists are unavailable:" << error;

        // Settings live beside play history, outside the rebuildable catalogue.
        AppPreferences preferences;
        AppPreferences storedPreferences(
            [&libraryController](const QString& key) { return libraryController.preference(key); },
            [&libraryController](const QString& key, const QString& value) {
                return libraryController.setPreference(key, value);
            });
        storedPreferences.setBatchWriter([&libraryController](const QList<QPair<QString, QString>>& values) {
            return libraryController.setPreferences(values);
        });
        AppPreferences& settings = libraryController.hasPreferences() ? storedPreferences : preferences;
        theme::setScalePercent(settings.number(pref::ScalePercent, 100));
        {
            qCInfo(lcApp).noquote() << "Catalogue:" << cataloguePath
                                    << (libraryController.isAvailable() ? QString() : QStringLiteral("(unavailable)"));
            const QList<CatalogueRoot> folders = libraryController.musicFolders();
            if (folders.isEmpty())
                qCInfo(lcApp).noquote() << "Music folder: (none chosen)";
            for (const CatalogueRoot& root : folders) {
                qCInfo(lcApp).noquote() << "Music folder:" << root.path
                                        << (LibraryController::isFolderConnected(root) ? QStringLiteral("(connected)")
                                                                                       : QStringLiteral("(not connected)"));
            }
            const QString output = settings.text(pref::AudioOutput);
            qCInfo(lcApp).noquote() << "Sound output:"
                                    << (output.isEmpty() ? QStringLiteral("system default") : output)
                                    << "| volume" << settings.number(pref::Volume, 100) << "%"
                                    << "| UI scale" << theme::scalePercent() << "%";
        }
        theme::setCompactRows(settings.flag(pref::CompactRows, false));
        theme::setAlternateRows(settings.flag(pref::AlternateRows, true));
        applyStartupChoices(settings, playlistStore);

        // Updates: from our GitHub Releases only (see update/Updater.h).
        // Made before the window, so it outlives everything that shows it.
        Updater::Config updateConfig = Updater::releaseConfig(appDataPath, QStringLiteral(FKS_VERSION));
#ifdef FKS_UPDATE_TESTING
        // The separately built Windows updater test program is never
        // packaged in a release. Production builds do not compile these
        // environment reads or the tests' public key.
        const QString testFeed = qEnvironmentVariable("FKS_UPDATE_TEST_FEED");
        if (testFeed.isEmpty()) {
            updateConfig.trustedKeys.clear();
        } else {
            const QUrl manifestUrl(testFeed);
            updateConfig.manifestUrl = manifestUrl;
            updateConfig.signatureUrl = QUrl(testFeed + QStringLiteral(".sig"));
            updateConfig.trustedKeys = {QByteArray::fromHex(FKS_TEST_PUBLIC_KEY)};
            updateConfig.rules.allowedHosts.clear();
            updateConfig.rules.allowLocalHttp = true;
        }
#endif
        updateConfig.rules.newestSeen =
            update::Version::parse(settings.text(pref::UpdatesNewestSeen)).value_or(update::Version{});
        updateConfig.rememberNewest = [&settings](const update::Version& version) {
            settings.setText(pref::UpdatesNewestSeen, version.toString());
        };
        Updater updater(std::move(updateConfig));
        MainWindow window(&player, &settingsStore, &libraryController, &playlistStore, &settings);
        window.setDataLocations({
            {QStringLiteral("Program data folder"), appDataPath},
            {QStringLiteral("Song catalogue (library.sqlite, rebuilt from the music folder)"), cataloguePath},
            {QStringLiteral("Settings and play history (user-state.sqlite)"), userStatePath},
            {QStringLiteral("Playlists (playlists.sqlite)"), playlistsPath},
            {QStringLiteral("Song-name corrections (metadata-overrides.sqlite)"), overridesPath},
            {QStringLiteral("Title-screen cache (enrichment-cache.sqlite)"),
             QFileInfo(cataloguePath).absoluteDir().filePath(QStringLiteral("enrichment-cache.sqlite"))},
            {QStringLiteral("Key and Tempo memory (song-settings.json)"), settingsPath},
            {QStringLiteral("Log file"), logFile},
        });
        // The splash covers the finished window as it first appears, then
        // dissolves into it; the window works underneath all the while.
        if (settings.flag(pref::ShowSplash, true))
            new ui::SplashOverlay(&window, launch.elapsed());
        const QRect screen = window.screen() ? window.screen()->availableGeometry() : QRect();
        window.resize(QSize(theme::px(1280), theme::px(800))
                          .boundedTo(screen.isValid() ? screen.size() : QSize(4000, 4000)));
        const QByteArray geometry = QByteArray::fromBase64(settings.text(pref::WindowGeometry).toLatin1());
        // The interface size is fitted to the screen before the window first
        // appears (and again once it is shown, in its real state).
        window.setKeepScaleWithinScreen(true);
        if (settings.flag(pref::StartFullscreen, true)) {
            window.showFullScreen();
        } else {
            if (settings.flag(pref::RememberWindow, true) && !geometry.isEmpty())
                window.restoreGeometry(geometry);
            window.setWindowState(window.windowState() & ~Qt::WindowFullScreen);
            window.show();
        }
        window.setKeepScaleWithinScreen(true);
        qCInfo(lcApp) << "Main window shown" << launch.elapsed() << "ms after launch";
        // For automated checks: --music-folder <folder> chooses the music
        // folder exactly as Settings does, with the same safety checks.
        if (const qsizetype option = launchArguments.indexOf(QStringLiteral("--music-folder")); option >= 0) {
            QString refused;
            if (!libraryController.chooseRoot(launchArguments.value(option + 1), &refused))
                qCWarning(lcApp).noquote() << "Music folder refused:" << refused;
        }
        libraryController.startConfiguredScan();

        window.setUpdater(&updater);
#ifdef FKS_UPDATE_TESTING
        if (qEnvironmentVariableIntValue("FKS_UPDATE_TEST_ACCEPT") == 1) {
            auto* acceptTimer = new QTimer(&window);
            QObject::connect(acceptTimer, &QTimer::timeout, &window, [&window, acceptTimer] {
                if (QPushButton* button = window.findChild<QPushButton*>(QStringLiteral("updateNow"))) {
                    acceptTimer->stop();
                    button->click();
                    acceptTimer->deleteLater();
                }
            });
            acceptTimer->start(50);
        }
#endif
        window.setSongMakerFolder(appDataPath);
        qCInfo(lcApp).noquote() << "Updates:"
                                << (updater.state() == Updater::State::NotConfigured
                                        ? QStringLiteral("not set up in this build")
                                        : updater.config().manifestUrl.toString());
        const auto last = Updater::takeLastResult(updater.config().updatesFolder);
        if (last) {
            qCInfo(lcApp).noquote() << "Last update:" << last->version
                                    << (last->installed ? "installed" : "failed:") << last->detail;
            window.showUpdateResult(last->installed, last->version, last->detail);
        }
        Updater::removeLeftovers(updater.config().updatesFolder, last.has_value());
        if (settings.flag(pref::CheckForUpdates, true))
            window.scheduleUpdateCheck();

        // Optional: a song path on the command line is opened at start-up.
        if (launchArguments.size() > 1 && !launchArguments.at(1).startsWith(QLatin1Char('-')))
            window.openSong(launchArguments.at(1));

        result = app.exec();
        // The library scanner is stopped and its thread ended before anything
        // it could still be using is destroyed below.
        shutdown::stopLibraryOrExit(libraryController, result);
    }  // everything is saved and closed here
    qCInfo(lcApp) << "Exiting with code" << result;
    // Qt must not shut down under a background job still running. One stuck
    // in the system is not waited for forever: the program then ends at once,
    // with everything already saved.
    if (!background::waitForAll(3000)) {
        qCWarning(lcApp) << "Background work still running at exit; closing without waiting";
        std::_Exit(result);
    }
    return result;
}
