#include "BusTestPlayer.h"
#include "LibraryController.h"
#include "LibraryResultsModel.h"
#include "LibraryView.h"
#include "MainWindow.h"
#include "PlaylistView.h"
#include "SongPair.h"
#include "SongSettings.h"
#include "TestMedia.h"
#include "playlist/PlaylistPlayback.h"
#include "playlist/PlaylistStore.h"
#include "ui/NowPlayingLine.h"
#include "ui/Theme.h"

#include <QComboBox>
#include <QDir>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QElapsedTimer>
#include <QFile>
#include <QFrame>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMimeData>
#include <QPushButton>
#include <QScrollBar>
#include <QSet>
#include <QSignalSpy>
#include <QSqlQuery>
#include <QHeaderView>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTreeView>
#include <QtTest>

#include <cmath>
#include <utility>
#include <memory>

class PlaylistStoreTestAccess {
public:
    static bool setSongId(PlaylistStore& store, qint64 itemId, qint64 songId)
    {
        QSqlQuery query(store.m_database);
        query.prepare(QStringLiteral("UPDATE playlist_items SET song_id=? WHERE id=?"));
        query.addBindValue(songId);
        query.addBindValue(itemId);
        return query.exec();
    }

    static bool setSnapshotMetadata(PlaylistStore& store, qint64 itemId,
                                    const QString& title, const QString& discId,
                                    int track)
    {
        QSqlQuery query(store.m_database);
        query.prepare(QStringLiteral(
            "UPDATE playlist_items SET title=?,disc_id=?,track=? WHERE id=?"));
        query.addBindValue(title);
        query.addBindValue(discId);
        query.addBindValue(track);
        query.addBindValue(itemId);
        return query.exec();
    }

    static bool makeReadOnly(PlaylistStore& store)
    {
        QSqlQuery query(store.m_database);
        return query.exec(QStringLiteral("PRAGMA query_only=ON"));
    }
};

namespace {

struct LibrarySongs {
    QString firstMp3;
    QString secondMp3;
    QString thirdMp3;
    QString fourthMp3;
    qint64 firstId = 0;
    qint64 secondId = 0;
    qint64 thirdId = 0;
    qint64 fourthId = 0;
};

bool writeSong(const QString& base, int durationMs)
{
    return testmedia::writeMp3(base + QStringLiteral(".mp3"), durationMs)
        && testmedia::writeCdg(base + QStringLiteral(".cdg"),
                               testmedia::markerCdg(durationMs, qMax(50, durationMs / 3)));
}

LibrarySongs prepareLibraryAt(const QString& root, LibraryController& controller)
{
    LibrarySongs songs;
    const QString first = root + QStringLiteral("/PV001-01 - Test Singer - First Song");
    const QString second = root + QStringLiteral("/PV001-02 - Test Singer - Second Song");
    const QString third = root + QStringLiteral("/PV001-03 - Test Singer - Third Song");
    const QString fourth = root + QStringLiteral("/PV001-04 - Test Singer - Fourth Song");
    songs.firstMp3 = first + QStringLiteral(".mp3");
    songs.secondMp3 = second + QStringLiteral(".mp3");
    songs.thirdMp3 = third + QStringLiteral(".mp3");
    songs.fourthMp3 = fourth + QStringLiteral(".mp3");
    if (!QDir().mkpath(root)
        || !writeSong(first, 450)
        || !writeSong(second, 1200)
        || !writeSong(third, 450)
        || !writeSong(fourth, 450))
        qFatal("Could not make synthetic playlist-view media");
    QSignalSpy ready(&controller, &LibraryController::libraryReady);
    QSignalSpy finished(&controller, &LibraryController::scanFinished);
    if (!controller.chooseRoot(root))
        qFatal("Could not choose synthetic library root");
    if (ready.count() == 0 && !ready.wait(5000))
        qFatal("Synthetic library scan did not become ready");
    if (finished.count() == 0 && !finished.wait(5000))
        qFatal("Synthetic library scan did not finish");
    const auto firstRows = controller.search(QStringLiteral("First Song"), 10);
    const auto secondRows = controller.search(QStringLiteral("Second Song"), 10);
    const auto thirdRows = controller.search(QStringLiteral("Third Song"), 10);
    const auto fourthRows = controller.search(QStringLiteral("Fourth Song"), 10);
    if (firstRows.size() != 1 || secondRows.size() != 1
        || thirdRows.size() != 1 || fourthRows.size() != 1)
        qFatal("Synthetic playlist-view songs were not searchable");
    songs.firstId = firstRows.first().songId;
    songs.secondId = secondRows.first().songId;
    songs.thirdId = thirdRows.first().songId;
    songs.fourthId = fourthRows.first().songId;
    return songs;
}

LibrarySongs prepareLibrary(QTemporaryDir& temporary, LibraryController& controller)
{
    return prepareLibraryAt(temporary.filePath(QStringLiteral("music")), controller);
}

qint64 addSong(PlaylistStore& store, LibraryController& controller,
               qint64 playlistId, qint64 songId)
{
    const auto ref = controller.songRef(songId);
    if (!ref)
        qFatal("Could not build playlist song snapshot");
    qint64 itemId = 0;
    if (!store.addItem(playlistId, *ref, &itemId))
        qFatal("Could not add synthetic playlist item");
    return itemId;
}

bool sameFile(const QString& first, const QString& second)
{
    return QFileInfo(first).canonicalFilePath() == QFileInfo(second).canonicalFilePath();
}

void setLibraryInUse(LibraryView* library)
{
    QTest::mouseClick(library->searchBox(), Qt::LeftButton);
    QVERIFY(library->isActive());
}

int libraryRowForSongId(const LibraryView* view, qint64 songId)
{
    const QAbstractItemModel* model = view->resultsList()->model();
    for (int row = 0; row < model->rowCount(); ++row) {
        if (model->index(row, 0).data(LibraryResultsModel::SongIdRole).toLongLong()
            == songId)
            return row;
    }
    return -1;
}

QList<qint64> itemIds(const PlaylistStore& store, qint64 playlistId)
{
    QList<qint64> result;
    for (const PlaylistEntry& entry : store.items(playlistId))
        result.append(entry.itemId);
    return result;
}

QList<qint64> songIds(const PlaylistStore& store, qint64 playlistId)
{
    QList<qint64> result;
    for (const PlaylistEntry& entry : store.items(playlistId))
        result.append(entry.songId);
    return result;
}

bool sameEntries(const QList<PlaylistEntry>& first,
                 const QList<PlaylistEntry>& second)
{
    if (first.size() != second.size())
        return false;
    for (int i = 0; i < first.size(); ++i) {
        const PlaylistEntry& a = first.at(i);
        const PlaylistEntry& b = second.at(i);
        if (a.itemId != b.itemId || a.playlistId != b.playlistId
            || a.position != b.position || a.songId != b.songId
            || a.title != b.title || a.artist != b.artist
            || a.discId != b.discId || a.track != b.track
            || a.rootPath != b.rootPath || a.mp3RelPath != b.mp3RelPath)
            return false;
    }
    return true;
}

std::unique_ptr<QMimeData> itemMimeData(QAbstractItemView* list, int row)
{
    return std::unique_ptr<QMimeData>(
        list->model()->mimeData({list->model()->index(row, 0)}));
}

bool sendDrop(QWidget* viewport, const QPoint& position, const QMimeData* mimeData,
              Qt::DropActions actions = Qt::CopyAction)
{
    QDragEnterEvent enter(position, actions, mimeData,
                          Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(viewport, &enter);
    QDragMoveEvent move(position, actions, mimeData,
                        Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(viewport, &move);
    QDropEvent drop(QPointF(position), actions, mimeData,
                    Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(viewport, &drop);
    return enter.isAccepted() && move.isAccepted() && drop.isAccepted()
        && drop.dropAction() == Qt::CopyAction;
}

} // namespace

class TestPlaylistView : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void addAdministrationSwitchAndRestore();
    void removeDeclinedPreservesViewAndStore();
    void removeConfirmsBeforeMutationAndUsesCapturedItem();
    void removeOnlyOneOccurrenceKeepsLibraryFilesAndOtherPlaylist();
    void libraryDropsAppendAtTheBottom();
    void libraryDropsOfSeveralSongsAppendInOrder();
    void internalDropsMoveUpAndDown();
    void longPlaylistDragAutoScrollsAndUsesStoreDrop();
    void dropsWhilePlayingDoNotTouchPlayback();
    void dropWithoutDisplayedPlaylistIsRejected();
    void orderingAndDataChangesDoNotTouchPlayback();
    void nonPlaylistOriginsNeverAutoplay();
    void sameSongAutoplayDependsOnPlaylistOrigin();
    void playlistOriginSurvivesLibraryBrowsingAndPlaylistSwitch();
    void explicitPlayAutoplaySettingsAndFailureStates();
    void staleCatalogueIdsResolveBySnapshotAndRepair();
    void movedRootResolvesByUniqueActiveRelativePath();
    void movedRootRejectsRelativePathWithDifferentMetadata();
    void unresolvedAutoplayStopsWithVisibleFeedback();
    void pendingAutoplayCancelledBySynchronousStopAndPlay();
    void rejectedLoadsKeepPlayingContextAndAutoplaySuccessor();
    void resolvedPlaybackIgnoresSongIdCacheWriteFailure();
    void keyboardSelectionAndEscapeKeepPlayback();
    void homeScreenEnterNeverChangesTheSong();
    void presentationFollowsPaneInUseAndPlayback();
    void onlyThePaneInUsePaintsItsSelectionGold();
    void panesStayReadableOnALaptopScreenAtEveryScale();
    void playbackMarkerTracksActualState();
    void movingPastViewportKeepsSelectionFullyVisible();
    void stopAndBusErrorNeverAutoplayWithSuccessors();
    void autoplayOffLeavesFinishedSongLoaded();
    void reorderedSuccessorUsesCurrentOrder();
    void movingPlayingItemUsesItsNewSuccessor();
    void displayedPlaylistDoesNotChangePlaybackOrigin();
    void removedOrDeletedOriginDoesNotAdvance();
    void libraryRefreshPreservesPlaylistPosition();
    void unavailableStoreLeavesLibraryUsable();
    void playlistsHoldHundredsOfSongs();
    void aLongPlaylistPlainlyScrolls();
    void nextUpFollowsTheSongAutoplayWillPlay();
    void nextUpShowsOnlyForPlaylistAutoplay();
    void thePlayingRowIsShownOnceWhenAutoplayMovesOn();
    void autoplayStateIsShownInWords();
    void nextUpStepsAsideOnAShortLine();
    void nextUpNeverOutlivesWhatAutoplayWouldDo();
};

void TestPlaylistView::initTestCase()
{
    QString error;
    QVERIFY2(KaraokePlayer::initializeGStreamer(&error), qPrintable(error));
}

void TestPlaylistView::addAdministrationSwitchAndRestore()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));

    qint64 restoredId = 0;
    {
        MainWindow window(&player, &settings, &controller, &playlists);
        window.setShowErrorDialogs(false);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        PlaylistView* view = window.playlistView();
        QVERIFY(view->messageLabel()->text().contains(QStringLiteral("No playlists")));
        QVERIFY(!window.libraryView()->addToPlaylistButton()->isEnabled());

        view->setNamePrompt([](QWidget*, const QString&, const QString&) {
            return std::optional<QString>(QStringLiteral("Party"));
        });
        QTest::mouseClick(view->newButton(), Qt::LeftButton);
        QCOMPARE(view->playlistChooser()->count(), 1);
        QCOMPARE(view->playlistChooser()->currentText(), QStringLiteral("Party"));
        const qint64 partyId = view->displayedPlaylistId();

        window.libraryView()->searchBox()->setText(QStringLiteral("First Song"));
        QTRY_COMPARE(window.libraryView()->songResultCount(), 1);
        window.libraryView()->resultsList()->setCurrentIndex(
            window.libraryView()->resultsList()->model()->index(0, 0));
        QVERIFY(window.libraryView()->addToPlaylistButton()->isEnabled());
        QTest::mouseClick(window.libraryView()->addToPlaylistButton(), Qt::LeftButton);
        QCOMPARE(player.state(), KaraokePlayer::State::Empty);
        QCOMPARE(playlists.items(partyId).size(), 1);
        QCOMPARE(view->selectedItemId(), playlists.items(partyId).first().itemId);

        view->setNamePrompt([](QWidget*, const QString&, const QString&) {
            return std::optional<QString>(QStringLiteral("Renamed"));
        });
        QTest::mouseClick(view->renameButton(), Qt::LeftButton);
        QCOMPARE(view->playlistChooser()->currentText(), QStringLiteral("Renamed"));

        qint64 secondPlaylist = 0;
        QVERIFY(playlists.createPlaylist(QStringLiteral("Second"), &secondPlaylist));
        view->refresh();
        view->playlistChooser()->setCurrentIndex(1);
        QCOMPARE(view->displayedPlaylistId(), secondPlaylist);
        QCOMPARE(playlists.lastPlaylistId(), secondPlaylist);
        restoredId = secondPlaylist;

        view->setDeleteConfirmation([](QWidget*, const QString&) { return false; });
        QTest::mouseClick(view->deleteButton(), Qt::LeftButton);
        QVERIFY(playlists.playlist(secondPlaylist));
        view->setDeleteConfirmation([](QWidget*, const QString&) { return true; });
        QTest::mouseClick(view->deleteButton(), Qt::LeftButton);
        QVERIFY(!playlists.playlist(secondPlaylist));
        restoredId = partyId;
        QCOMPARE(view->displayedPlaylistId(), partyId);
        Q_UNUSED(songs)
    }

    QVERIFY(playlists.setLastPlaylistId(restoredId));
    BusTestPlayer secondPlayer;
    MainWindow restored(&secondPlayer, &settings, &controller, &playlists);
    QCOMPARE(restored.playlistView()->displayedPlaylistId(), restoredId);
}

void TestPlaylistView::removeDeclinedPreservesViewAndStore()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    qint64 playlistId = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Keep Everything"), &playlistId));
    for (int i = 0; i < 30; ++i)
        addSong(playlists, controller, playlistId,
                i % 2 ? songs.firstId : songs.secondId);

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.resize(900, 420);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    PlaylistView* view = window.playlistView();
    view->itemList()->setCurrentRow(20);
    view->itemList()->scrollToItem(view->itemList()->currentItem(),
                                   QAbstractItemView::PositionAtTop);
    QCoreApplication::processEvents();
    const QList<PlaylistEntry> beforeRows = playlists.items(playlistId);
    const QList<qint64> beforeIds = itemIds(playlists, playlistId);
    const auto beforePlaylist = playlists.playlist(playlistId);
    QVERIFY(beforePlaylist);
    const qint64 selectedId = view->selectedItemId();
    const int selectedRow = view->itemList()->currentRow();
    const int scroll = view->itemList()->verticalScrollBar()->value();
    QVERIFY(scroll > 0);

    bool asked = false;
    bool hookArgumentsCorrect = false;
    view->setRemoveConfirmation(
        [&](QWidget*, const QString& songText, const QString& playlistName) {
            asked = true;
            hookArgumentsCorrect = playlistName == QStringLiteral("Keep Everything")
                && !songText.startsWith(QStringLiteral("▶ "));
            return false;
        });
    QTest::mouseClick(view->removeButton(), Qt::LeftButton);

    QVERIFY(asked);
    QVERIFY(hookArgumentsCorrect);
    QVERIFY(sameEntries(playlists.items(playlistId), beforeRows));
    QCOMPARE(itemIds(playlists, playlistId), beforeIds);
    const auto afterPlaylist = playlists.playlist(playlistId);
    QVERIFY(afterPlaylist);
    QCOMPARE(afterPlaylist->updatedAt, beforePlaylist->updatedAt);
    QCOMPARE(afterPlaylist->itemCount, beforePlaylist->itemCount);
    QCOMPARE(view->itemList()->count(), beforeIds.size());
    QCOMPARE(view->selectedItemId(), selectedId);
    QCOMPARE(view->itemList()->currentRow(), selectedRow);
    QCOMPARE(view->itemList()->verticalScrollBar()->value(), scroll);
}

