// Several music folders in one library: the collection on a music drive
// (only ever read) and a folder of new songs on this computer.
#include "BusTestPlayer.h"
#include "LibraryController.h"
#include "LibraryResultsModel.h"
#include "LibraryView.h"
#include "MainWindow.h"
#include "SettingsDialog.h"
#include "SongSettings.h"
#include "library/Catalogue.h"
#include "playlist/PlaylistStore.h"

#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QDirIterator>
#include <QFrame>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QtTest>

namespace {

void writeFile(const QString& path, const QByteArray& bytes)
{
    QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
    QFile file(path);
    QVERIFY2(file.open(QIODevice::WriteOnly), qPrintable(file.errorString()));
    QCOMPARE(file.write(bytes), qint64(bytes.size()));
}

// <root>/<rel>.mp3 and .cdg (and, for a made song, .fkslyrics).
void writeSong(const QString& root, const QString& rel, bool modernLyrics = false)
{
    writeFile(root + QLatin1Char('/') + rel + QStringLiteral(".mp3"), "audio " + rel.toUtf8());
    writeFile(root + QLatin1Char('/') + rel + QStringLiteral(".cdg"), "lyrics " + rel.toUtf8());
    if (modernLyrics)
        writeFile(root + QLatin1Char('/') + rel + QStringLiteral(".fkslyrics"), "{}");
}

// Every file and folder with its size, time and contents.
QVariantMap snapshot(const QString& root)
{
    QVariantMap result;
    QDirIterator iterator(root, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
                          QDirIterator::Subdirectories);
    while (iterator.hasNext()) {
        const QString path = iterator.next();
        const QFileInfo info(path);
        QVariantMap item;
        item.insert(QStringLiteral("dir"), info.isDir());
        item.insert(QStringLiteral("size"), info.size());
        item.insert(QStringLiteral("mtime"), info.lastModified().toMSecsSinceEpoch());
        if (info.isFile()) {
            QFile file(path);
            if (file.open(QIODevice::ReadOnly))
                item.insert(QStringLiteral("sha256"),
                            QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256));
        }
        result.insert(QDir(root).relativeFilePath(path), item);
    }
    return result;
}

// The music drive, as Frankie's is: nothing in it may be written.
void setReadOnly(const QString& root, bool readOnly)
{
    QDirIterator iterator(root, QDir::AllEntries | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    QStringList paths{root};
    while (iterator.hasNext())
        paths.append(iterator.next());
    for (const QString& path : std::as_const(paths)) {
        const bool dir = QFileInfo(path).isDir();
        QFile::Permissions permissions = QFile::ReadOwner | QFile::ReadUser;
        if (dir)
            permissions |= QFile::ExeOwner | QFile::ExeUser;
        if (!readOnly)
            permissions |= QFile::WriteOwner | QFile::WriteUser;
        QFile::setPermissions(path, permissions);
    }
}

const QString kSame = QStringLiteral("AT001-01 - Same Singer - Same Song");
const QString kDriveOnly = QStringLiteral("Discs/AT002-01 - Drive Singer - Drive Song");
const QString kNewSong = QStringLiteral("AT003-01 - New Singer - Made Song");

} // namespace

class TestMusicFolders : public QObject {
    Q_OBJECT

private slots:
    void init();
    void cleanup();
    void twoFoldersAreOneLibrary();
    void anUnpluggedDriveKeepsItsSongs();
    void aFolderTakenOutComesBackAsItWas();
    void foldersInsideEachOtherAreRefused();
    void rescanAllFindsNewSongs();
    void anOlderCatalogueGainsSeveralFolders();
    void correctionsStayWithTheirFolder();
    void rememberedSongsStayInTheirFolder();
    void playsStayWithTheirFolder();
    void aFolderTakenOutWhileWaitingIsNotChecked();
    void settingsListsTheFolders();

private:
    // The library with both folders, both checked.
    void openBoth(LibraryController& controller);
    void waitForScans(LibraryController& controller, QSignalSpy& finished, int count);
    qint64 songAt(const LibraryController& controller, const QString& root, const QString& rel) const;

    std::unique_ptr<QTemporaryDir> m_temporary;
    QString m_drive;  // the music drive (read-only)
    QString m_ssd;    // new songs on this computer
    QString m_database;
    QVariantMap m_driveBefore;
};