void TestPlaylistView::removeConfirmsBeforeMutationAndUsesCapturedItem()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    qint64 playlistId = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Confirm First"), &playlistId));
    addSong(playlists, controller, playlistId, songs.firstId);
    const qint64 removeId = addSong(playlists, controller, playlistId, songs.secondId);
    addSong(playlists, controller, playlistId, songs.thirdId);

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    PlaylistView* view = window.playlistView();
    view->itemList()->setCurrentRow(1);
    const QList<qint64> beforeIds = itemIds(playlists, playlistId);

    bool checkedBeforeConfirmation = false;
    view->setRemoveConfirmation(
        [&](QWidget*, const QString& songText, const QString& playlistName) {
            checkedBeforeConfirmation = playlists.item(removeId).has_value()
                && itemIds(playlists, playlistId) == beforeIds
                && view->itemList()->count() == beforeIds.size()
                && view->selectedItemId() == removeId
                && playlistName == QStringLiteral("Confirm First")
                && songText.contains(QStringLiteral("Second Song"))
                && !songText.startsWith(QStringLiteral("▶ "));
            return true;
        });
    QTest::mouseClick(view->removeButton(), Qt::LeftButton);

    QVERIFY(checkedBeforeConfirmation);
    QVERIFY(!playlists.item(removeId));
    QCOMPARE(itemIds(playlists, playlistId),
             QList<qint64>({beforeIds.at(0), beforeIds.at(2)}));
    QCOMPARE(view->itemList()->count(), 2);
    QCOMPARE(view->itemList()->currentRow(), 1);
    QCOMPARE(view->selectedItemId(), beforeIds.at(2));
}

void TestPlaylistView::removeOnlyOneOccurrenceKeepsLibraryFilesAndOtherPlaylist()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    qint64 firstPlaylist = 0;
    qint64 otherPlaylist = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Duplicates"), &firstPlaylist));
    QVERIFY(playlists.createPlaylist(QStringLiteral("Elsewhere"), &otherPlaylist));
    const qint64 removed = addSong(playlists, controller, firstPlaylist, songs.firstId);
    const qint64 remainingDuplicate =
        addSong(playlists, controller, firstPlaylist, songs.firstId);
    const qint64 otherOccurrence =
        addSong(playlists, controller, otherPlaylist, songs.firstId);

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    PlaylistView* view = window.playlistView();
    view->playlistChooser()->setCurrentIndex(0);
    view->itemList()->setCurrentRow(0);
    view->setRemoveConfirmation(
        [](QWidget*, const QString&, const QString&) { return true; });
    QTest::mouseClick(view->removeButton(), Qt::LeftButton);

    QVERIFY(!playlists.item(removed));
    QVERIFY(playlists.item(remainingDuplicate));
    QVERIFY(playlists.item(otherOccurrence));
    QCOMPARE(playlists.items(firstPlaylist).size(), 1);
    QCOMPARE(playlists.items(otherPlaylist).size(), 1);
    QVERIFY(controller.songRef(songs.firstId));
    QCOMPARE(controller.search(QStringLiteral("First Song"), 10).size(), 1);
    QVERIFY(QFileInfo::exists(songs.firstMp3));
    QVERIFY(QFileInfo::exists(QFileInfo(songs.firstMp3).path()
                              + QStringLiteral("/PV001-01 - Test Singer - First Song.cdg")));
}

void TestPlaylistView::libraryDropsAppendAtTheBottom()
{
    // Adding a song from the library means "add it to the playlist": it goes
    // to the end whichever row it is dropped on, so the order Frankie made
    // is never disturbed. (Songs dragged within the playlist still move to
    // the exact row: internalDropsMoveUpAndDown.)
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    const QString playlistsPath = temporary.filePath(QStringLiteral("app/playlists.sqlite"));
    auto playlists = std::make_unique<PlaylistStore>(playlistsPath);
    QVERIFY(playlists->open(nullptr, controller.libraryRoots()));
    QVERIFY(playlists->setAutoplay(true));
    qint64 playlistId = 0;
    QVERIFY(playlists->createPlaylist(QStringLiteral("Drop Targets"), &playlistId));
    qint64 emptyId = 0;
    QVERIFY(playlists->createPlaylist(QStringLiteral("Empty"), &emptyId));
    QVERIFY(playlists->setLastPlaylistId(playlistId));
    addSong(*playlists, controller, playlistId, songs.secondId);
    addSong(*playlists, controller, playlistId, songs.fourthId);
    addSong(*playlists, controller, playlistId, songs.thirdId);

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    auto window = std::make_unique<MainWindow>(&player, &settings, &controller, playlists.get());
    window->resize(1000, 700);
    window->show();
    QVERIFY(QTest::qWaitForWindowExposed(window.get()));
    LibraryView* library = window->libraryView();
    QVERIFY(library->resultsList()->dragEnabled());
    QCOMPARE(library->resultsList()->dragDropMode(), QAbstractItemView::DragOnly);
    QCOMPARE(library->resultsList()->defaultDropAction(), Qt::CopyAction);
    QVERIFY(!library->resultsList()->acceptDrops());
    PlaylistView* view = window->playlistView();
    QListWidget* list = view->itemList();
    QCoreApplication::processEvents();
    QCOMPARE(view->displayedPlaylistId(), playlistId);

    const auto dragged = [library](const QString& search) {
        library->searchBox()->setText(search);
        library->refreshSearch();
        return itemMimeData(library->resultsList(), 0);
    };
    auto first = dragged(QStringLiteral("First Song"));
    QVERIFY(first);
    QVERIFY(first->hasFormat(QStringLiteral("application/x-fks-song-id")));
    QVERIFY(!first->hasFormat(QStringLiteral("application/x-qabstractitemmodeldatalist")));

    QMimeData genericModelData;
    genericModelData.setData(QStringLiteral("application/x-qabstractitemmodeldatalist"),
                             QByteArray("not accepted"));
    QVERIFY(!sendDrop(list->viewport(), list->visualItemRect(list->item(0)).center(),
                      &genericModelData));
    QCOMPARE(songIds(*playlists, playlistId),
             QList<qint64>({songs.secondId, songs.fourthId, songs.thirdId}));

    // No line between rows: a library song does not go where it is dropped.
    QRect target = list->visualItemRect(list->item(0));
    QDragEnterEvent enter(target.center(), Qt::CopyAction, first.get(), Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(list->viewport(), &enter);
    QVERIFY(enter.isAccepted());
    QVERIFY(!list->showDropIndicator());
    QDragLeaveEvent leave;
    QCoreApplication::sendEvent(list->viewport(), &leave);

    // Over the first row (its upper half, which used to mean "before it").
    QVERIFY(sendDrop(list->viewport(), QPoint(target.center().x(), target.top() + 1), first.get()));
    QCOMPARE(songIds(*playlists, playlistId),
             QList<qint64>({songs.secondId, songs.fourthId, songs.thirdId, songs.firstId}));
    QCOMPARE(playlists->item(view->selectedItemId())->songId, songs.firstId);
    QCOMPARE(view->selectedItemId(), itemIds(*playlists, playlistId).last());

    // Over a middle row, either half.
    auto fourth = dragged(QStringLiteral("Fourth Song"));
    target = list->visualItemRect(list->item(1));
    QVERIFY(sendDrop(list->viewport(), QPoint(target.center().x(), target.top() + 1), fourth.get()));
    auto second = dragged(QStringLiteral("Second Song"));
    target = list->visualItemRect(list->item(2));
    QVERIFY(sendDrop(list->viewport(), QPoint(target.center().x(), target.bottom() - 1), second.get()));
    QCOMPARE(songIds(*playlists, playlistId),
             QList<qint64>({songs.secondId, songs.fourthId, songs.thirdId, songs.firstId,
                            songs.fourthId, songs.secondId}));

    // Over the last row, and below the songs.
    auto third = dragged(QStringLiteral("Third Song"));
    target = list->visualItemRect(list->item(list->count() - 1));
    QVERIFY(sendDrop(list->viewport(), QPoint(target.center().x(), target.top() + 1), third.get()));
    const int endY = list->visualItemRect(list->item(list->count() - 1)).bottom() + 8;
    const QPoint emptyPoint(list->viewport()->width() / 2, qMin(endY, list->viewport()->height() - 2));
    QVERIFY(!list->indexAt(emptyPoint).isValid());
    QVERIFY(sendDrop(list->viewport(), emptyPoint, first.get()));
    const QList<qint64> expected = {songs.secondId, songs.fourthId, songs.thirdId, songs.firstId,
                                    songs.fourthId, songs.secondId, songs.thirdId, songs.firstId};
    QCOMPARE(songIds(*playlists, playlistId), expected);
    QCOMPARE(list->count(), expected.size());
    QCOMPARE(playlists->item(view->selectedItemId())->songId, songs.firstId);
    QCOMPARE(list->currentRow(), list->count() - 1);
    // Moving a song within the playlist still shows where it will go.
    auto moving = itemMimeData(list, 0);
    QDragEnterEvent moveEnter(target.center(), Qt::CopyAction | Qt::MoveAction, moving.get(),
                              Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(list->viewport(), &moveEnter);
    QVERIFY(list->showDropIndicator());
    QCoreApplication::sendEvent(list->viewport(), &leave);

    // An empty playlist.
    view->playlistChooser()->setCurrentIndex(view->playlistChooser()->findData(emptyId));
    QCOMPARE(view->displayedPlaylistId(), emptyId);
    QCOMPARE(list->count(), 0);
    QVERIFY(sendDrop(list->viewport(), QPoint(list->viewport()->width() / 2, 10), second.get()));
    QCOMPARE(songIds(*playlists, emptyId), QList<qint64>({songs.secondId}));
    QCOMPARE(songIds(*playlists, playlistId), expected);  // the other playlist untouched

    // The stored order is the order after a restart, and the order Autoplay follows.
    const QList<qint64> storedItems = itemIds(*playlists, playlistId);
    window.reset();
    playlists.reset();
    PlaylistStore reopened(playlistsPath);
    QVERIFY(reopened.open(nullptr, controller.libraryRoots()));
    QCOMPARE(songIds(reopened, playlistId), expected);
    QCOMPARE(itemIds(reopened, playlistId), storedItems);
    QCOMPARE(songIds(reopened, emptyId), QList<qint64>({songs.secondId}));
    for (int i = 0; i + 1 < storedItems.size(); ++i) {
        const auto next = reopened.itemAfter(playlistId, storedItems.at(i));
        QVERIFY(next);
        QCOMPARE(next->itemId, storedItems.at(i + 1));
    }
    QVERIFY(!reopened.itemAfter(playlistId, storedItems.last()));

    // Autoplay from the song before the first one dropped plays the dropped song next.
    MainWindow restarted(&player, &settings, &controller, &reopened);
    restarted.show();
    QVERIFY(QTest::qWaitForWindowExposed(&restarted));
    PlaylistView* restartedView = restarted.playlistView();
    restartedView->playlistChooser()->setCurrentIndex(restartedView->playlistChooser()->findData(playlistId));
    QCOMPARE(restartedView->displayedPlaylistId(), playlistId);
    restartedView->itemList()->setCurrentRow(2);
    QCOMPARE(restartedView->selectedItemId(), storedItems.at(2));
    restartedView->playSelected();
    QTRY_COMPARE_WITH_TIMEOUT(restarted.playlistPlayback()->context()->itemId, storedItems.at(3), 8000);
    QVERIFY(sameFile(player.song().mp3Path, songs.firstMp3));
}

void TestPlaylistView::libraryDropsOfSeveralSongsAppendInOrder()
{
    // Several songs dropped at once go to the end in the order dragged,
    // all of them or none.
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    qint64 playlistId = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Several"), &playlistId));
    addSong(playlists, controller, playlistId, songs.secondId);
    addSong(playlists, controller, playlistId, songs.firstId);

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.resize(1000, 700);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    PlaylistView* view = window.playlistView();
    QListWidget* list = view->itemList();
    QCoreApplication::processEvents();

    // As the library writes them: every song in the order shown.
    LibraryView* library = window.libraryView();
    library->searchBox()->clear();
    library->refreshSearch();
    const QAbstractItemModel* model = library->resultsList()->model();
    const int fourthRow = libraryRowForSongId(library, songs.fourthId);
    const int thirdRow = libraryRowForSongId(library, songs.thirdId);
    QVERIFY(fourthRow >= 0 && thirdRow >= 0);
    std::unique_ptr<QMimeData> both(model->mimeData(
        {model->index(std::max(fourthRow, thirdRow), 0), model->index(std::min(fourthRow, thirdRow), 1),
         model->index(std::min(fourthRow, thirdRow), 0)}));
    const QList<qint64> shownOrder = fourthRow < thirdRow
        ? QList<qint64>({songs.fourthId, songs.thirdId})
        : QList<qint64>({songs.thirdId, songs.fourthId});
    QCOMPARE(both->data(QStringLiteral("application/x-fks-song-id")),
             QByteArray::number(shownOrder.at(0)) + ',' + QByteArray::number(shownOrder.at(1)));

    const QRect target = list->visualItemRect(list->item(0));
    QVERIFY(sendDrop(list->viewport(), QPoint(target.center().x(), target.top() + 1), both.get()));
    QCOMPARE(songIds(playlists, playlistId),
             QList<qint64>({songs.secondId, songs.firstId}) + shownOrder);
    QCOMPARE(playlists.item(view->selectedItemId())->songId, shownOrder.last());

    QMimeData three;
    three.setData(QStringLiteral("application/x-fks-song-id"),
                  QByteArray::number(songs.thirdId) + ',' + QByteArray::number(songs.secondId) + ','
                      + QByteArray::number(songs.thirdId));
    QVERIFY(sendDrop(list->viewport(), QPoint(target.center().x(), target.bottom() - 1), &three));
    QCOMPARE(songIds(playlists, playlistId),
             QList<qint64>({songs.secondId, songs.firstId}) + shownOrder
                 + QList<qint64>({songs.thirdId, songs.secondId, songs.thirdId}));

    // A song that is not in the library any more: nothing is added.
    const QList<qint64> before = itemIds(playlists, playlistId);
    QMimeData withMissing;
    withMissing.setData(QStringLiteral("application/x-fks-song-id"),
                        QByteArray::number(songs.firstId) + ",999999");
    QVERIFY(!sendDrop(list->viewport(), target.center(), &withMissing));
    QMimeData malformed;
    malformed.setData(QStringLiteral("application/x-fks-song-id"),
                      QByteArray::number(songs.firstId) + ",x");
    QVERIFY(!sendDrop(list->viewport(), target.center(), &malformed));
    QCOMPARE(itemIds(playlists, playlistId), before);
    QCOMPARE(list->count(), before.size());
}

void TestPlaylistView::internalDropsMoveUpAndDown()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    qint64 playlistId = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Reorder Drops"), &playlistId));
    const qint64 first = addSong(playlists, controller, playlistId, songs.firstId);
    const qint64 second = addSong(playlists, controller, playlistId, songs.secondId);
    const qint64 third = addSong(playlists, controller, playlistId, songs.thirdId);
    const qint64 fourth = addSong(playlists, controller, playlistId, songs.fourthId);

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    PlaylistView* view = window.playlistView();
    QListWidget* list = view->itemList();
    QCoreApplication::processEvents();

    auto moveUp = itemMimeData(list, 2);
    QVERIFY(moveUp);
    QVERIFY(moveUp->hasFormat(QStringLiteral("application/x-fks-playlist-item-id")));
    QRect target = list->visualItemRect(list->item(0));
    QVERIFY(sendDrop(list->viewport(), QPoint(target.center().x(), target.top() + 1),
                     moveUp.get(), Qt::CopyAction | Qt::MoveAction));
    QCOMPARE(itemIds(playlists, playlistId),
             QList<qint64>({third, first, second, fourth}));
    QCOMPARE(view->selectedItemId(), third);

    auto moveDown = itemMimeData(list, 0);
    QVERIFY(moveDown);
    target = list->visualItemRect(list->item(3));
    QVERIFY(sendDrop(list->viewport(), QPoint(target.center().x(), target.bottom() - 1),
                     moveDown.get(), Qt::CopyAction | Qt::MoveAction));
    QCOMPARE(itemIds(playlists, playlistId),
             QList<qint64>({first, second, fourth, third}));
    QCOMPARE(view->selectedItemId(), third);
    QCOMPARE(list->count(), 4);
}

void TestPlaylistView::longPlaylistDragAutoScrollsAndUsesStoreDrop()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    qint64 playlistId = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Long Reorder"), &playlistId));
    for (int i = 0; i < 60; ++i)
        addSong(playlists, controller, playlistId, songs.firstId);

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.resize(900, 600);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    PlaylistView* view = window.playlistView();
    QListWidget* list = view->itemList();
    QCoreApplication::processEvents();
    QCOMPARE(list->count(), 60);
    QVERIFY(list->showDropIndicator());
    QVERIFY(list->verticalScrollBar()->maximum() > 0);
    list->verticalScrollBar()->setValue(0);

    const QList<qint64> before = itemIds(playlists, playlistId);
    auto dragged = itemMimeData(list, 0);
    QVERIFY(dragged);
    QVERIFY(dragged->hasFormat(QStringLiteral("application/x-fks-playlist-item-id")));
    const Qt::DropActions actions = Qt::CopyAction | Qt::MoveAction;
    const QPoint edge(list->viewport()->width() / 2,
                      list->viewport()->height() - 3);
    QDragEnterEvent enter(edge, actions, dragged.get(),
                          Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(list->viewport(), &enter);
    QVERIFY(enter.isAccepted());
    QCOMPARE(enter.dropAction(), Qt::CopyAction);

    QElapsedTimer autoScrollTimer;
    autoScrollTimer.start();
    while (autoScrollTimer.elapsed() < 1000) {
        QDragMoveEvent move(edge, actions, dragged.get(),
                            Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(list->viewport(), &move);
        QVERIFY(move.isAccepted());
        QCOMPARE(move.dropAction(), Qt::CopyAction);
        QCoreApplication::processEvents();
        QTest::qWait(20);
    }
    QVERIFY2(list->verticalScrollBar()->value() > 0,
             "Dragging at the viewport edge did not auto-scroll the playlist");

    QDragMoveEvent finalMove(edge, actions, dragged.get(),
                             Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(list->viewport(), &finalMove);
    QVERIFY(finalMove.isAccepted());
    const QModelIndex targetIndex = list->indexAt(edge);
    QVERIFY(targetIndex.isValid());
    const QRect targetRect = list->visualRect(targetIndex);
    int targetRow = targetIndex.row()
        + (edge.y() < targetRect.top() + targetRect.height() / 2.0 ? 0 : 1);
    if (targetRow > 0)
        --targetRow;
    targetRow = qBound(0, targetRow, list->count() - 1);
    QList<qint64> expected = before;
    const qint64 draggedId = expected.takeFirst();
    expected.insert(targetRow, draggedId);

    QDropEvent drop(QPointF(edge), actions, dragged.get(),
                    Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(list->viewport(), &drop);
    QVERIFY(drop.isAccepted());
    QCOMPARE(drop.dropAction(), Qt::CopyAction);
    QCOMPARE(itemIds(playlists, playlistId), expected);
    QCOMPARE(list->count(), before.size());
    QCOMPARE(view->selectedItemId(), draggedId);
}

void TestPlaylistView::dropsWhilePlayingDoNotTouchPlayback()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    qint64 playlistId = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Playing Drops"), &playlistId));
    const qint64 playingItem = addSong(playlists, controller, playlistId, songs.secondId);
    addSong(playlists, controller, playlistId, songs.firstId);

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.resize(1000, 700);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    LibraryView* library = window.libraryView();
    library->searchBox()->setText(QStringLiteral("Third Song"));
    library->refreshSearch();
    auto libraryMime = itemMimeData(library->resultsList(), 0);
    QVERIFY(libraryMime);
    PlaylistView* view = window.playlistView();
    QListWidget* list = view->itemList();
    view->itemList()->setCurrentRow(0);
    QTest::mouseClick(view->playButton(), Qt::LeftButton);
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QCOMPARE(window.playlistPlayback()->context()->itemId, playingItem);
    player.setKeySemitones(2);
    player.setTempoPercent(104);
    QTest::qWait(100);
    const qint64 beforeLibraryDrop = player.positionMs();

    const QPoint emptyPoint(list->viewport()->width() / 2,
        list->visualItemRect(list->item(list->count() - 1)).bottom() + 8);
    QVERIFY(!list->indexAt(emptyPoint).isValid());
    QVERIFY(sendDrop(list->viewport(), emptyPoint, libraryMime.get()));
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QCOMPARE(window.playlistPlayback()->context()->itemId, playingItem);
    QVERIFY(player.positionMs() >= beforeLibraryDrop);
    QCOMPARE(player.keySemitones(), 2);
    QCOMPARE(player.tempoPercent(), 104);
    QVERIFY(sameFile(player.song().mp3Path, songs.secondMp3));

    auto internalMime = itemMimeData(list, 0);
    QVERIFY(internalMime);
    const qint64 beforeInternalDrop = player.positionMs();
    const QPoint newEnd(list->viewport()->width() / 2,
        list->visualItemRect(list->item(list->count() - 1)).bottom() + 8);
    QVERIFY(sendDrop(list->viewport(), newEnd, internalMime.get(),
                     Qt::CopyAction | Qt::MoveAction));
    QCOMPARE(itemIds(playlists, playlistId).last(), playingItem);
    QCOMPARE(view->selectedItemId(), playingItem);
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QCOMPARE(window.playlistPlayback()->context()->itemId, playingItem);
    QVERIFY(player.positionMs() >= beforeInternalDrop);
    QCOMPARE(player.keySemitones(), 2);
    QCOMPARE(player.tempoPercent(), 104);
    QVERIFY(sameFile(player.song().mp3Path, songs.secondMp3));
    player.stop();
}

void TestPlaylistView::dropWithoutDisplayedPlaylistIsRejected()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    LibraryView* library = window.libraryView();
    library->searchBox()->setText(QStringLiteral("First Song"));
    library->refreshSearch();
    auto mimeData = itemMimeData(library->resultsList(), 0);
    QVERIFY(mimeData);
    PlaylistView* view = window.playlistView();
    QCOMPARE(view->displayedPlaylistId(), 0);

    QVERIFY(!sendDrop(view->itemList()->viewport(), QPoint(4, 4), mimeData.get()));
    QCOMPARE(playlists.playlists().size(), 0);
    QCOMPARE(view->itemList()->count(), 0);
}

void TestPlaylistView::orderingAndDataChangesDoNotTouchPlayback()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    qint64 firstPlaylist = 0;
    qint64 secondPlaylist = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Long"), &firstPlaylist));
    QVERIFY(playlists.createPlaylist(QStringLiteral("Other"), &secondPlaylist));
    QList<qint64> itemIds;
    for (int i = 0; i < 18; ++i)
        itemIds.append(addSong(playlists, controller, firstPlaylist,
                               i % 2 ? songs.secondId : songs.firstId));

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.setShowErrorDialogs(false);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    PlaylistView* view = window.playlistView();
    view->itemList()->setCurrentRow(1);
    QTest::mouseClick(view->playButton(), Qt::LeftButton);
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    const QString playingPath = player.song().mp3Path;
    player.setKeySemitones(2);
    player.setTempoPercent(104);
    QTest::qWait(150);
    const qint64 before = player.positionMs();

    QTest::keyClick(&window, Qt::Key_Escape);
    view->itemList()->setCurrentRow(12);
    const qint64 selected = view->selectedItemId();
    view->itemList()->setFocus();
    QTest::keyClick(view->itemList(), Qt::Key_Up);
    QCOMPARE(view->selectedItemId(), selected);
    QCOMPARE(playlists.item(selected)->position, 11);
    QVERIFY(view->itemList()->visualItemRect(view->itemList()->currentItem())
                .intersects(view->itemList()->viewport()->rect()));
    QTest::keyClick(view->itemList(), Qt::Key_Down);
    QCOMPARE(playlists.item(selected)->position, 12);
    QTest::mouseClick(view->moveUpButton(), Qt::LeftButton);
    QCOMPARE(playlists.item(selected)->position, 11);
    QTest::mouseClick(view->moveDownButton(), Qt::LeftButton);
    QCOMPARE(playlists.item(selected)->position, 12);

    view->playlistChooser()->setCurrentIndex(1);
    view->playlistChooser()->setCurrentIndex(0);
    window.libraryView()->searchBox()->setText(QStringLiteral("First Song"));
    QTRY_COMPARE(window.libraryView()->songResultCount(), 1);
    window.libraryView()->resultsList()->setCurrentIndex(
        window.libraryView()->resultsList()->model()->index(0, 0));
    QTest::mouseClick(window.libraryView()->addToPlaylistButton(), Qt::LeftButton);
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QCOMPARE(player.song().mp3Path, playingPath);
    QVERIFY(player.positionMs() >= before);
    QCOMPARE(player.keySemitones(), 2);
    QCOMPARE(player.tempoPercent(), 104);

    view->itemList()->setCurrentRow(1);
    QCOMPARE(window.playlistPlayback()->context()->itemId, itemIds.at(1));
    view->setRemoveConfirmation(
        [](QWidget*, const QString&, const QString&) { return true; });
    QTest::mouseClick(view->removeButton(), Qt::LeftButton);
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QCOMPARE(player.song().mp3Path, playingPath);
}

void TestPlaylistView::nonPlaylistOriginsNeverAutoplay()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    QVERIFY(playlists.setAutoplay(true));
    qint64 playlistId = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("S then T"), &playlistId));
    addSong(playlists, controller, playlistId, songs.firstId);
    addSong(playlists, controller, playlistId, songs.secondId);

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    LibraryView* library = window.libraryView();
    library->searchBox()->clear();
    library->refreshSearch();
    const int firstRow = libraryRowForSongId(library, songs.firstId);
    QVERIFY(firstRow >= 0);
    library->resultsList()->setCurrentIndex(
        library->resultsList()->model()->index(firstRow, 0));
    QTest::mouseClick(library->singButton(), Qt::LeftButton);
    QVERIFY(!window.playlistPlayback()->context());
    QTest::mouseClick(window.playButton(), Qt::LeftButton);
    QTRY_COMPARE_WITH_TIMEOUT(player.state(), KaraokePlayer::State::Finished, 4000);
    QTest::qWait(50);
    QVERIFY(sameFile(player.song().mp3Path, songs.firstMp3));
    QVERIFY(!window.playlistPlayback()->context());

    QVERIFY(window.openSong(songs.firstMp3));
    QVERIFY(!window.playlistPlayback()->context());
    QTest::mouseClick(window.playButton(), Qt::LeftButton);
    QTRY_COMPARE_WITH_TIMEOUT(player.state(), KaraokePlayer::State::Finished, 4000);
    QTest::qWait(50);
    QVERIFY(sameFile(player.song().mp3Path, songs.firstMp3));
    QVERIFY(!window.playlistPlayback()->context());
}

void TestPlaylistView::sameSongAutoplayDependsOnPlaylistOrigin()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    QVERIFY(playlists.setAutoplay(true));
    qint64 playlistId = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Same S then T"), &playlistId));
    const qint64 firstItem = addSong(playlists, controller, playlistId, songs.firstId);
    const qint64 secondItem = addSong(playlists, controller, playlistId, songs.secondId);

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    LibraryView* library = window.libraryView();
    library->searchBox()->clear();
    library->refreshSearch();
    const int firstRow = libraryRowForSongId(library, songs.firstId);
    QVERIFY(firstRow >= 0);
    library->resultsList()->setCurrentIndex(
        library->resultsList()->model()->index(firstRow, 0));
    QTest::mouseClick(library->singButton(), Qt::LeftButton);
    QTest::mouseClick(window.playButton(), Qt::LeftButton);
    QTRY_COMPARE_WITH_TIMEOUT(player.state(), KaraokePlayer::State::Finished, 4000);
    QVERIFY(sameFile(player.song().mp3Path, songs.firstMp3));
    QVERIFY(!window.playlistPlayback()->context());

    PlaylistView* playlist = window.playlistView();
    playlist->itemList()->setCurrentRow(0);
    QTest::mouseClick(playlist->playButton(), Qt::LeftButton);
    QVERIFY(window.playlistPlayback()->context());
    QCOMPARE(window.playlistPlayback()->context()->itemId, firstItem);
    QTRY_VERIFY_WITH_TIMEOUT(window.playlistPlayback()->context()
                                 && window.playlistPlayback()->context()->itemId == secondItem,
                             4000);
    QTRY_COMPARE_WITH_TIMEOUT(player.state(), KaraokePlayer::State::Playing, 2000);
    QVERIFY(sameFile(player.song().mp3Path, songs.secondMp3));
    player.stop();
}

void TestPlaylistView::playlistOriginSurvivesLibraryBrowsingAndPlaylistSwitch()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    QVERIFY(playlists.setAutoplay(true));
    qint64 originPlaylist = 0;
    qint64 browsedPlaylist = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Origin S then T"), &originPlaylist));
    QVERIFY(playlists.createPlaylist(QStringLiteral("Browsed"), &browsedPlaylist));
    const qint64 originItem = addSong(
        playlists, controller, originPlaylist, songs.secondId);
    const qint64 successorItem = addSong(
        playlists, controller, originPlaylist, songs.thirdId);
    addSong(playlists, controller, browsedPlaylist, songs.fourthId);
    addSong(playlists, controller, browsedPlaylist, songs.firstId);

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    PlaylistView* playlist = window.playlistView();
    playlist->playlistChooser()->setCurrentIndex(0);
    playlist->itemList()->setCurrentRow(0);
    QTest::mouseClick(playlist->playButton(), Qt::LeftButton);
    QVERIFY(window.playlistPlayback()->context());
    QCOMPARE(window.playlistPlayback()->context()->itemId, originItem);

    QTest::keyClick(&window, Qt::Key_Escape);
    playlist->playlistChooser()->setCurrentIndex(1);
    playlist->itemList()->setCurrentRow(1);
    LibraryView* library = window.libraryView();
    library->searchBox()->clear();
    library->refreshSearch();
    const int otherRow = libraryRowForSongId(library, songs.fourthId);
    QVERIFY(otherRow >= 0);
    library->resultsList()->setCurrentIndex(
        library->resultsList()->model()->index(otherRow, 0));
    QVERIFY(window.playlistPlayback()->context());
    QCOMPARE(window.playlistPlayback()->context()->playlistId, originPlaylist);
    QCOMPARE(window.playlistPlayback()->context()->itemId, originItem);

    QTRY_VERIFY_WITH_TIMEOUT(window.playlistPlayback()->context()
                                 && window.playlistPlayback()->context()->itemId == successorItem,
                             5000);
    QTRY_COMPARE_WITH_TIMEOUT(player.state(), KaraokePlayer::State::Playing, 2000);
    QCOMPARE(window.playlistPlayback()->context()->playlistId, originPlaylist);
    QCOMPARE(playlist->displayedPlaylistId(), browsedPlaylist);
    QVERIFY(sameFile(player.song().mp3Path, songs.thirdMp3));
    player.stop();
}

void TestPlaylistView::explicitPlayAutoplaySettingsAndFailureStates()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    QVERIFY(playlists.setAutoplay(true));
    qint64 playlist = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Autoplay"), &playlist));
    const qint64 firstItem = addSong(playlists, controller, playlist, songs.firstId);
    const qint64 secondItem = addSong(playlists, controller, playlist, songs.secondId);

    const SongPairResult secondPair = resolveSongPair(songs.secondMp3);
    QVERIFY(secondPair.pair.isValid());
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    QVERIFY(settings.store(songIdentity(secondPair.pair), SongSettings{3, 112},
                           secondPair.pair));
    BusTestPlayer player;
    MainWindow window(&player, &settings, &controller, &playlists);
    window.setShowErrorDialogs(false);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    PlaylistView* view = window.playlistView();
    view->itemList()->setCurrentRow(0);

    bool secondEnteredPlayingWithSettings = false;
    connect(&player, &KaraokePlayer::stateChanged, this,
            [&](KaraokePlayer::State state) {
        if (state == KaraokePlayer::State::Playing
            && QFileInfo(player.song().mp3Path).canonicalFilePath()
                == QFileInfo(songs.secondMp3).canonicalFilePath()) {
            secondEnteredPlayingWithSettings = player.keySemitones() == 3
                && player.tempoPercent() == 112;
        }
    });
    QTest::mouseClick(view->playButton(), Qt::LeftButton);
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QCOMPARE(window.playlistPlayback()->context()->itemId, firstItem);
    QTRY_COMPARE_WITH_TIMEOUT(window.playlistPlayback()->context()->itemId,
                              secondItem, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(player.state(), KaraokePlayer::State::Playing, 2000);
    QVERIFY(secondEnteredPlayingWithSettings);
    QCOMPARE(player.keySemitones(), 3);
    QCOMPARE(player.tempoPercent(), 112);

    player.stop();

    // The same song in another playlist uses the same fingerprint settings.
    qint64 otherPlaylist = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Other"), &otherPlaylist));
    const qint64 duplicate = addSong(playlists, controller, otherPlaylist, songs.secondId);
    view->refresh();
    view->playlistChooser()->setCurrentIndex(1);
    view->itemList()->setCurrentRow(0);
    QTest::mouseClick(view->playButton(), Qt::LeftButton);
    QCOMPARE(window.playlistPlayback()->context()->itemId, duplicate);
    QCOMPARE(player.keySemitones(), 3);
    QCOMPARE(player.tempoPercent(), 112);

    QVERIFY(window.openSong(songs.firstMp3));
    QVERIFY(!window.playlistPlayback()->context());
}