void TestMusicFolders::init()
{
    m_temporary = std::make_unique<QTemporaryDir>();
    QVERIFY(m_temporary->isValid());
    m_drive = Catalogue::canonicalPath(m_temporary->filePath(QStringLiteral("music-drive")));
    m_ssd = m_temporary->filePath(QStringLiteral("new-songs"));
    m_database = m_temporary->filePath(QStringLiteral("app/library.sqlite"));
    writeSong(m_temporary->filePath(QStringLiteral("music-drive")), kSame);
    writeSong(m_temporary->filePath(QStringLiteral("music-drive")), kDriveOnly);
    QVERIFY(QDir().mkpath(m_temporary->filePath(QStringLiteral("music-drive/Discs/Inner"))));
    m_drive = Catalogue::canonicalPath(m_temporary->filePath(QStringLiteral("music-drive")));
    writeSong(m_ssd, kSame);
    writeSong(m_ssd, kNewSong, true);
    m_ssd = Catalogue::canonicalPath(m_ssd);
    setReadOnly(m_drive, true);
    m_driveBefore = snapshot(m_drive);
}

void TestMusicFolders::cleanup()
{
    // Nothing on the music drive was written, renamed or added.
    if (QFileInfo(m_drive).isDir())
        QCOMPARE(snapshot(m_drive), m_driveBefore);
    setReadOnly(m_drive, false);
    m_temporary.reset();
}

void TestMusicFolders::waitForScans(LibraryController& controller, QSignalSpy& finished, int count)
{
    QTRY_VERIFY_WITH_TIMEOUT(finished.count() >= count && !controller.isScanning(), 20000);
    QTest::qWait(50);  // (a queued folder's turn starts from the event loop)
    QTRY_VERIFY_WITH_TIMEOUT(!controller.isScanning(), 20000);
}

qint64 TestMusicFolders::songAt(const LibraryController& controller, const QString& root,
                                const QString& rel) const
{
    return controller.findSongByMp3Path(root, rel + QStringLiteral(".mp3"));
}

void TestMusicFolders::openBoth(LibraryController& controller)
{
    QSignalSpy finished(&controller, &LibraryController::scanFinished);
    QVERIFY(controller.chooseRoot(m_drive));
    QString error;
    QVERIFY2(controller.addMusicFolder(m_ssd, &error), qPrintable(error));
    waitForScans(controller, finished, 2);
    QCOMPARE(controller.musicFolders().size(), 2);
}