void TestPlaylistView::staleCatalogueIdsResolveBySnapshotAndRepair()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    const QString root = temporary.filePath(QStringLiteral("music"));
    const QString cataloguePath = temporary.filePath(QStringLiteral("app/library.sqlite"));
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    qint64 playlistId = 0;
    QList<PlaylistEntry> staleEntries;

    {
        LibraryController original(cataloguePath);
        const LibrarySongs songs = prepareLibraryAt(root, original);
        QVERIFY(playlists.open(nullptr, original.libraryRoots()));
        QVERIFY(playlists.createPlaylist(QStringLiteral("Rebuilt"), &playlistId));
        addSong(playlists, original, playlistId, songs.firstId);
        addSong(playlists, original, playlistId, songs.secondId);
        addSong(playlists, original, playlistId, songs.thirdId);
        addSong(playlists, original, playlistId, songs.fourthId);
        staleEntries = playlists.items(playlistId);
    }

    QVERIFY(QFile::remove(cataloguePath));
    QFile::remove(cataloguePath + QStringLiteral("-wal"));
    QFile::remove(cataloguePath + QStringLiteral("-shm"));
    QVERIFY(QDir(root).removeRecursively());
    QVERIFY(QDir().mkpath(root));
    QVERIFY(writeSong(root + QStringLiteral("/AA000-00 - Other Singer - Extra Song"), 450));
    QVERIFY(writeSong(root + QStringLiteral("/PV001-04 - Test Singer - Fourth Song"), 450));
    QVERIFY(writeSong(root + QStringLiteral("/PV001-03 - Test Singer - Third Song"), 450));
    QVERIFY(writeSong(root + QStringLiteral("/PV001-02 - Test Singer - Second Song"), 1200));
    QVERIFY(writeSong(root + QStringLiteral("/PV001-01 - Test Singer - First Song"), 450));

    LibraryController rebuilt(cataloguePath);
    QSignalSpy ready(&rebuilt, &LibraryController::libraryReady);
    QSignalSpy finished(&rebuilt, &LibraryController::scanFinished);
    QVERIFY(rebuilt.chooseRoot(root));
    if (ready.count() == 0)
        QVERIFY(ready.wait(5000));
    if (finished.count() == 0)
        QVERIFY(finished.wait(5000));

    int collisionRow = -1;
    std::optional<SongRef> collidedSong;
    PlaylistSongResolution expected;
    for (int row = 0; row < staleEntries.size(); ++row) {
        const PlaylistEntry& entry = staleEntries.at(row);
        const auto currentAtOldId = rebuilt.songRef(entry.songId);
        if (currentAtOldId
            && !Catalogue::playlistSnapshotPathsMatch(
                entry.rootPath, entry.mp3RelPath,
                currentAtOldId->rootPath, currentAtOldId->mp3RelPath)) {
            collisionRow = row;
            collidedSong = currentAtOldId;
            expected = rebuilt.resolvePlaylistSong(entry);
            break;
        }
    }
    QVERIFY2(collisionRow >= 0,
             "Fresh scan must reuse an old song ID for a different song");
    QVERIFY(collidedSong);
    QVERIFY(expected);
    QVERIFY(expected.updateStoredSongId);
    QVERIFY(expected.songId != staleEntries.at(collisionRow).songId);

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &rebuilt, &playlists);
    window.setShowErrorDialogs(false);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    PlaylistView* view = window.playlistView();
    QCOMPARE(playlists.item(staleEntries.at(collisionRow).itemId)->songId,
             expected.songId);
    const QString displayed = view->itemList()->item(collisionRow)->text();
    QVERIFY(displayed.contains(staleEntries.at(collisionRow).title));
    QVERIFY(!displayed.contains(collidedSong->title));

    view->itemList()->setCurrentRow(collisionRow);
    QTest::mouseClick(view->playButton(), Qt::LeftButton);
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QVERIFY(sameFile(player.song().mp3Path,
                     QDir(root).filePath(staleEntries.at(collisionRow).mp3RelPath)));
    QCOMPARE(window.playlistPlayback()->context()->itemId,
             staleEntries.at(collisionRow).itemId);
    player.stop();
}

void TestPlaylistView::movedRootResolvesByUniqueActiveRelativePath()
{
    QTemporaryDir temporary;
    const QString originalRoot = temporary.filePath(QStringLiteral("old-drive"));
    const QString movedRoot = temporary.filePath(QStringLiteral("new-drive"));
    const QString cataloguePath = temporary.filePath(QStringLiteral("app/library.sqlite"));
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    qint64 playlistId = 0;
    qint64 itemId = 0;
    PlaylistEntry snapshot;

    {
        LibraryController original(cataloguePath);
        const LibrarySongs songs = prepareLibraryAt(originalRoot, original);
        QVERIFY(playlists.open(nullptr, original.libraryRoots()));
        QVERIFY(playlists.createPlaylist(QStringLiteral("Moved"), &playlistId));
        itemId = addSong(playlists, original, playlistId, songs.secondId);
        snapshot = *playlists.item(itemId);
    }

    QVERIFY(QFile::remove(cataloguePath));
    QFile::remove(cataloguePath + QStringLiteral("-wal"));
    QFile::remove(cataloguePath + QStringLiteral("-shm"));
    LibraryController moved(cataloguePath);
    QVERIFY(QDir().mkpath(movedRoot));
    QVERIFY(writeSong(movedRoot + QStringLiteral("/AA000-00 - Other Singer - Extra Song"),
                      450));
    const LibrarySongs movedSongs = prepareLibraryAt(movedRoot, moved);
    const PlaylistSongResolution resolution = moved.resolvePlaylistSong(snapshot);
    QCOMPARE(resolution.songId, movedSongs.secondId);
    QVERIFY(resolution.songId != snapshot.songId);
    QVERIFY(resolution.updateStoredSongId);

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &moved, &playlists);
    window.setShowErrorDialogs(false);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QCOMPARE(playlists.item(itemId)->songId, movedSongs.secondId);
    QCOMPARE(playlists.item(itemId)->rootPath, snapshot.rootPath);
    window.playlistView()->itemList()->setCurrentRow(0);
    QTest::mouseClick(window.playlistView()->playButton(), Qt::LeftButton);
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QVERIFY(sameFile(player.song().mp3Path, movedSongs.secondMp3));
    player.stop();
}

void TestPlaylistView::movedRootRejectsRelativePathWithDifferentMetadata()
{
    QTemporaryDir temporary;
    const QString originalRoot = temporary.filePath(QStringLiteral("old-drive"));
    const QString movedRoot = temporary.filePath(QStringLiteral("new-drive"));
    const QString cataloguePath = temporary.filePath(QStringLiteral("app/library.sqlite"));
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    qint64 playlistId = 0;
    qint64 itemId = 0;
    PlaylistEntry snapshot;

    {
        LibraryController original(cataloguePath);
        const LibrarySongs songs = prepareLibraryAt(originalRoot, original);
        QVERIFY(playlists.open(nullptr, original.libraryRoots()));
        QVERIFY(playlists.createPlaylist(QStringLiteral("Moved Different"), &playlistId));
        itemId = addSong(playlists, original, playlistId, songs.secondId);
        QVERIFY(PlaylistStoreTestAccess::setSnapshotMetadata(
            playlists, itemId, QStringLiteral("Snapshot Different Song"),
            QStringLiteral("OTHER"), 99));
        snapshot = *playlists.item(itemId);
    }

    QVERIFY(QFile::remove(cataloguePath));
    QFile::remove(cataloguePath + QStringLiteral("-wal"));
    QFile::remove(cataloguePath + QStringLiteral("-shm"));
    LibraryController moved(cataloguePath);
    const LibrarySongs movedSongs = prepareLibraryAt(movedRoot, moved);
    Q_UNUSED(movedSongs)
    QVERIFY(!moved.resolvePlaylistSong(snapshot));

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &moved, &playlists);
    window.setShowErrorDialogs(false);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    PlaylistView* view = window.playlistView();
    QCOMPARE(view->itemList()->count(), 1);
    QVERIFY(view->itemList()->item(0)->text().contains(
        QStringLiteral("Snapshot Different Song")));
    view->itemList()->setCurrentRow(0);
    QTest::mouseClick(view->playButton(), Qt::LeftButton);
    QCOMPARE(player.state(), KaraokePlayer::State::Empty);
    QVERIFY(!window.playlistPlayback()->context());
    QCOMPARE(window.statusText(), QStringLiteral("This song can't be found right now."));
}

void TestPlaylistView::resolvedPlaybackIgnoresSongIdCacheWriteFailure()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    qint64 playlistId = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Read Only Cache"), &playlistId));
    const qint64 itemId = addSong(playlists, controller, playlistId, songs.secondId);
    QVERIFY(PlaylistStoreTestAccess::setSongId(playlists, itemId, 999999));
    QVERIFY(PlaylistStoreTestAccess::makeReadOnly(playlists));

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.setShowErrorDialogs(false);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    PlaylistView* view = window.playlistView();
    QCOMPARE(playlists.item(itemId)->songId, 999999LL);
    view->itemList()->setCurrentRow(0);
    QTest::mouseClick(view->playButton(), Qt::LeftButton);
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QVERIFY(sameFile(player.song().mp3Path, songs.secondMp3));
    QCOMPARE(window.playlistPlayback()->context()->itemId, itemId);
    QCOMPARE(playlists.item(itemId)->songId, 999999LL);
    player.stop();
}

void TestPlaylistView::unresolvedAutoplayStopsWithVisibleFeedback()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    QVERIFY(playlists.setAutoplay(true));
    qint64 playlistId = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Missing"), &playlistId));
    const qint64 firstItem = addSong(playlists, controller, playlistId, songs.firstId);
    const SongRef missing{songs.secondId, QStringLiteral("Snapshot Missing Song"),
                          QStringLiteral("Snapshot Singer"), {}, 0,
                          controller.activeRoot().path,
                          QStringLiteral("missing/Snapshot Missing Song.mp3")};
    qint64 missingItem = 0;
    QVERIFY(playlists.addItem(playlistId, missing, &missingItem));
    addSong(playlists, controller, playlistId, songs.thirdId);

    BusTestPlayer player;
    QStringList playedPaths;
    connect(&player, &KaraokePlayer::stateChanged, this,
            [&](KaraokePlayer::State state) {
        if (state == KaraokePlayer::State::Playing)
            playedPaths.append(player.song().mp3Path);
    });
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.setShowErrorDialogs(false);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    PlaylistView* view = window.playlistView();
    QCOMPARE(view->itemList()->count(), 3);
    QVERIFY(view->itemList()->item(1)->text().contains(QStringLiteral("Snapshot Missing Song")));
    QVERIFY(!view->itemList()->item(1)->text().contains(QStringLiteral("Second Song")));

    view->itemList()->setCurrentRow(0);
    QTest::mouseClick(view->playButton(), Qt::LeftButton);
    QCOMPARE(window.playlistPlayback()->context()->itemId, firstItem);
    QTRY_COMPARE_WITH_TIMEOUT(player.state(), KaraokePlayer::State::Finished, 4000);
    QTRY_COMPARE(window.statusText(), QStringLiteral("This song can't be found right now."));
    QVERIFY(!window.lyricsVisible());
    QVERIFY(window.libraryVisible());
    QVERIFY(window.playlistPlayback()->context());
    QCOMPARE(window.playlistPlayback()->context()->itemId, firstItem);
    QVERIFY(sameFile(player.song().mp3Path, songs.firstMp3));
    QCOMPARE(playlists.item(missingItem)->songId, songs.secondId);
    for (const QString& path : std::as_const(playedPaths)) {
        QVERIFY(!sameFile(path, songs.secondMp3));
        QVERIFY(!sameFile(path, songs.thirdMp3));
    }
}

void TestPlaylistView::stopAndBusErrorNeverAutoplayWithSuccessors()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    QVERIFY(playlists.setAutoplay(true));
    qint64 playlistId = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Three"), &playlistId));
    const qint64 firstItem = addSong(playlists, controller, playlistId, songs.firstId);
    addSong(playlists, controller, playlistId, songs.secondId);
    addSong(playlists, controller, playlistId, songs.thirdId);

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.setShowErrorDialogs(false);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    PlaylistView* view = window.playlistView();
    view->itemList()->setCurrentRow(0);
    QTest::mouseClick(view->playButton(), Qt::LeftButton);
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QVERIFY(window.lyricsVisible());
    QTest::keyClick(&window, Qt::Key_Escape);
    QVERIFY(!window.lyricsVisible());
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QTest::keyClick(&window, Qt::Key_Return);
    QVERIFY(window.lyricsVisible());
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QTest::keyClick(&window, Qt::Key_Escape);
    QTest::mouseClick(window.stopButton(), Qt::LeftButton);
    QCOMPARE(player.state(), KaraokePlayer::State::Stopped);
    const int pastDuration = qMax(700, int(player.durationMs() + 250));
    QTest::qWait(pastDuration);
    QCOMPARE(player.state(), KaraokePlayer::State::Stopped);
    QVERIFY(sameFile(player.song().mp3Path, songs.firstMp3));
    QCOMPARE(window.playlistPlayback()->context()->playlistId, playlistId);
    QCOMPARE(window.playlistPlayback()->context()->itemId, firstItem);

    view->itemList()->setCurrentRow(0);
    QTest::mouseClick(view->playButton(), Qt::LeftButton);
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QVERIFY(player.postError());
    player.tick();
    QCOMPARE(player.state(), KaraokePlayer::State::Error);
    QTest::qWait(pastDuration);
    QCOMPARE(player.state(), KaraokePlayer::State::Error);
    QVERIFY(sameFile(player.song().mp3Path, songs.firstMp3));
    QCOMPARE(window.playlistPlayback()->context()->playlistId, playlistId);
    QCOMPARE(window.playlistPlayback()->context()->itemId, firstItem);
}

void TestPlaylistView::pendingAutoplayCancelledBySynchronousStopAndPlay()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    QVERIFY(playlists.setAutoplay(true));
    qint64 playlistId = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Cancel Pending"), &playlistId));
    const qint64 firstItem = addSong(playlists, controller, playlistId, songs.firstId);
    addSong(playlists, controller, playlistId, songs.secondId);
    addSong(playlists, controller, playlistId, songs.thirdId);

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.setShowErrorDialogs(false);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    PlaylistView* view = window.playlistView();

    bool stoppedAtFinished = false;
    const QMetaObject::Connection stopConnection = connect(
        &player, &KaraokePlayer::stateChanged, this,
        [&](KaraokePlayer::State state) {
            if (state == KaraokePlayer::State::Finished && !stoppedAtFinished) {
                stoppedAtFinished = true;
                // Stop is disabled at Finished, so model a stop arriving from any
                // other path before the queued autoplay request runs.
                player.stop();
            }
        });
    view->itemList()->setCurrentRow(0);
    QTest::mouseClick(view->playButton(), Qt::LeftButton);
    QTRY_VERIFY_WITH_TIMEOUT(stoppedAtFinished, 4000);
    QTRY_COMPARE(player.state(), KaraokePlayer::State::Stopped);
    QTest::qWait(100);
    QVERIFY(sameFile(player.song().mp3Path, songs.firstMp3));
    QCOMPARE(window.playlistPlayback()->context()->itemId, firstItem);
    disconnect(stopConnection);

    view->itemList()->setCurrentRow(0);
    bool replayedAtFinished = false;
    const QMetaObject::Connection playConnection = connect(
        &player, &KaraokePlayer::stateChanged, this,
        [&](KaraokePlayer::State state) {
            if (state == KaraokePlayer::State::Finished && !replayedAtFinished) {
                replayedAtFinished = true;
                window.playButton()->click();
            }
        });
    QTest::mouseClick(view->playButton(), Qt::LeftButton);
    QTRY_VERIFY_WITH_TIMEOUT(replayedAtFinished, 4000);
    QTRY_COMPARE(player.state(), KaraokePlayer::State::Playing);
    QTest::qWait(100);
    QVERIFY(sameFile(player.song().mp3Path, songs.firstMp3));
    QCOMPARE(window.playlistPlayback()->context()->itemId, firstItem);
    disconnect(playConnection);
    player.stop();
}

void TestPlaylistView::rejectedLoadsKeepPlayingContextAndAutoplaySuccessor()
{
    QTemporaryDir temporary;
    const QString root = temporary.filePath(QStringLiteral("music"));
    const QString disconnected = temporary.filePath(QStringLiteral("music-disconnected"));
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibraryAt(root, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    QVERIFY(playlists.setAutoplay(true));
    qint64 playingPlaylist = 0;
    qint64 missingPlaylist = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Playing"), &playingPlaylist));
    QVERIFY(playlists.createPlaylist(QStringLiteral("Missing"), &missingPlaylist));
    const qint64 playingItem = addSong(
        playlists, controller, playingPlaylist, songs.secondId);
    const qint64 successorItem = addSong(
        playlists, controller, playingPlaylist, songs.thirdId);
    const SongRef missing{999999, QStringLiteral("Unresolvable B"),
                          QStringLiteral("Missing Singer"), {}, 0,
                          root, QStringLiteral("missing/Unresolvable B.mp3")};
    QVERIFY(playlists.addItem(missingPlaylist, missing));
    // Present in the catalogue with both files on disk, but its lyrics file is
    // damaged, so KaraokePlayer::load() rejects it and keeps the current song.
    addSong(playlists, controller, missingPlaylist, songs.fourthId);
    {
        QFile damaged(QFileInfo(songs.fourthMp3).path() + QStringLiteral("/")
                      + QFileInfo(songs.fourthMp3).completeBaseName() + QStringLiteral(".cdg"));
        QVERIFY(damaged.open(QIODevice::WriteOnly | QIODevice::Truncate));
        damaged.write(QByteArray(96, char(0)));
    }

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.setShowErrorDialogs(false);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    PlaylistView* view = window.playlistView();
    view->playlistChooser()->setCurrentIndex(0);
    view->itemList()->setCurrentRow(0);
    QTest::mouseClick(view->playButton(), Qt::LeftButton);
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    player.pause();
    QCOMPARE(player.state(), KaraokePlayer::State::Paused);
    QCOMPARE(window.playlistPlayback()->context()->itemId, playingItem);

    view->playlistChooser()->setCurrentIndex(1);
    view->itemList()->setCurrentRow(0);
    QTest::mouseClick(view->playButton(), Qt::LeftButton);
    QCOMPARE(player.state(), KaraokePlayer::State::Paused);
    QVERIFY(sameFile(player.song().mp3Path, songs.secondMp3));
    QCOMPARE(window.playlistPlayback()->context()->itemId, playingItem);

    view->itemList()->setCurrentRow(1);
    QTest::mouseClick(view->playButton(), Qt::LeftButton);
    QCOMPARE(player.state(), KaraokePlayer::State::Paused);
    QVERIFY(sameFile(player.song().mp3Path, songs.secondMp3));
    QCOMPARE(window.playlistPlayback()->context()->playlistId, playingPlaylist);
    QCOMPARE(window.playlistPlayback()->context()->itemId, playingItem);

    const QString lonely = temporary.filePath(QStringLiteral("outside/Lonely.mp3"));
    QVERIFY(QDir().mkpath(QFileInfo(lonely).absolutePath()));
    QVERIFY(testmedia::writeMp3(lonely, 500));
    QVERIFY(!window.openSong(lonely));
    QCOMPARE(player.state(), KaraokePlayer::State::Paused);
    QVERIFY(sameFile(player.song().mp3Path, songs.secondMp3));
    QCOMPARE(window.playlistPlayback()->context()->itemId, playingItem);

    LibraryView* library = window.libraryView();
    library->searchBox()->setText(QStringLiteral("First Song"));
    QTRY_COMPARE(library->songResultCount(), 1);
    library->resultsList()->setCurrentIndex(
        library->resultsList()->model()->index(0, 0));
    // The music is gone when Sing is pressed. Windows cannot rename a folder
    // while a song in it is open (the paused one), so there the song itself
    // goes; elsewhere the whole folder does, as when a drive is unplugged.
#ifdef Q_OS_WIN
    const QString gone = songs.firstMp3 + QStringLiteral(".away");
    QVERIFY(QFile::rename(songs.firstMp3, gone));
#else
    QVERIFY(QDir().rename(root, disconnected));
#endif
    QTest::mouseClick(library->singButton(), Qt::LeftButton);
    QCOMPARE(player.state(), KaraokePlayer::State::Paused);
    QCOMPARE(window.playlistPlayback()->context()->itemId, playingItem);
#ifdef Q_OS_WIN
    QVERIFY(QFile::rename(gone, songs.firstMp3));
#else
    QVERIFY(QDir().rename(disconnected, root));
#endif

    player.play();
    QTRY_COMPARE_WITH_TIMEOUT(window.playlistPlayback()->context()->itemId,
                              successorItem, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(player.state(), KaraokePlayer::State::Playing, 2000);
    QVERIFY(sameFile(player.song().mp3Path, songs.thirdMp3));
    player.stop();
}

void TestPlaylistView::autoplayOffLeavesFinishedSongLoaded()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    QVERIFY(playlists.setAutoplay(false));
    qint64 playlistId = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("No Autoplay"), &playlistId));
    const qint64 firstItem = addSong(playlists, controller, playlistId, songs.firstId);
    addSong(playlists, controller, playlistId, songs.secondId);
    addSong(playlists, controller, playlistId, songs.thirdId);
    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    window.playlistView()->itemList()->setCurrentRow(0);
    QTest::mouseClick(window.playlistView()->playButton(), Qt::LeftButton);
    QTRY_COMPARE_WITH_TIMEOUT(player.state(), KaraokePlayer::State::Finished, 4000);
    QVERIFY(sameFile(player.song().mp3Path, songs.firstMp3));
    QCOMPARE(window.playlistPlayback()->context()->itemId, firstItem);
    QVERIFY(!window.lyricsVisible());
    QVERIFY(window.libraryVisible());
}

void TestPlaylistView::reorderedSuccessorUsesCurrentOrder()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    QVERIFY(playlists.setAutoplay(true));
    qint64 playlistId = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("A B C D"), &playlistId));
    addSong(playlists, controller, playlistId, songs.firstId);
    const qint64 b = addSong(playlists, controller, playlistId, songs.secondId);
    const qint64 c = addSong(playlists, controller, playlistId, songs.thirdId);
    const qint64 d = addSong(playlists, controller, playlistId, songs.fourthId);
    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    PlaylistView* view = window.playlistView();
    view->itemList()->setCurrentRow(1);
    QTest::mouseClick(view->playButton(), Qt::LeftButton);
    QCOMPARE(window.playlistPlayback()->context()->itemId, b);
    QTest::keyClick(&window, Qt::Key_Escape);
    view->itemList()->setCurrentRow(2);
    view->itemList()->setFocus();
    QTest::keyClick(view->itemList(), Qt::Key_Down);
    QCOMPARE(playlists.item(c)->position, 3);
    QCOMPARE(playlists.item(d)->position, 2);
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QTRY_COMPARE_WITH_TIMEOUT(window.playlistPlayback()->context()->itemId, d, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(player.state(), KaraokePlayer::State::Playing, 2000);
    QVERIFY(sameFile(player.song().mp3Path, songs.fourthMp3));
    player.stop();
}

void TestPlaylistView::movingPlayingItemUsesItsNewSuccessor()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    QVERIFY(playlists.setAutoplay(true));
    qint64 playlistId = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Move Playing"), &playlistId));
    addSong(playlists, controller, playlistId, songs.firstId);
    const qint64 b = addSong(playlists, controller, playlistId, songs.secondId);
    addSong(playlists, controller, playlistId, songs.thirdId);
    const qint64 d = addSong(playlists, controller, playlistId, songs.fourthId);
    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    PlaylistView* view = window.playlistView();
    view->itemList()->setCurrentRow(1);
    QTest::mouseClick(view->playButton(), Qt::LeftButton);
    QCOMPARE(window.playlistPlayback()->context()->itemId, b);
    QTest::keyClick(&window, Qt::Key_Escape);
    view->itemList()->setCurrentRow(1);
    view->itemList()->setFocus();
    QTest::keyClick(view->itemList(), Qt::Key_Down);
    QCOMPARE(playlists.item(b)->position, 2);
    QTRY_COMPARE_WITH_TIMEOUT(window.playlistPlayback()->context()->itemId, d, 5000);
    QVERIFY(sameFile(player.song().mp3Path, songs.fourthMp3));
    player.stop();
}

void TestPlaylistView::displayedPlaylistDoesNotChangePlaybackOrigin()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    QVERIFY(playlists.setAutoplay(true));
    qint64 p1 = 0;
    qint64 p2 = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Origin"), &p1));
    QVERIFY(playlists.createPlaylist(QStringLiteral("Browsed"), &p2));
    addSong(playlists, controller, p1, songs.firstId);
    const qint64 b = addSong(playlists, controller, p1, songs.secondId);
    const qint64 c = addSong(playlists, controller, p1, songs.thirdId);
    addSong(playlists, controller, p2, songs.fourthId);
    addSong(playlists, controller, p2, songs.firstId);
    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    PlaylistView* view = window.playlistView();
    view->playlistChooser()->setCurrentIndex(0);
    view->itemList()->setCurrentRow(1);
    QTest::mouseClick(view->playButton(), Qt::LeftButton);
    QCOMPARE(window.playlistPlayback()->context()->itemId, b);
    QTest::keyClick(&window, Qt::Key_Escape);
    view->playlistChooser()->setCurrentIndex(1);
    QCOMPARE(view->displayedPlaylistId(), p2);
    QTRY_COMPARE_WITH_TIMEOUT(window.playlistPlayback()->context()->itemId, c, 5000);
    QCOMPARE(window.playlistPlayback()->context()->playlistId, p1);
    QCOMPARE(view->displayedPlaylistId(), p2);
    QVERIFY(sameFile(player.song().mp3Path, songs.thirdMp3));
    player.stop();
}

void TestPlaylistView::removedOrDeletedOriginDoesNotAdvance()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    QVERIFY(playlists.setAutoplay(true));
    qint64 removedPlaylist = 0;
    qint64 deletedPlaylist = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Remove Origin"), &removedPlaylist));
    QVERIFY(playlists.createPlaylist(QStringLiteral("Delete Origin"), &deletedPlaylist));
    addSong(playlists, controller, removedPlaylist, songs.firstId);
    const qint64 removedItem = addSong(playlists, controller, removedPlaylist, songs.secondId);
    addSong(playlists, controller, removedPlaylist, songs.thirdId);
    const qint64 deletedItem = addSong(playlists, controller, deletedPlaylist, songs.secondId);
    addSong(playlists, controller, deletedPlaylist, songs.thirdId);
    addSong(playlists, controller, deletedPlaylist, songs.fourthId);
    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    PlaylistView* view = window.playlistView();
    view->playlistChooser()->setCurrentIndex(0);
    view->itemList()->setCurrentRow(1);
    QTest::mouseClick(view->playButton(), Qt::LeftButton);
    QTest::keyClick(&window, Qt::Key_Escape);
    view->itemList()->setCurrentRow(1);
    view->setRemoveConfirmation(
        [](QWidget*, const QString&, const QString&) { return true; });
    QTest::mouseClick(view->removeButton(), Qt::LeftButton);
    QVERIFY(!playlists.item(removedItem));
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QVERIFY(sameFile(player.song().mp3Path, songs.secondMp3));
    QTRY_COMPARE_WITH_TIMEOUT(player.state(), KaraokePlayer::State::Finished, 5000);
    QVERIFY(sameFile(player.song().mp3Path, songs.secondMp3));

    view->playlistChooser()->setCurrentIndex(1);
    view->itemList()->setCurrentRow(0);
    QTest::mouseClick(view->playButton(), Qt::LeftButton);
    QCOMPARE(window.playlistPlayback()->context()->itemId, deletedItem);
    QTest::keyClick(&window, Qt::Key_Escape);
    view->setDeleteConfirmation([](QWidget*, const QString&) { return true; });
    QTest::mouseClick(view->deleteButton(), Qt::LeftButton);
    QVERIFY(!playlists.playlist(deletedPlaylist));
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QVERIFY(sameFile(player.song().mp3Path, songs.secondMp3));
    QTRY_COMPARE_WITH_TIMEOUT(player.state(), KaraokePlayer::State::Finished, 5000);
    QVERIFY(sameFile(player.song().mp3Path, songs.secondMp3));
}

void TestPlaylistView::libraryRefreshPreservesPlaylistPosition()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    qint64 playlistId = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Long"), &playlistId));
    for (int i = 0; i < 24; ++i)
        addSong(playlists, controller, playlistId,
                i % 2 ? songs.firstId : songs.secondId);
    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.resize(1000, 600);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    PlaylistView* view = window.playlistView();
    view->itemList()->setCurrentRow(16);
    view->itemList()->scrollToItem(view->itemList()->currentItem(),
                                   QAbstractItemView::PositionAtTop);
    const qint64 selected = view->selectedItemId();
    const int scroll = view->itemList()->verticalScrollBar()->value();
    QVERIFY(scroll > 0);
    QSignalSpy finished(&controller, &LibraryController::scanFinished);
    controller.requestRefreshScan();
    if (finished.count() == 0)
        QVERIFY(finished.wait(5000));
    QTRY_COMPARE(view->selectedItemId(), selected);
    QCOMPARE(view->itemList()->verticalScrollBar()->value(), scroll);
    QCOMPARE(player.state(), KaraokePlayer::State::Empty);
}

void TestPlaylistView::keyboardSelectionAndEscapeKeepPlayback()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    qint64 playlistId = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Keyboard"), &playlistId));
    const qint64 firstItem = addSong(playlists, controller, playlistId, songs.secondId);
    addSong(playlists, controller, playlistId, songs.firstId);

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    PlaylistView* view = window.playlistView();
    QCOMPARE(view->itemList()->currentRow(), 0);
    QCOMPARE(view->selectedItemId(), firstItem);
    view->itemList()->setFocus();
    QTest::keyClick(view->itemList(), Qt::Key_Down);
    QCOMPARE(view->selectedItemId(), firstItem);
    QCOMPARE(view->itemList()->currentRow(), 1);

    QTest::mouseClick(view->playButton(), Qt::LeftButton);
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QVERIFY(window.lyricsVisible());
    QTest::keyClick(&window, Qt::Key_Escape);
    QVERIFY(window.libraryVisible());
    QVERIFY(!window.lyricsVisible());
    // Escape in the playlist only returns to the search box.
    view->itemList()->setFocus();
    QTest::keyClick(view->itemList(), Qt::Key_Escape);
    QCOMPARE(window.focusWidget(), window.libraryView()->searchBox());
    QVERIFY(window.libraryVisible());
    QVERIFY(!window.lyricsVisible());
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QVERIFY(sameFile(player.song().mp3Path, songs.secondMp3));
    player.stop();
}