void TestMusicFolders::twoFoldersAreOneLibrary()
{
    LibraryController controller(m_database);
    openBoth(controller);

    // One library: every song from both folders, searched together.
    QCOMPARE(controller.browse().size(), 4);
    QCOMPARE(controller.search(QStringLiteral("Drive Song"), 50).size(), 1);
    QCOMPARE(controller.search(QStringLiteral("Made Song"), 50).size(), 1);
    QVERIFY(controller.statusText().startsWith(QStringLiteral("4 songs")));

    // The same file name in both: two songs, each playing its own files.
    const qint64 onDrive = songAt(controller, m_drive, kSame);
    const qint64 onSsd = songAt(controller, m_ssd, kSame);
    QVERIFY(onDrive != 0 && onSsd != 0 && onDrive != onSsd);
    QCOMPARE(controller.search(QStringLiteral("Same Song"), 50).size(), 2);
    QVERIFY(controller.playbackPathsFor(onDrive).mp3Path.startsWith(m_drive + QLatin1Char('/')));
    QVERIFY(controller.playbackPathsFor(onSsd).mp3Path.startsWith(m_ssd + QLatin1Char('/')));

    // A made song (MP3 + CD+G + modern lyrics) from the computer's folder.
    const qint64 made = songAt(controller, m_ssd, kNewSong);
    const PlaybackPaths madePaths = controller.playbackPathsFor(made);
    QVERIFY(madePaths.playable());
    QVERIFY(QFileInfo::exists(QFileInfo(madePaths.mp3Path).dir().filePath(kNewSong + QStringLiteral(".fkslyrics"))));

    // A playlist with songs from both folders finds each one again.
    PlaylistStore playlists(m_temporary->filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    qint64 playlist = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Mixed"), &playlist));
    const QList<qint64> order{onSsd, onDrive, made, songAt(controller, m_drive, kDriveOnly)};
    for (const qint64 song : order)
        QVERIFY(playlists.addItem(playlist, *controller.songRef(song)));
    const QList<PlaylistEntry> entries = playlists.items(playlist);
    QCOMPARE(entries.size(), order.size());
    for (int i = 0; i < entries.size(); ++i)
        QCOMPARE(controller.resolvePlaylistSong(entries[i]).songId, order[i]);
}

void TestMusicFolders::anUnpluggedDriveKeepsItsSongs()
{
    LibraryController controller(m_database);
    openBoth(controller);
    const qint64 same = songAt(controller, m_drive, kSame);
    const qint64 driveOnly = songAt(controller, m_drive, kDriveOnly);
    const qint64 made = songAt(controller, m_ssd, kNewSong);
    PlaylistStore playlists(m_temporary->filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    qint64 playlist = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Friday"), &playlist));
    QVERIFY(playlists.addItem(playlist, *controller.songRef(driveOnly)));
    QVERIFY(playlists.addItem(playlist, *controller.songRef(made)));

    // Unplugged.
    const QString away = m_drive + QStringLiteral(".away");
    QVERIFY(QDir().rename(m_drive, away));
    controller.recheckRoot();
    QVERIFY(!controller.isScanning());
    QVERIFY(controller.isRootConnected());  // the computer's folder still is
    QVERIFY(!controller.songFolderConnected(driveOnly));
    QVERIFY(controller.songFolderConnected(made));
    QVERIFY2(controller.statusText().contains(QStringLiteral("not connected")), qPrintable(controller.statusText()));
    // Its songs are still listed, shown as not available; the others play.
    const QList<CatalogueSearchRow> rows = controller.browse();
    QCOMPARE(rows.size(), 4);
    for (const CatalogueSearchRow& row : rows) {
        const bool onDrive = row.songId == same || row.songId == driveOnly;
        QCOMPARE(row.playable, !onDrive);
    }
    LibraryResultsModel model;
    model.setRows(rows);
    int notConnected = 0;
    for (int row = 0; row < model.songCount(); ++row)
        notConnected += model.index(row, LibraryResultsModel::DiscColumn).data().toString()
            == QStringLiteral("Not connected");
    QCOMPARE(notConnected, 2);
    // The playlist keeps it.
    const QList<PlaylistEntry> entries = playlists.items(playlist);
    QCOMPARE(controller.resolvePlaylistSong(entries[0]).songId, driveOnly);
    QCOMPARE(controller.resolvePlaylistSong(entries[1]).songId, made);

    // Plugged in again: checked, not imported again (the same songs, and no
    // file is read as changed).
    QVERIFY(QDir().rename(away, m_drive));
    QSignalSpy finished(&controller, &LibraryController::scanFinished);
    controller.recheckRoot();
    waitForScans(controller, finished, 1);
    QCOMPARE(finished.count(), 1);
    const QVariantMap summary = finished.last().first().toMap();
    QCOMPARE(Catalogue::canonicalPath(summary.value(QStringLiteral("root")).toString()), m_drive);
    QCOMPARE(summary.value(QStringLiteral("status")).toString(), QStringLiteral("completed"));
    QCOMPARE(summary.value(QStringLiteral("counts")).toMap().value(QStringLiteral("changed")).toLongLong(), 0);
    QCOMPARE(songAt(controller, m_drive, kSame), same);
    QCOMPARE(songAt(controller, m_drive, kDriveOnly), driveOnly);
    for (const CatalogueSearchRow& row : controller.browse())
        QVERIFY(row.playable);
    QVERIFY(controller.songFolderConnected(driveOnly));
    QVERIFY(controller.statusText().startsWith(QStringLiteral("4 songs")));
    QVERIFY(!controller.statusText().contains(QStringLiteral("not connected")));
}

void TestMusicFolders::aFolderTakenOutComesBackAsItWas()
{
    LibraryController controller(m_database);
    openBoth(controller);
    const QVariantMap ssdBefore = snapshot(m_ssd);
    const qint64 made = songAt(controller, m_ssd, kNewSong);
    const CatalogueRoot ssd = controller.musicFolders().last();
    QCOMPARE(ssd.path, m_ssd);

    QVERIFY(controller.removeMusicFolder(ssd.id));
    QCOMPARE(controller.musicFolders().size(), 1);
    QCOMPARE(controller.browse().size(), 2);  // only the drive's
    QVERIFY(controller.search(QStringLiteral("Made Song"), 50).isEmpty());
    QCOMPARE(snapshot(m_ssd), ssdBefore);  // nothing deleted

    QSignalSpy finished(&controller, &LibraryController::scanFinished);
    QVERIFY(controller.addMusicFolder(m_ssd));
    waitForScans(controller, finished, 1);
    QCOMPARE(controller.browse().size(), 4);
    QCOMPARE(songAt(controller, m_ssd, kNewSong), made);  // the same song as before
    QCOMPARE(controller.musicFolders().last().id, ssd.id);
}

void TestMusicFolders::foldersInsideEachOtherAreRefused()
{
    LibraryController controller(m_database);
    openBoth(controller);
    QString error;
    QVERIFY(!controller.addMusicFolder(m_drive, &error));
    QCOMPARE(error, QStringLiteral("That folder is already in the library."));
    QVERIFY(!controller.addMusicFolder(m_drive + QStringLiteral("/Discs/Inner"), &error));
    QVERIFY2(error.startsWith(QStringLiteral("That folder is inside")), qPrintable(error));
    QVERIFY(!controller.addMusicFolder(m_temporary->path(), &error));
    QVERIFY2(error.startsWith(QStringLiteral("That folder is inside")), qPrintable(error));
    QCOMPARE(controller.musicFolders().size(), 2);
}

void TestMusicFolders::rescanAllFindsNewSongs()
{
    LibraryController controller(m_database);
    openBoth(controller);
    // A song sent from a phone into the computer's folder.
    writeSong(m_ssd, QStringLiteral("AT004-01 - Phone Singer - Sent Song"), true);
    QSignalSpy finished(&controller, &LibraryController::scanFinished);
    controller.requestRefreshScan();
    waitForScans(controller, finished, 2);
    QCOMPARE(finished.count(), 2);  // each folder, in turn
    QCOMPARE(controller.search(QStringLiteral("Sent Song"), 50).size(), 1);
    QCOMPARE(controller.browse().size(), 5);

    // One folder on its own.
    writeSong(m_ssd, QStringLiteral("AT005-01 - Phone Singer - Second Song"));
    finished.clear();
    controller.rescanFolder(controller.musicFolders().last().id);
    waitForScans(controller, finished, 1);
    QCOMPARE(finished.count(), 1);
    QCOMPARE(controller.browse().size(), 6);
}

void TestMusicFolders::anOlderCatalogueGainsSeveralFolders()
{
    qint64 driveSong = 0;
    {
        LibraryController controller(m_database);
        QSignalSpy finished(&controller, &LibraryController::scanFinished);
        QVERIFY(controller.chooseRoot(m_drive));
        waitForScans(controller, finished, 1);
        driveSong = songAt(controller, m_drive, kDriveOnly);
        QVERIFY(driveSong != 0);
    }
    {
        // As v0.1 left it: one active folder only, and no names.
        QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("older"));
        db.setDatabaseName(m_database);
        QVERIFY(db.open());
        QSqlQuery query(db);
        QVERIFY2(query.exec(QStringLiteral("ALTER TABLE library_roots DROP COLUMN name")),
                 qPrintable(query.lastError().text()));
        QVERIFY(query.exec(QStringLiteral(
            "CREATE UNIQUE INDEX idx_library_roots_one_active ON library_roots(active) WHERE active=1")));
        query.finish();
        db.close();
    }
    QSqlDatabase::removeDatabase(QStringLiteral("older"));

    LibraryController controller(m_database);
    QVERIFY(controller.isAvailable());
    QCOMPARE(controller.musicFolders().size(), 1);
    QCOMPARE(controller.musicFolders().first().path, m_drive);
    QCOMPARE(songAt(controller, m_drive, kDriveOnly), driveSong);
    QSignalSpy finished(&controller, &LibraryController::scanFinished);
    QString error;
    QVERIFY2(controller.addMusicFolder(m_ssd, &error), qPrintable(error));
    waitForScans(controller, finished, 1);
    QCOMPARE(controller.musicFolders().size(), 2);
    QCOMPARE(controller.browse().size(), 4);
    QVERIFY(controller.renameMusicFolder(controller.musicFolders().first().id, QStringLiteral("Music drive")));
    QCOMPARE(controller.musicFolders().first().displayName(), QStringLiteral("Music drive"));
    QCOMPARE(controller.musicFolders().last().displayName(), QStringLiteral("new-songs"));
}

// A folder taken out of the library keeps its songs' corrections: they are
// not given to a song of the same name in another folder, and come back
// with it.
void TestMusicFolders::correctionsStayWithTheirFolder()
{
    LibraryController controller(m_database, {}, m_temporary->filePath(QStringLiteral("app/overrides.sqlite")));
    openBoth(controller);
    const qint64 onDrive = songAt(controller, m_drive, kSame);
    const qint64 onSsd = songAt(controller, m_ssd, kSame);
    QString error;
    QVERIFY2(controller.setManualOverride(onDrive, QStringLiteral("Corrected Singer"),
                                          QStringLiteral("Corrected Song"), &error), qPrintable(error));
    QCOMPARE(controller.songRef(onDrive)->title, QStringLiteral("Corrected Song"));
    QCOMPARE(controller.songRef(onSsd)->title, QStringLiteral("Same Song"));

    QVERIFY(controller.removeMusicFolder(controller.musicFolders().first().id));
    QSignalSpy finished(&controller, &LibraryController::scanFinished);
    controller.requestRefreshScan();  // the other folder, with every correction applied again
    waitForScans(controller, finished, 1);
    QCOMPARE(controller.songRef(onSsd)->title, QStringLiteral("Same Song"));
    QVERIFY(controller.search(QStringLiteral("Corrected Song"), 50).isEmpty());

    finished.clear();
    QVERIFY(controller.addMusicFolder(m_drive));
    waitForScans(controller, finished, 1);
    QCOMPARE(songAt(controller, m_drive, kSame), onDrive);
    QCOMPARE(controller.songRef(onDrive)->title, QStringLiteral("Corrected Song"));
    QCOMPARE(controller.songRef(onSsd)->title, QStringLiteral("Same Song"));
    QCOMPARE(controller.search(QStringLiteral("Corrected Song"), 50).size(), 1);
}

// Key/Tempo is remembered by file: an unplugged drive's song is never taken
// for the song of the same name in the computer's folder.
void TestMusicFolders::rememberedSongsStayInTheirFolder()
{
    LibraryController controller(m_database);
    openBoth(controller);
    const qint64 onDrive = songAt(controller, m_drive, kSame);
    const QString remembered = m_drive + QLatin1Char('/') + kSame + QStringLiteral(".mp3");
    const QString away = m_drive + QStringLiteral(".away");
    QVERIFY(QDir().rename(m_drive, away));
    controller.recheckRoot();
    const QHash<QString, qint64> found = controller.songIdsForRememberedFiles({remembered});
    QVERIFY(QDir().rename(away, m_drive));
    QCOMPARE(found.value(remembered), onDrive);
}

// Plays are counted for the song played: the same name and sizes in the
// other folder are not given them.
void TestMusicFolders::playsStayWithTheirFolder()
{
    LibraryController controller(m_database, {}, {}, nullptr, {},
                                 m_temporary->filePath(QStringLiteral("app/user-state.sqlite")));
    openBoth(controller);
    const qint64 onDrive = songAt(controller, m_drive, kSame);
    const qint64 onSsd = songAt(controller, m_ssd, kSame);
    const PlaybackPaths paths = controller.playbackPathsFor(onDrive);
    QCOMPARE(QFileInfo(paths.mp3Path).size(), QFileInfo(m_ssd + QLatin1Char('/') + kSame + QStringLiteral(".mp3")).size());
    controller.recordPlay(onDrive, QStringLiteral("drive-same-song"), paths.mp3Path, paths.graphicsPath);
    QTRY_COMPARE(controller.playStats(onDrive).playCount, 1);
    QSignalSpy finished(&controller, &LibraryController::scanFinished);
    controller.requestRefreshScan();  // each scan projects the play history again
    waitForScans(controller, finished, 2);
    QCOMPARE(controller.playStats(onDrive).playCount, 1);
    QCOMPARE(controller.playStats(onSsd).playCount, 0);
}

// Changes to the folders are made at once while another is checked, and a
// folder taken out while waiting for its turn is never looked at.
void TestMusicFolders::aFolderTakenOutWhileWaitingIsNotChecked()
{
    LibraryController controller(m_database);
    controller.setScanReadDelayForTesting(40);
    QSignalSpy finished(&controller, &LibraryController::scanFinished);
    QVERIFY(controller.chooseRoot(m_drive));
    QVERIFY(controller.isScanning());
    QVERIFY(controller.addMusicFolder(m_ssd));
    QElapsedTimer quick;
    quick.start();
    const qint64 ssdId = controller.musicFolders().last().id;
    QVERIFY(controller.renameMusicFolder(ssdId, QStringLiteral("New songs")));
    QVERIFY(controller.removeMusicFolder(ssdId));
    QVERIFY2(quick.elapsed() < 2000, qPrintable(QString::number(quick.elapsed())));
    QVERIFY(controller.isScanning());  // the drive, still
    controller.rescanFolder(ssdId);    // not in the library: nothing
    waitForScans(controller, finished, 1);
    QTest::qWait(200);
    for (const QList<QVariant>& arguments : std::as_const(finished)) {
        QCOMPARE(Catalogue::canonicalPath(arguments.first().toMap().value(QStringLiteral("root")).toString()),
                 m_drive);
    }
    QCOMPARE(songAt(controller, m_ssd, kNewSong), 0);
    QCOMPARE(controller.browse().size(), 2);
}

void TestMusicFolders::settingsListsTheFolders()
{
    LibraryController controller(m_database);
    openBoth(controller);
    PlaylistStore playlists(m_temporary->filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    BusTestPlayer player;
    SongSettingsStore settings(m_temporary->filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));

    // Rescan on the Library screen.
    LibraryView* library = window.libraryView();
    QVERIFY(library->rescanButton()->isVisible());
    QSignalSpy finished(&controller, &LibraryController::scanFinished);
    QTest::mouseClick(library->rescanButton(), Qt::LeftButton);
    waitForScans(controller, finished, 2);

    SettingsDialog* dialog = window.openSettings();
    QVERIFY(dialog);
    dialog->showPage(QStringLiteral("Library"));
    const auto rows = [dialog] {
        return dialog->musicFolderList()->findChildren<QFrame*>(QStringLiteral("musicFolder"));
    };
    QTRY_COMPARE(rows().size(), 2);
    // Named by the user (the folder's own name until then).
    auto* name = rows().first()->findChild<QLineEdit*>(QStringLiteral("folderName"));
    QCOMPARE(name->placeholderText(), QStringLiteral("music-drive"));
    name->setText(QStringLiteral("Music drive"));
    emit name->editingFinished();
    QCOMPARE(controller.musicFolders().first().name, QStringLiteral("Music drive"));

    // Removed (asked first), then added again.
    QString asked;
    dialog->setRemoveFolderConfirmation([&asked](const QString& folder) {
        asked = folder;
        return true;
    });
    QTest::mouseClick(rows().last()->findChild<QPushButton*>(QStringLiteral("folderRemove")), Qt::LeftButton);
    QCOMPARE(asked, QStringLiteral("new-songs"));
    QCOMPARE(controller.musicFolders().size(), 1);
    QTRY_COMPARE(rows().size(), 1);
    QVERIFY(dialog->musicFolderMessage()->text().contains(QStringLiteral("Nothing was deleted")));
    QVERIFY(QFileInfo::exists(m_ssd + QLatin1Char('/') + kNewSong + QStringLiteral(".mp3")));

    dialog->setFolderChooser([this](QWidget*) { return m_ssd; });
    QPushButton* add = nullptr;
    for (QPushButton* button : dialog->findChildren<QPushButton*>()) {
        if (button->text().startsWith(QStringLiteral("Add a Music Folder")))
            add = button;
    }
    QVERIFY(add);
    finished.clear();
    QTest::mouseClick(add, Qt::LeftButton);
    QCOMPARE(controller.musicFolders().size(), 2);
    waitForScans(controller, finished, 1);
    QTRY_COMPARE(rows().size(), 2);
    dialog->close();
}

QTEST_MAIN(TestMusicFolders)
#include "tst_musicfolders.moc"