void TestPlaylistView::homeScreenEnterNeverChangesTheSong()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    qint64 playlistId = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Enter"), &playlistId));
    addSong(playlists, controller, playlistId, songs.secondId);
    addSong(playlists, controller, playlistId, songs.firstId);

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    PlaylistView* view = window.playlistView();
    LibraryView* library = window.libraryView();
    QVERIFY(!window.lyricsButton()->isEnabled());

    // Idle, nothing searched and nothing chosen: Enter does not pick a song.
    QVERIFY(library->searchBox()->text().isEmpty());
    QCOMPARE(library->selectedSongId(), 0LL);
    QTest::keyClick(library->searchBox(), Qt::Key_Return);
    QCOMPARE(player.state(), KaraokePlayer::State::Empty);
    QVERIFY(!window.lyricsVisible());

    view->itemList()->setCurrentRow(0);
    QTest::mouseClick(view->playButton(), Qt::LeftButton);
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QTest::keyClick(&window, Qt::Key_Escape);
    // While playing: Enter in the search box with another song chosen.
    library->resultsList()->setCurrentIndex(library->resultsList()->model()->index(0, 0));
    QTest::keyClick(library->searchBox(), Qt::Key_Return);
    QVERIFY(window.lyricsVisible());
    QVERIFY(sameFile(player.song().mp3Path, songs.secondMp3));
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QTest::keyClick(&window, Qt::Key_Escape);
    library->resultsList()->setCurrentIndex({});
    QTest::mouseClick(window.pauseButton(), Qt::LeftButton);
    QCOMPARE(player.state(), KaraokePlayer::State::Paused);
    QVERIFY(window.libraryVisible());
    QVERIFY(window.lyricsButton()->isEnabled());
    QSignalSpy states(&player, &KaraokePlayer::stateChanged);

    // A different library song is chosen: Enter returns to the lyrics only.
    library->resultsList()->setCurrentIndex(library->resultsList()->model()->index(0, 0));
    QVERIFY(library->selectedSongId() != 0);
    QTest::keyClick(library->searchBox(), Qt::Key_Return);
    QVERIFY(window.lyricsVisible());
    QVERIFY(sameFile(player.song().mp3Path, songs.secondMp3));

    // The same from the playlist, with another item selected.
    QTest::keyClick(&window, Qt::Key_Escape);
    view->itemList()->setCurrentRow(1);
    view->itemList()->setFocus();
    QTest::keyClick(view->itemList(), Qt::Key_Enter);
    QVERIFY(window.lyricsVisible());
    QVERIFY(sameFile(player.song().mp3Path, songs.secondMp3));

    // The Lyrics button does the same.
    QTest::keyClick(&window, Qt::Key_Escape);
    QTest::mouseClick(window.lyricsButton(), Qt::LeftButton);
    QVERIFY(window.lyricsVisible());
    QCOMPARE(states.count(), 0);
    QCOMPARE(player.state(), KaraokePlayer::State::Paused);
    player.stop();
    QVERIFY(!window.lyricsButton()->isEnabled());
}

void TestPlaylistView::presentationFollowsPaneInUseAndPlayback()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")), {},
                                 temporary.filePath(QStringLiteral("app/overrides.sqlite")),
                                 nullptr, {},
                                 temporary.filePath(QStringLiteral("app/user-state.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    qint64 firstPlaylist = 0;
    qint64 secondPlaylist = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("First"), &firstPlaylist));
    QVERIFY(playlists.createPlaylist(QStringLiteral("Second"), &secondPlaylist));
    addSong(playlists, controller, firstPlaylist, songs.secondId);
    addSong(playlists, controller, firstPlaylist, songs.firstId);
    addSong(playlists, controller, secondPlaylist, songs.thirdId);
    QVERIFY(playlists.setLastPlaylistId(firstPlaylist));

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    PlaylistView* view = window.playlistView();
    LibraryView* library = window.libraryView();
    QTreeView* results = library->resultsList();

    // Tabs show the playlists and switch between them.
    QCOMPARE(view->playlistTabs()->count(), 2);
    QCOMPARE(view->playlistTabs()->currentIndex(), view->playlistChooser()->currentIndex());
    QCOMPARE(view->displayedPlaylistId(), firstPlaylist);
    view->playlistTabs()->setCurrentIndex(1);
    QCOMPARE(view->displayedPlaylistId(), secondPlaylist);
    QCOMPARE(view->itemList()->count(), 1);
    view->playlistTabs()->setCurrentIndex(0);
    QCOMPARE(view->displayedPlaylistId(), firstPlaylist);
    QVERIFY(library->isActive());
    // Clicking a tab puts the playlist in use, without taking the keyboard.
    QTest::mouseClick(view->playlistTabs(), Qt::LeftButton, Qt::NoModifier,
                      view->playlistTabs()->tabRect(1).center());
    QCOMPARE(view->displayedPlaylistId(), secondPlaylist);
    QVERIFY(view->isActive());
    QVERIFY(!library->isActive());
    QTest::mouseClick(view->playlistTabs(), Qt::LeftButton, Qt::NoModifier,
                      view->playlistTabs()->tabRect(0).center());
    QCOMPARE(view->displayedPlaylistId(), firstPlaylist);
    setLibraryInUse(library);

    // Only the pane in use shows its selection strongly; both keep it.
    QVERIFY(library->isActive());
    QVERIFY(!view->isActive());
    QVERIFY(!view->isActive());
    QTest::mouseClick(view->itemList()->viewport(), Qt::LeftButton, Qt::NoModifier,
                      view->itemList()->visualItemRect(view->itemList()->item(1)).center());
    QTRY_VERIFY(view->isActive());
    QVERIFY(!library->isActive());
    const QModelIndex libraryRow = results->model()->index(0, 0);
    QTest::mouseClick(results->viewport(), Qt::LeftButton, Qt::NoModifier,
                      results->visualRect(libraryRow).center());
    QTRY_VERIFY(library->isActive());
    QVERIFY(!view->isActive());
    QCOMPARE(window.focusWidget(), library->searchBox());
    QCOMPARE(view->itemList()->currentRow(), 1);
    QCOMPARE(results->currentIndex().row(), 0);

    // Play and Pause share one place; the song being sung is marked in the
    // library separately from the selection.
    QVERIFY(window.playButton()->isVisible());
    QVERIFY(!window.pauseButton()->isVisible());
    view->itemList()->setCurrentRow(0);
    QTest::mouseClick(view->playButton(), Qt::LeftButton);
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QTest::keyClick(&window, Qt::Key_Escape);
    QVERIFY(window.pauseButton()->isVisible());
    QVERIFY(!window.playButton()->isVisible());
    const int playingRow = libraryRowForSongId(library, songs.secondId);
    QVERIFY(playingRow >= 0);
    QVERIFY(results->model()->index(playingRow, 0).data(LibraryResultsModel::PlayingRole).toBool());
    const int otherRow = libraryRowForSongId(library, songs.firstId);
    QVERIFY(!results->model()->index(otherRow, 0).data(LibraryResultsModel::PlayingRole).toBool());
    // The play is counted once the song is heard; its row shows it.
    const QModelIndex plays = results->model()->index(playingRow, LibraryResultsModel::PlaysColumn);
    QTRY_COMPARE(plays.data(LibraryResultsModel::PlaysRole).toInt(), 1);
    QTest::mouseClick(window.pauseButton(), Qt::LeftButton);
    QCOMPARE(player.state(), KaraokePlayer::State::Paused);
    QCOMPARE(plays.data().toString(), QStringLiteral("1"));
    QVERIFY(window.playButton()->isVisible());
    QCOMPARE(window.playButton()->text(), QStringLiteral("Resume"));
    QVERIFY(results->model()->index(playingRow, 0).data(LibraryResultsModel::PlayingRole).toBool());
    // Now Playing follows a name correction for the loaded song.
    QVERIFY(controller.setManualOverride(songs.secondId, QStringLiteral("Fixed Singer"),
                                         QStringLiteral("Fixed Title")));
    QCOMPARE(window.songText(), QStringLiteral("Fixed Singer \u2013 Fixed Title"));
    const int stillPlaying = libraryRowForSongId(library, songs.secondId);
    QVERIFY(results->model()->index(stillPlaying, 0).data(LibraryResultsModel::PlayingRole).toBool());
    player.stop();
    QVERIFY(!results->model()->index(stillPlaying, 0).data(LibraryResultsModel::PlayingRole).toBool());
}

// The colour painted in the middle of a row's padding, clear of any text.
QColor rowColour(QAbstractItemView* view, const QRect& row, int x)
{
    const QImage image = view->viewport()->grab().toImage();
    const qreal scale = image.devicePixelRatio();
    return image.pixelColor(QPoint(int(x * scale), int(row.center().y() * scale)));
}

void TestPlaylistView::onlyThePaneInUsePaintsItsSelectionGold()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    qint64 playlistId = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Colours"), &playlistId));
    addSong(playlists, controller, playlistId, songs.secondId);
    addSong(playlists, controller, playlistId, songs.firstId);

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.resize(1200, 800);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    LibraryView* library = window.libraryView();
    PlaylistView* view = window.playlistView();
    QTreeView* results = library->resultsList();
    QListWidget* items = view->itemList();

    const auto libraryRow = [&] { return results->visualRect(results->currentIndex()); };
    const auto playlistRow = [&] { return items->visualItemRect(items->currentItem()); };
    const auto libraryColour = [&] {
        return rowColour(results, libraryRow(), results->viewport()->width() - 6);
    };
    const auto playlistColour = [&] { return rowColour(items, playlistRow(), 6); };
    const auto expectPaint = [&](bool libraryGold) {
        // The gold pane is the one the keyboard acts on.
        QCOMPARE(window.focusWidget(), libraryGold ? static_cast<QWidget*>(library->searchBox())
                                                   : static_cast<QWidget*>(items));
        QCOMPARE(libraryColour(), libraryGold ? theme::color::selection
                                              : theme::color::selectionIdle);
        QCOMPARE(playlistColour(), libraryGold ? theme::color::selectionIdle
                                               : theme::color::selection);
    };

    // Click a library song, then a playlist song, then the library again.
    const QModelIndex song = results->model()->index(1, 0);
    QTest::mouseClick(results->viewport(), Qt::LeftButton, Qt::NoModifier,
                      results->visualRect(song).center());
    QTest::mouseClick(items->viewport(), Qt::LeftButton, Qt::NoModifier,
                      items->visualItemRect(items->item(1)).center());
    QCOMPARE(results->currentIndex().row(), 1);
    QCOMPARE(items->currentRow(), 1);
    expectPaint(false);
    QTest::mouseClick(results->viewport(), Qt::LeftButton, Qt::NoModifier,
                      results->visualRect(song).center());
    expectPaint(true);

    // Playing is a separate mark; stopping removes it and keeps both selections.
    items->setCurrentRow(0);
    QTest::mouseClick(view->playButton(), Qt::LeftButton);
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QTest::keyClick(&window, Qt::Key_Escape);
    QVERIFY(items->item(0)->text().startsWith(QStringLiteral("▶ ")));
    items->setCurrentRow(1);
    player.stop();
    QVERIFY(!items->item(0)->text().startsWith(QStringLiteral("▶ ")));
    QCOMPARE(items->currentRow(), 1);
    QCOMPARE(results->currentIndex().row(), 1);
    expectPaint(false);  // the Play button was used: the playlist is in use

    // Moving the keyboard between the panes does the same.
    window.activateWindow();
    if (!QTest::qWaitForWindowActive(&window))
        QSKIP("This platform cannot activate the test window for keyboard focus.");
    library->searchBox()->setFocus(Qt::TabFocusReason);
    QTRY_VERIFY(library->isActive());
    expectPaint(true);
    items->setFocus(Qt::TabFocusReason);
    QTRY_VERIFY(view->isActive());
    expectPaint(false);
}

void TestPlaylistView::panesStayReadableOnALaptopScreenAtEveryScale()
{
    // The look the program has from its start (font sizes and style sheet),
    // before any window is made; the rest of this file runs without it.
    auto* app = qobject_cast<QApplication*>(QCoreApplication::instance());
    const QFont plainFont = QApplication::font();
    theme::apply(*app);
    const auto plain = qScopeGuard([app, plainFont] {
        theme::setScalePercent(100);
        app->setStyleSheet(QString());
        QApplication::setFont(plainFont);
    });
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    const QString longName = QStringLiteral("Saturday Sing-Along With The Whole Family");
    for (const QString& name : {QStringLiteral("Friday Night"), QStringLiteral("Country"),
                                QStringLiteral("Favourites"), longName, QStringLiteral("Christmas")})
        QVERIFY(playlists.createPlaylist(name));

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto* tabs = window.playlistView()->findChild<QTabBar*>(QStringLiteral("playlistTabs"));
    QVERIFY(tabs);
    QCOMPARE(tabs->count(), 5);
    QTreeView* results = window.libraryView()->resultsList();
    QHeaderView* header = results->header();

    // Where a widget with this name sits in the window.
    const auto placeIn = [&window](QWidget* pane, const QString& name) {
        QWidget* widget = pane->findChild<QWidget*>(name);
        return widget ? QRect(widget->mapTo(&window, QPoint(0, 0)), widget->size()) : QRect();
    };
    for (const int percent : {80, 100, 110, 125, 150}) {
        theme::setScalePercent(percent);
        // The new font reaches the widgets through posted events.
        QCoreApplication::sendPostedEvents(nullptr, QEvent::ApplicationFontChange);
        QCoreApplication::processEvents();
        const QString at = QStringLiteral("at %1%").arg(percent);
        // A 1366x768 laptop, with room left for the taskbar and title bar.
        QVERIFY2(window.minimumSizeHint().width() <= 1366, qPrintable(at));
        QVERIFY2(window.minimumSizeHint().height() <= 705, qPrintable(at + QStringLiteral(" %1").arg(window.minimumSizeHint().height())));
        window.resize(1366, 705);
        QCoreApplication::processEvents();

        // Short playlist names are never cut; a long one is cut, not the others.
        const QFontMetrics metrics(tabs->font());
        for (int tab = 0; tab < tabs->count(); ++tab) {
            const QString name = tabs->tabText(tab);
            if (name == longName) {
                QVERIFY2(tabs->tabRect(tab).width() <= theme::px(200), qPrintable(at));
                QCOMPARE(tabs->tabToolTip(tab), longName);
            } else {
                QVERIFY2(tabs->tabRect(tab).width() >= metrics.horizontalAdvance(name) + theme::px(20),
                         qPrintable(QStringLiteral("%1 %2: tab %3 wide, text %4, font %5 %6px, bar %7 wide")
                                        .arg(at, name).arg(tabs->tabRect(tab).width())
                                        .arg(metrics.horizontalAdvance(name))
                                        .arg(tabs->font().family()).arg(tabs->font().pixelSize())
                                        .arg(tabs->width())));
            }
        }

        // The two panes' titles and bottom buttons line up across the window.
        LibraryView* library = window.libraryView();
        PlaylistView* list = window.playlistView();
        QVERIFY2(qAbs(placeIn(library, QStringLiteral("paneTitle")).center().y()
                      - placeIn(list, QStringLiteral("paneTitle")).center().y()) <= 1, qPrintable(at));
        QCOMPARE(placeIn(library, QStringLiteral("paneFooter")).bottom(),
                 placeIn(list, QStringLiteral("paneFooter")).bottom());

        // Artist and Song keep the most room; Label and Disc ID stay usable.
        const int artist = header->sectionSize(LibraryResultsModel::ArtistColumn);
        const int song = header->sectionSize(LibraryResultsModel::SongColumn);
        const int label = header->sectionSize(LibraryResultsModel::LabelColumn);
        const int disc = header->sectionSize(LibraryResultsModel::DiscColumn);
        QVERIFY2(artist >= label && song >= label, qPrintable(at));
        QVERIFY2(disc >= theme::px(104) && label >= theme::px(100), qPrintable(at));

        // The scroll bar starts under the column captions, not beside them.
        auto* corner = results->findChild<QFrame*>(QStringLiteral("headerCorner"));
        QVERIFY(corner);
        QCOMPARE(corner->maximumHeight(), header->height());
    }
    theme::setScalePercent(100);
    // In a wide window the Label column has room for a whole label name.
    window.resize(1920, 1080);
    QCoreApplication::processEvents();
    QVERIFY(header->sectionSize(LibraryResultsModel::LabelColumn)
            >= QFontMetrics(results->font()).horizontalAdvance(QStringLiteral("Essential Karaoke")) + 24);
}

void TestPlaylistView::playbackMarkerTracksActualState()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    QVERIFY(playlists.setAutoplay(false));
    qint64 playlistId = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Marker"), &playlistId));
    addSong(playlists, controller, playlistId, songs.firstId);

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.setShowErrorDialogs(false);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    PlaylistView* view = window.playlistView();
    QTest::mouseClick(view->playButton(), Qt::LeftButton);
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QVERIFY(view->itemList()->item(0)->text().startsWith(QStringLiteral("▶ ")));
    player.pause();
    QCOMPARE(player.state(), KaraokePlayer::State::Paused);
    QVERIFY(view->itemList()->item(0)->text().startsWith(QStringLiteral("▶ ")));
    window.stopButton()->click();
    QCOMPARE(player.state(), KaraokePlayer::State::Stopped);
    QVERIFY(!view->itemList()->item(0)->text().startsWith(QStringLiteral("▶ ")));

    window.playButton()->click();
    QTRY_COMPARE_WITH_TIMEOUT(player.state(), KaraokePlayer::State::Finished, 4000);
    QVERIFY(!view->itemList()->item(0)->text().startsWith(QStringLiteral("▶ ")));

    window.playButton()->click();
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QVERIFY(view->itemList()->item(0)->text().startsWith(QStringLiteral("▶ ")));
    QVERIFY(player.postError());
    player.tick();
    QCOMPARE(player.state(), KaraokePlayer::State::Error);
    QVERIFY(!view->itemList()->item(0)->text().startsWith(QStringLiteral("▶ ")));
}

void TestPlaylistView::movingPastViewportKeepsSelectionFullyVisible()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    qint64 playlistId = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Long Moves"), &playlistId));
    for (int i = 0; i < 30; ++i)
        addSong(playlists, controller, playlistId,
                i % 2 ? songs.firstId : songs.secondId);

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.resize(900, 420);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    PlaylistView* view = window.playlistView();
    QListWidget* list = view->itemList();
    QCoreApplication::processEvents();

    int lastFullyVisible = -1;
    for (int row = 0; row < list->count(); ++row) {
        if (list->viewport()->rect().contains(list->visualItemRect(list->item(row))))
            lastFullyVisible = row;
        else
            break;
    }
    QVERIFY(lastFullyVisible >= 1);
    QVERIFY(lastFullyVisible + 5 < list->count());
    list->setCurrentRow(lastFullyVisible);
    const qint64 movedItem = view->selectedItemId();
    list->setFocus();
    for (int i = 0; i < 5; ++i) {
        QTest::keyClick(list, Qt::Key_Down);
        QCOMPARE(view->selectedItemId(), movedItem);
        QVERIFY(list->viewport()->rect().contains(
            list->visualItemRect(list->currentItem())));
    }

    list->scrollToItem(list->currentItem(), QAbstractItemView::PositionAtTop);
    QCoreApplication::processEvents();
    for (int i = 0; i < 5; ++i) {
        QTest::keyClick(list, Qt::Key_Up);
        QCOMPARE(view->selectedItemId(), movedItem);
        QVERIFY(list->viewport()->rect().contains(
            list->visualItemRect(list->currentItem())));
    }
}

void TestPlaylistView::unavailableStoreLeavesLibraryUsable()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    prepareLibrary(temporary, controller);
    PlaylistStore unavailable(temporary.filePath(QStringLiteral("not-open.sqlite")));
    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &unavailable);
    window.setShowErrorDialogs(false);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QVERIFY(window.playlistView()->messageLabel()->text().contains(
        QStringLiteral("unavailable")));
    QVERIFY(!window.playlistView()->newButton()->isEnabled());
    window.libraryView()->searchBox()->setText(QStringLiteral("First Song"));
    QTRY_COMPARE(window.libraryView()->songResultCount(), 1);
    window.libraryView()->resultsList()->setCurrentIndex(
        window.libraryView()->resultsList()->model()->index(0, 0));
    QTest::mouseClick(window.libraryView()->singButton(), Qt::LeftButton);
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    player.stop();
}

void TestPlaylistView::playlistsHoldHundredsOfSongs()
{
    // Frankie saw playlists stop at 15 or 16 songs: about what one screen
    // shows. Songs past the first screenful are added, shown, reordered,
    // played on by Autoplay and kept, at 20, 50, 100 and 500 songs.
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    const QString path = temporary.filePath(QStringLiteral("app/playlists.sqlite"));
    auto playlists = std::make_unique<PlaylistStore>(path);
    QVERIFY(playlists->open(nullptr, controller.libraryRoots()));
    QVERIFY(playlists->setAutoplay(false));
    qint64 other = 0;
    QVERIFY(playlists->createPlaylist(QStringLiteral("Other"), &other));
    addSong(*playlists, controller, other, songs.secondId);
    const QList<qint64> otherItems = itemIds(*playlists, other);
    qint64 playlistId = 0;
    QVERIFY(playlists->createPlaylist(QStringLiteral("Party"), &playlistId));
    QVERIFY(playlists->setLastPlaylistId(playlistId));

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    auto window = std::make_unique<MainWindow>(&player, &settings, &controller, playlists.get());
    window->setShowErrorDialogs(false);
    window->resize(1366, 705);
    window->show();
    QVERIFY(QTest::qWaitForWindowExposed(window.get()));
    PlaylistView* view = window->playlistView();
    QListWidget* list = view->itemList();
    QCOMPARE(view->displayedPlaylistId(), playlistId);
    LibraryView* library = window->libraryView();

    // 20 songs one at a time with Add to Playlist: each lands at the end
    // and is shown, beyond what fits on the screen too.
    const qint64 shortSongs[] = {songs.firstId, songs.thirdId, songs.fourthId};
    for (int i = 0; i < 20; ++i) {
        library->searchBox()->clear();
        library->refreshSearch();
        const int row = libraryRowForSongId(library, shortSongs[i % 3]);
        QVERIFY(row >= 0);
        library->resultsList()->setCurrentIndex(library->resultsList()->model()->index(row, 0));
        QTest::mouseClick(library->addToPlaylistButton(), Qt::LeftButton);
        QCOMPARE(playlists->items(playlistId).size(), i + 1);
        QCOMPARE(list->count(), i + 1);
        QCOMPARE(list->currentRow(), i);
        QVERIFY2(list->viewport()->rect().contains(list->visualItemRect(list->currentItem())),
                 qPrintable(QStringLiteral("song %1 added out of sight").arg(i + 1)));
    }
    QVERIFY(list->verticalScrollBar()->maximum() > 0);  // more than one screenful
    QVERIFY(list->verticalScrollBar()->isVisible());

    // Reordered across the old boundary: dragged from row 18 to the top, and
    // moved down past row 16 with the Down button.
    list->scrollToItem(list->item(17));
    QList<qint64> expected = itemIds(*playlists, playlistId);
    {
        auto dragged = itemMimeData(list, 17);
        list->scrollToTop();
        QCoreApplication::processEvents();
        const QRect top = list->visualItemRect(list->item(0));
        QVERIFY(sendDrop(list->viewport(), QPoint(top.center().x(), top.top() + 2), dragged.get(),
                         Qt::CopyAction | Qt::MoveAction));
        expected.move(17, 0);
        QCOMPARE(itemIds(*playlists, playlistId), expected);
        QCOMPARE(view->selectedItemId(), expected.first());
    }
    list->setCurrentRow(14);
    for (int i = 0; i < 3; ++i)
        QTest::mouseClick(view->moveDownButton(), Qt::LeftButton);
    expected.move(14, 17);
    QCOMPARE(itemIds(*playlists, playlistId), expected);
    QCOMPARE(list->currentRow(), 17);

    // Removed past the boundary and added again.
    view->setConfirmRemove(false);
    list->setCurrentRow(16);
    QTest::mouseClick(view->removeButton(), Qt::LeftButton);
    expected.removeAt(16);
    QCOMPARE(itemIds(*playlists, playlistId), expected);
    addSong(*playlists, controller, playlistId, songs.firstId);
    view->refresh();
    QCOMPARE(list->count(), 20);
    expected = itemIds(*playlists, playlistId);

    // Autoplay carries on from row 15 to 16 to 17.
    QVERIFY(playlists->setAutoplay(true));
    view->refresh();
    list->setCurrentRow(14);
    QTest::mouseClick(view->playButton(), Qt::LeftButton);
    QCOMPARE(window->playlistPlayback()->context()->itemId, expected.at(14));
    QTRY_COMPARE_WITH_TIMEOUT(window->playlistPlayback()->context()->itemId, expected.at(15), 5000);
    QTRY_COMPARE_WITH_TIMEOUT(window->playlistPlayback()->context()->itemId, expected.at(16), 5000);
    QTRY_COMPARE_WITH_TIMEOUT(window->playlistPlayback()->context()->itemId, expected.at(17), 5000);
    window->stopButton()->click();
    QVERIFY(playlists->setAutoplay(false));

    // Bigger playlists: every song is listed and the last can be scrolled to.
    for (const int size : {50, 100, 500}) {
        while (playlists->items(playlistId).size() < size)
            addSong(*playlists, controller, playlistId, shortSongs[playlists->items(playlistId).size() % 3]);
        view->refresh();
        QCOMPARE(list->count(), size);
        list->scrollToItem(list->item(size - 1));
        QVERIFY(list->viewport()->rect().contains(list->visualItemRect(list->item(size - 1))));
    }
    expected = itemIds(*playlists, playlistId);
    QCOMPARE(expected.size(), 500);

    // A restart shows the whole playlist in its order; the other is as it was.
    window.reset();
    playlists = std::make_unique<PlaylistStore>(path);
    QVERIFY(playlists->open(nullptr, controller.libraryRoots()));
    QCOMPARE(itemIds(*playlists, playlistId), expected);
    QCOMPARE(itemIds(*playlists, other), otherItems);
    MainWindow restarted(&player, &settings, &controller, playlists.get());
    restarted.show();
    QVERIFY(QTest::qWaitForWindowExposed(&restarted));
    QCOMPARE(restarted.playlistView()->displayedPlaylistId(), playlistId);
    QCOMPARE(restarted.playlistView()->itemList()->count(), 500);
}

void TestPlaylistView::aLongPlaylistPlainlyScrolls()
{
    // A playlist longer than its pane shows a scroll bar that can be seen
    // against the dark rows (WCAG's 3:1 for parts of a control), at every
    // interface size on a laptop screen; the old one all but vanished, so
    // the songs past the first screenful seemed not to be there.
    auto* app = qobject_cast<QApplication*>(QCoreApplication::instance());
    const QFont plainFont = QApplication::font();
    theme::apply(*app);
    const auto plain = qScopeGuard([app, plainFont] {
        theme::setScalePercent(100);
        app->setStyleSheet(QString());
        QApplication::setFont(plainFont);
    });
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    qint64 playlistId = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Long"), &playlistId));
    for (int i = 0; i < 40; ++i)
        addSong(playlists, controller, playlistId, songs.firstId);
    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QListWidget* list = window.playlistView()->itemList();
    // Relative luminance and contrast ratio, as WCAG defines them.
    const auto luminance = [](QColor color) {
        const auto channel = [](double value) {
            return value <= 0.03928 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
        };
        return 0.2126 * channel(color.redF()) + 0.7152 * channel(color.greenF())
            + 0.0722 * channel(color.blueF());
    };
    const auto contrast = [&luminance](QColor a, QColor b) {
        const double x = luminance(a) + 0.05;
        const double y = luminance(b) + 0.05;
        return std::max(x, y) / std::min(x, y);
    };
    for (const int percent : {80, 100, 125, 150}) {
        theme::setScalePercent(percent);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::ApplicationFontChange);
        QCoreApplication::processEvents();
        window.resize(1366, 705);
        QCoreApplication::processEvents();
        const QString at = QStringLiteral("at %1%").arg(percent);
        QScrollBar* bar = list->verticalScrollBar();
        QVERIFY2(bar->isVisible() && bar->maximum() > 0, qPrintable(at));
        bar->setValue(0);  // the handle at the top, the lane free below it
        QCoreApplication::processEvents();
        const QImage image = bar->grab().toImage();
        // The handle against the lane it lies in, and the lane against the rows.
        const QColor lane = image.pixelColor(image.width() / 2, image.height() * 9 / 10);
        double handle = 0;
        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < image.width(); ++x)
                handle = std::max(handle, contrast(image.pixelColor(x, y), lane));
        }
        QVERIFY2(handle >= 3.0, qPrintable(QStringLiteral("%1: handle contrast %2").arg(at).arg(handle)));
        QVERIFY2(lane != theme::color::rowBase, qPrintable(at));
    }
}

namespace {

// The row can be seen whole in the list.
bool rowVisible(const QListWidget* list, int row)
{
    return row >= 0 && row < list->count()
        && list->viewport()->rect().contains(list->visualItemRect(list->item(row)));
}

int rowOfItem(const QListWidget* list, qint64 itemId)
{
    for (int row = 0; row < list->count(); ++row) {
        if (list->item(row)->data(Qt::UserRole + 1).toLongLong() == itemId)
            return row;
    }
    return -1;
}

} // namespace

void TestPlaylistView::nextUpFollowsTheSongAutoplayWillPlay()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    QVERIFY(playlists.setAutoplay(true));
    qint64 playlistId = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Next Up"), &playlistId));
    const qint64 first = addSong(playlists, controller, playlistId, songs.firstId);
    const qint64 second = addSong(playlists, controller, playlistId, songs.secondId);
    const qint64 third = addSong(playlists, controller, playlistId, songs.thirdId);
    const qint64 fourth = addSong(playlists, controller, playlistId, songs.fourthId);

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.setShowErrorDialogs(false);
    window.resize(1366, 768);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    PlaylistView* view = window.playlistView();
    view->setRemoveConfirmation([](QWidget*, const QString&, const QString&) { return true; });
    QListWidget* list = view->itemList();
    QCOMPARE(window.nextUpText(), QString());

    // When Autoplay moves on, Next Up becomes Now Playing.
    list->setCurrentRow(rowOfItem(list, first));
    view->playSelected();
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QCOMPARE(window.nextUpText(), QStringLiteral("Test Singer – Second Song"));
    QTRY_COMPARE_WITH_TIMEOUT(window.playlistPlayback()->context()->itemId, second, 4000);
    QTRY_COMPARE_WITH_TIMEOUT(player.state(), KaraokePlayer::State::Playing, 2000);
    QVERIFY(window.songText().contains(QStringLiteral("Second Song")));
    QCOMPARE(window.nextUpText(), QStringLiteral("Test Singer – Third Song"));

    // Paused: the same. Selecting another song: the same.
    QTest::mouseClick(window.pauseButton(), Qt::LeftButton);
    QCOMPARE(player.state(), KaraokePlayer::State::Paused);
    QCOMPARE(window.nextUpText(), QStringLiteral("Test Singer – Third Song"));
    list->setCurrentRow(rowOfItem(list, fourth));
    QCOMPARE(view->selectedItemId(), fourth);
    QCOMPARE(window.nextUpText(), QStringLiteral("Test Singer – Third Song"));

    // Reordered: the fourth song moved up after the one playing is next.
    QTest::mouseClick(view->moveUpButton(), Qt::LeftButton);
    QCOMPARE(itemIds(playlists, playlistId), QList<qint64>({first, second, fourth, third}));
    QCOMPARE(window.nextUpText(), QStringLiteral("Test Singer – Fourth Song"));
    QCOMPARE(view->selectedItemId(), fourth);  // the selection stays the selection
    // Removed: the one after it is next.
    QTest::mouseClick(view->removeButton(), Qt::LeftButton);
    QCOMPARE(itemIds(playlists, playlistId), QList<qint64>({first, second, third}));
    QCOMPARE(window.nextUpText(), QStringLiteral("Test Singer – Third Song"));
    // Autoplay off: none; on again: back at once.
    QTest::mouseClick(view->autoplayButton(), Qt::LeftButton);
    QVERIFY(!playlists.autoplay());
    QCOMPARE(window.nextUpText(), QString());
    QTest::mouseClick(view->autoplayButton(), Qt::LeftButton);
    QVERIFY(playlists.autoplay());
    QCOMPARE(window.nextUpText(), QStringLiteral("Test Singer – Third Song"));

    // Restart Song: the same song from the beginning, the same Next Up.
    QTest::mouseClick(window.playButton(), Qt::LeftButton);
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    window.shortcutAction(QStringLiteral("playback.restart"))->trigger();
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QCOMPARE(window.playlistPlayback()->context()->itemId, second);
    QCOMPARE(window.nextUpText(), QStringLiteral("Test Singer – Third Song"));

    // The last song: nothing next.
    QTRY_COMPARE_WITH_TIMEOUT(window.playlistPlayback()->context()->itemId, third, 4000);
    QTRY_COMPARE_WITH_TIMEOUT(player.state(), KaraokePlayer::State::Playing, 2000);
    QCOMPARE(window.nextUpText(), QString());
    // Finished: nothing.
    QTRY_COMPARE_WITH_TIMEOUT(player.state(), KaraokePlayer::State::Finished, 4000);
    QCOMPARE(window.nextUpText(), QString());
}

void TestPlaylistView::nextUpShowsOnlyForPlaylistAutoplay()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    qint64 playlistId = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Only Autoplay"), &playlistId));
    const qint64 second = addSong(playlists, controller, playlistId, songs.secondId);
    addSong(playlists, controller, playlistId, songs.thirdId);

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.setShowErrorDialogs(false);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    PlaylistView* view = window.playlistView();
    QListWidget* list = view->itemList();

    // Autoplay off: no Next Up, though a song follows.
    QVERIFY(!playlists.autoplay());
    list->setCurrentRow(rowOfItem(list, second));
    view->playSelected();
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QCOMPARE(window.nextUpText(), QString());
    // Stopped: none, with Autoplay on.
    QTest::mouseClick(view->autoplayButton(), Qt::LeftButton);
    QCOMPARE(window.nextUpText(), QStringLiteral("Test Singer – Third Song"));
    QTest::mouseClick(window.stopButton(), Qt::LeftButton);
    QCOMPARE(window.nextUpText(), QString());

    // A song sung from the library: none.
    LibraryView* library = window.libraryView();
    library->searchBox()->clear();
    library->refreshSearch();
    const int row = libraryRowForSongId(library, songs.secondId);
    library->resultsList()->setCurrentIndex(library->resultsList()->model()->index(row, 0));
    QTest::mouseClick(library->singButton(), Qt::LeftButton);
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QVERIFY(!window.playlistPlayback()->context());
    QCOMPARE(window.nextUpText(), QString());
    player.stop();

    // The playing playlist deleted: nothing next, as Autoplay will find.
    list->setCurrentRow(rowOfItem(list, second));
    view->playSelected();
    QCOMPARE(window.nextUpText(), QStringLiteral("Test Singer \u2013 Third Song"));
    view->setDeleteConfirmation([](QWidget*, const QString&) { return true; });
    QTest::mouseClick(view->deleteButton(), Qt::LeftButton);
    QCOMPARE(view->displayedPlaylistId(), qint64(0));
    QCOMPARE(window.nextUpText(), QString());
    player.stop();
}

void TestPlaylistView::thePlayingRowIsShownOnceWhenAutoplayMovesOn()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    const QString playlistsPath = temporary.filePath(QStringLiteral("app/playlists.sqlite"));
    auto playlists = std::make_unique<PlaylistStore>(playlistsPath);
    QVERIFY(playlists->open(nullptr, controller.libraryRoots()));
    QVERIFY(playlists->setAutoplay(true));
    qint64 playlistId = 0;
    QVERIFY(playlists->createPlaylist(QStringLiteral("Long Night"), &playlistId));
    // 120 songs; the 1.2-second song where there is time to look.
    const QSet<int> longRows = {5, 6, 7, 16, 17, 18, 40, 41, 42, 100, 101};
    for (int row = 0; row < 120; ++row)
        addSong(*playlists, controller, playlistId, longRows.contains(row) ? songs.secondId : songs.thirdId);
    const QList<qint64> items = itemIds(*playlists, playlistId);

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    auto window = std::make_unique<MainWindow>(&player, &settings, &controller, playlists.get());
    window->setShowErrorDialogs(false);
    window->resize(1366, 768);
    window->show();
    QVERIFY(QTest::qWaitForWindowExposed(window.get()));
    PlaylistView* view = window->playlistView();
    QListWidget* list = view->itemList();
    QCOMPARE(list->count(), 120);
    QScrollBar* scroll = list->verticalScrollBar();
    const auto start = [&](int row) {
        emit view->playRequested(*playlists->item(items.at(row)), false);
    };
    const auto waitForRow = [&](int row) {
        return QTest::qWaitFor([&] {
            return window->playlistPlayback()->context()
                && window->playlistPlayback()->context()->itemId == items.at(row)
                && player.state() == KaraokePlayer::State::Playing;
        }, 5000);
    };

    // The selection is elsewhere and stays there throughout.
    list->setCurrentRow(0);
    scroll->setValue(0);
    QVERIFY(!rowVisible(list, 16));
    // Rows 15-20, below the rows in view: started by hand, then by Autoplay.
    start(16);
    QVERIFY(waitForRow(16));
    QVERIFY(rowVisible(list, 16));
    QCOMPARE(list->currentRow(), 0);
    scroll->setValue(0);  // Frankie scrolls back up during the song...
    QTest::qWait(400);
    QCOMPARE(scroll->value(), 0);  // ...and stays there
    QVERIFY(waitForRow(17));
    QVERIFY(rowVisible(list, 17));  // shown once Autoplay moved on
    QCOMPARE(list->currentRow(), 0);
    const int shown = scroll->value();
    QTest::qWait(300);
    QCOMPARE(scroll->value(), shown);  // no scrolling while it plays
    scroll->setValue(0);
    QVERIFY(waitForRow(18));
    QVERIFY(rowVisible(list, 18));  // and again at the next one
    QCOMPARE(list->currentRow(), 0);
    player.stop();

    // Above the rows in view.
    start(5);
    QVERIFY(waitForRow(5));
    scroll->setValue(scroll->maximum());
    QVERIFY(!rowVisible(list, 6));
    QVERIFY(waitForRow(6));
    QVERIFY(rowVisible(list, 6));
    QCOMPARE(list->currentRow(), 0);

    // Reordered while it plays: the playing song moved far down; what follows
    // it there is shown when Autoplay gets to it.
    QVERIFY(playlists->moveItem(items.at(6), 99));
    view->refresh();
    QCOMPARE(itemIds(*playlists, playlistId).at(100), items.at(100));
    QVERIFY(!rowVisible(list, 100));
    QVERIFY(QTest::qWaitFor([&] {
        return window->playlistPlayback()->context()->itemId == items.at(100)
            && player.state() == KaraokePlayer::State::Playing;
    }, 5000));
    QVERIFY(rowVisible(list, 100));
    player.stop();

    // A library song: the playlist is not scrolled.
    scroll->setValue(0);
    LibraryView* library = window->libraryView();
    library->searchBox()->clear();
    library->refreshSearch();
    const int libraryRow = libraryRowForSongId(library, songs.secondId);
    library->resultsList()->setCurrentIndex(library->resultsList()->model()->index(libraryRow, 0));
    QTest::mouseClick(library->singButton(), Qt::LeftButton);
    QCOMPARE(player.state(), KaraokePlayer::State::Playing);
    QTest::qWait(300);
    QCOMPARE(scroll->value(), 0);
    player.stop();

    // After the program is opened again, the same.
    window.reset();
    playlists.reset();
    PlaylistStore reopened(playlistsPath);
    QVERIFY(reopened.open(nullptr, controller.libraryRoots()));
    MainWindow again(&player, &settings, &controller, &reopened);
    again.setShowErrorDialogs(false);
    again.resize(1366, 768);
    again.show();
    QVERIFY(QTest::qWaitForWindowExposed(&again));
    QListWidget* reopenedList = again.playlistView()->itemList();
    const QList<qint64> reopenedItems = itemIds(reopened, playlistId);
    reopenedList->setCurrentRow(0);
    reopenedList->verticalScrollBar()->setValue(0);
    emit again.playlistView()->playRequested(*reopened.item(reopenedItems.at(40)), false);
    reopenedList->verticalScrollBar()->setValue(0);
    QVERIFY(QTest::qWaitFor([&] {
        return again.playlistPlayback()->context()->itemId == reopenedItems.at(41)
            && player.state() == KaraokePlayer::State::Playing;
    }, 5000));
    QVERIFY(rowVisible(reopenedList, 41));
    QCOMPARE(reopenedList->currentRow(), 0);
    player.stop();
}

void TestPlaylistView::autoplayStateIsShownInWords()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    prepareLibrary(temporary, controller);
    const QString playlistsPath = temporary.filePath(QStringLiteral("app/playlists.sqlite"));
    {
        PlaylistStore playlists(playlistsPath);
        QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
        QVERIFY(playlists.createPlaylist(QStringLiteral("Words")));
        BusTestPlayer player;
        SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
        MainWindow window(&player, &settings, &controller, &playlists);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QPushButton* toggle = window.playlistView()->autoplayButton();
        QLabel* state = window.playlistView()->autoplayStateLabel();
        // Beside the switch in the player bar, saying which in words.
        QCOMPARE(state->parentWidget(), toggle->parentWidget());
        QVERIFY(state->isVisible());
        QCOMPARE(state->text(), QStringLiteral("OFF"));
        QCOMPARE(state->property("on").toBool(), false);
        const int offWidth = state->width();
        QTest::mouseClick(toggle, Qt::LeftButton);
        QVERIFY(playlists.autoplay());
        QCOMPARE(state->text(), QStringLiteral("ON"));
        QCOMPARE(state->property("on").toBool(), true);
        QCOMPARE(toggle->text(), QStringLiteral("Autoplay: On"));
        QCOMPARE(state->width(), offWidth);  // nothing beside it moves
        // A right-click does nothing; clicking the word works too.
        QTest::mouseClick(state, Qt::RightButton);
        QVERIFY(playlists.autoplay());
        QCOMPARE(state->text(), QStringLiteral("ON"));
        QTest::mouseClick(state, Qt::LeftButton);
        QVERIFY(!playlists.autoplay());
        QCOMPARE(state->text(), QStringLiteral("OFF"));
        QTest::mouseClick(state, Qt::LeftButton);
        QVERIFY(playlists.autoplay());
        // Every scale: whole, and as wide as before.
        for (const int percent : {80, 100, 125, 150}) {
            theme::setScalePercent(percent);
            QCoreApplication::processEvents();
            QVERIFY2(state->width() >= state->fontMetrics().horizontalAdvance(QStringLiteral("OFF")),
                     qPrintable(QString::number(percent)));
        }
        theme::setScalePercent(100);
    }
    // As it was saved: ON after a restart.
    PlaylistStore reopened(playlistsPath);
    QVERIFY(reopened.open(nullptr, controller.libraryRoots()));
    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &reopened);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QCOMPARE(window.playlistView()->autoplayStateLabel()->text(), QStringLiteral("ON"));
    QVERIFY(window.playlistView()->autoplayButton()->isChecked());
}

void TestPlaylistView::nextUpStepsAsideOnAShortLine()
{
    // Now Playing comes first: where the line is too short for both (150% on
    // a small screen), Next Up is left out instead of cutting the song's
    // name; where there is room both are whole.
    ui::NowPlayingWidths line;
    line.room = 900;
    line.nextCaption = 100;
    line.song = 300;
    line.next = 250;
    line.status = 120;
    line.nextShortest = 180;
    ui::NowPlayingFit fit = ui::fitNowPlaying(line);
    QVERIFY(fit.showNext);
    QCOMPARE(fit.songMax, 300);  // whole names
    QCOMPARE(fit.nextMax, 250);
    QCOMPARE(fit.statusMax, 900 - 100 - 300 - 250);
    // Short: the song keeps its whole name, Next Up steps aside.
    line.room = 500;
    fit = ui::fitNowPlaying(line);
    QVERIFY(!fit.showNext);
    QCOMPARE(fit.songMax, -1);
    QCOMPARE(fit.statusMax, 500 - 300);
    QVERIFY(fit.statusMax + line.song <= line.room);
    // Just room for both: Next Up shown, cut short, the song whole.
    line.room = 300 + 100 + 180;
    fit = ui::fitNowPlaying(line);
    QVERIFY(fit.showNext);
    QCOMPARE(fit.songMax, 300);
    QCOMPARE(fit.nextMax, 180);
    QCOMPARE(fit.statusMax, 0);
    line.room -= 1;
    QVERIFY(!ui::fitNowPlaying(line).showNext);
    // A very long name: 70% of the room is enough for it to keep first place.
    line.room = 1000;
    line.song = 2000;
    fit = ui::fitNowPlaying(line);
    QVERIFY(fit.showNext);
    QVERIFY(fit.songMax >= 700);
    QCOMPARE(fit.songMax + fit.nextMax + fit.statusMax, 1000 - 100);
    line.room = 800;  // 70% (560) + Next Up's least (180) + caption: no room
    QVERIFY(!ui::fitNowPlaying(line).showNext);
    // Nothing next: nothing shown, the status no wider than the song leaves.
    line.next = 0;
    line.room = 2000;
    line.song = 300;
    fit = ui::fitNowPlaying(line);
    QVERIFY(!fit.showNext);
    QCOMPARE(fit.statusMax, 2000 - 300);

    // In the window: shown where there is room, and the bar keeps its height.
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    QVERIFY(playlists.setAutoplay(true));
    qint64 playlistId = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Short Line"), &playlistId));
    const qint64 second = addSong(playlists, controller, playlistId, songs.secondId);
    addSong(playlists, controller, playlistId, songs.thirdId);
    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.setShowErrorDialogs(false);
    window.resize(1366, 768);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto* bar = window.findChild<QWidget*>(QStringLiteral("playerBar"));
    QVERIFY(bar);
    const int idleHeight = bar->height();
    QListWidget* list = window.playlistView()->itemList();
    list->setCurrentRow(rowOfItem(list, second));
    window.playlistView()->playSelected();
    QTest::mouseClick(window.pauseButton(), Qt::LeftButton);
    QCOMPARE(player.state(), KaraokePlayer::State::Paused);
    QCoreApplication::processEvents();
    QCOMPARE(window.nextUpText(), QStringLiteral("Test Singer – Third Song"));
    QVERIFY(window.nextUpShown());
    QCOMPARE(bar->height(), idleHeight);
    QVERIFY(!window.playlistView()->autoplayStateLabel()->isHidden());
    player.stop();
    QVERIFY(!window.nextUpShown());
    QCOMPARE(bar->height(), idleHeight);
}

void TestPlaylistView::nextUpNeverOutlivesWhatAutoplayWouldDo()
{
    QTemporaryDir temporary;
    LibraryController controller(temporary.filePath(QStringLiteral("app/library.sqlite")));
    const LibrarySongs songs = prepareLibrary(temporary, controller);
    PlaylistStore playlists(temporary.filePath(QStringLiteral("app/playlists.sqlite")));
    QVERIFY(playlists.open(nullptr, controller.libraryRoots()));
    QVERIFY(playlists.setAutoplay(true));
    qint64 playlistId = 0;
    QVERIFY(playlists.createPlaylist(QStringLiteral("Only One"), &playlistId));
    const qint64 second = addSong(playlists, controller, playlistId, songs.secondId);
    const qint64 next = addSong(playlists, controller, playlistId, songs.thirdId);
    // The successor's remembered song id is stale (a rebuilt library gave it
    // to another song): it is named as playing would find it, by its file.
    QVERIFY(PlaylistStoreTestAccess::setSongId(playlists, next, songs.firstId));

    BusTestPlayer player;
    SongSettingsStore settings(temporary.filePath(QStringLiteral("settings.json")));
    MainWindow window(&player, &settings, &controller, &playlists);
    window.setShowErrorDialogs(false);
    window.resize(1366, 768);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    PlaylistView* view = window.playlistView();
    QListWidget* list = view->itemList();
    QVERIFY(PlaylistStoreTestAccess::setSongId(playlists, next, songs.firstId));
    list->setCurrentRow(rowOfItem(list, second));
    view->playSelected();
    QTest::mouseClick(window.pauseButton(), Qt::LeftButton);
    QCOMPARE(window.nextUpText(), QStringLiteral("Test Singer – Third Song"));

    // Autoplay cannot be saved: the switch and its word stay as Autoplay is.
    QVERIFY(PlaylistStoreTestAccess::makeReadOnly(playlists));
    QTest::mouseClick(view->autoplayButton(), Qt::LeftButton);
    QVERIFY(playlists.autoplay());
    QVERIFY(view->autoplayButton()->isChecked());
    QCOMPARE(view->autoplayStateLabel()->text(), QStringLiteral("ON"));
    QCOMPARE(window.nextUpText(), QStringLiteral("Test Singer – Third Song"));
}

QTEST_MAIN(TestPlaylistView)
#include "tst_playlistview.moc"
