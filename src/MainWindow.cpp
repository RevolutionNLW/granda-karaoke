#include "MainWindow.h"

#include "Logging.h"
#include "AudibleEnds.h"
#include "LibraryController.h"
#include "LibraryResultsModel.h"
#include "LibraryView.h"
#include "MetadataReviewDialog.h"
#include "LyricsView.h"
#include "PlaylistView.h"
#include "RememberedSettings.h"
#include "SongPair.h"
#include "playlist/PlaylistPlayback.h"
#include "playlist/PlaylistStore.h"
#include "AppPreferences.h"
#include "SettingsDialog.h"
#include "SongMakerDialog.h"
#include "ReceiveSongsDialog.h"
#include "SongSharing.h"
#include "maker/MakerEngine.h"
#include "maker/SongSaver.h"
#include "SmartAutoplayEnd.h"
#include "update/Updater.h"
#include "library/SongKeys.h"
#include "ui/Controls.h"
#include "ui/Shortcuts.h"
#include "ui/ElidedLabel.h"
#include "ui/NowPlayingLine.h"
#include "ui/Theme.h"

#include <QAbstractButton>
#include <QApplication>
#include <QElapsedTimer>
#include <QCloseEvent>
#include <QFileDialog>
#include <QDateTime>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFrame>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QAction>
#include <QComboBox>
#include <QListWidget>
#include <QTreeView>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QSplitter>
#include <QStandardPaths>
#include <QStackedWidget>
#include <QTimer>
#include <QScopedValueRollback>

#include <algorithm>
#include <QScreen>
#include <QWindow>
#include <QToolButton>
#include <QVBoxLayout>

namespace {

QString formatTime(qint64 ms)
{
    const qint64 seconds = qMax<qint64>(0, ms) / 1000;
    return QStringLiteral("%1:%2").arg(seconds / 60).arg(seconds % 60, 2, 10, QLatin1Char('0'));
}

QPushButton* makeButton(const QString& text, QWidget* parent,
                        const QString& objectName = {})
{
    auto* button = new QPushButton(text, parent);
    button->setFocusPolicy(Qt::NoFocus);
    if (!objectName.isEmpty())
        button->setObjectName(objectName);
    return button;
}

QLabel* makeLabel(const QString& text, QWidget* parent, const QString& objectName)
{
    auto* label = new QLabel(text, parent);
    label->setObjectName(objectName);
    return label;
}

QLabel* makeElidedLabel(QWidget* parent, const QString& objectName)
{
    auto* label = new ElidedLabel(parent);
    label->setObjectName(objectName);
    return label;
}

QFrame* makeSeparator(QWidget* parent)
{
    auto* line = new QFrame(parent);
    line->setObjectName(QStringLiteral("barSeparator"));
    line->setFixedWidth(1);
    theme::setMinimumHeight(line, 22);
    return line;
}

bool isEnterKey(const QKeyEvent* event)
{
    return event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter;
}

} // namespace

MainWindow::MainWindow(KaraokePlayer* player, ISongSettingsStore* settingsStore,
                       LibraryController* libraryController,
                       PlaylistStore* playlistStore, AppPreferences* preferences,
                       QWidget* parent)
    : QWidget(parent)
    , m_ownPreferences(preferences ? nullptr : std::make_unique<AppPreferences>())
    , m_preferences(preferences ? preferences : m_ownPreferences.get())
    , m_player(player)
    , m_settingsStore(settingsStore)
    , m_libraryController(libraryController)
    , m_playlistStore(playlistStore)
    , m_playlistPlayback(new PlaylistPlayback(playlistStore, this))
    , m_remembered(std::make_unique<RememberedSettingsIndex>(settingsStore, libraryController))
{
    Q_ASSERT(m_player);
    Q_ASSERT(m_settingsStore);
    setWindowTitle(QStringLiteral("Frankie's Karaoke Studio"));

    setFocusPolicy(Qt::StrongFocus);
    m_pages = new QStackedWidget(this);
    m_home = new QWidget(m_pages);
    m_home->setObjectName(QStringLiteral("home"));
    m_lyrics = new LyricsView(m_pages);
    m_pages->addWidget(m_home);
    m_pages->addWidget(m_lyrics);
    auto* windowLayout = new QVBoxLayout(this);
    windowLayout->setContentsMargins(0, 0, 0, 0);
    windowLayout->addWidget(m_pages);

    if (m_libraryController) {
        m_library = new LibraryView(m_libraryController, m_home);
        m_playlistView = new PlaylistView(m_playlistStore, m_libraryController,
                                          m_playlistPlayback, m_home);
    }

    auto* homeLayout = new QVBoxLayout(m_home);
    homeLayout->setContentsMargins(0, 0, 0, 0);
    homeLayout->setSpacing(0);
    homeLayout->addWidget(buildPlayerBar());
    if (m_library) {
        auto* searchRow = new QHBoxLayout;
        searchRow->setContentsMargins(16, 12, 16, 12);
        searchRow->addWidget(m_library->takeSearchBar());
        homeLayout->addLayout(searchRow);

        // Library and playlists side by side (about 60/40); the divider can
        // be dragged, and each side scrolls on its own.
        auto* workspace = new QSplitter(Qt::Horizontal, m_home);
        workspace->setObjectName(QStringLiteral("workspace"));
        workspace->setChildrenCollapsible(false);
        workspace->setHandleWidth(theme::px(12));
        theme::setMinimumWidth(m_library, 380);
        workspace->addWidget(m_library);
        workspace->addWidget(m_playlistView);
        workspace->setStretchFactor(0, 3);
        workspace->setStretchFactor(1, 2);
        workspace->setSizes({600, 400});
        // Enough room for several rows on each side at the smallest size.
        theme::setMinimumHeight(workspace, 270);
        connect(theme::notifier(), &theme::Notifier::changed, workspace, [workspace] {
            workspace->setHandleWidth(theme::px(12));
        });
        auto* workspaceRow = new QHBoxLayout;
        workspaceRow->setContentsMargins(16, 0, 16, 16);
        workspaceRow->addWidget(workspace);
        homeLayout->addLayout(workspaceRow, 1);
    } else {
        homeLayout->addStretch();
    }

    connect(m_lyricsButton, &QPushButton::clicked, this, [this] {
        if (songActive())
            showLyrics();
    });
    connect(m_settingsButton, &QToolButton::clicked, this, [this] { openSettings(); });
    connect(m_playButton, &QPushButton::clicked, this, &MainWindow::onPlay);
    connect(m_pauseButton, &QPushButton::clicked, this, &MainWindow::onPause);
    connect(m_stopButton, &QPushButton::clicked, this, &MainWindow::onStop);
    connect(m_keyDownButton, &QPushButton::clicked, this, [this] {
        changeSettings([](SongSettings& settings) { settings.keySemitones -= kKeyStep; });
    });
    connect(m_keyUpButton, &QPushButton::clicked, this, [this] {
        changeSettings([](SongSettings& settings) { settings.keySemitones += kKeyStep; });
    });
    connect(m_keyResetButton, &QPushButton::clicked, this, [this] {
        changeSettings([](SongSettings& settings) { settings.keySemitones = 0; });
    });
    connect(m_tempoDownButton, &QPushButton::clicked, this, [this] {
        changeSettings([](SongSettings& settings) { settings.tempoPercent -= kTempoStep; });
    });
    connect(m_tempoUpButton, &QPushButton::clicked, this, [this] {
        changeSettings([](SongSettings& settings) { settings.tempoPercent += kTempoStep; });
    });
    connect(m_tempoResetButton, &QPushButton::clicked, this, [this] {
        changeSettings([](SongSettings& settings) { settings.tempoPercent = 100; });
    });

    connect(m_player, &KaraokePlayer::stateChanged, this, &MainWindow::onStateChanged);
    connect(m_player, &KaraokePlayer::stateChanged,
            m_playlistPlayback, &PlaylistPlayback::onPlayerStateChanged);
    connect(m_player, &KaraokePlayer::errorOccurred, this, &MainWindow::onError);
    connect(m_player, &KaraokePlayer::positionChanged, this, &MainWindow::updateControls);
    connect(m_player, &KaraokePlayer::positionChanged, this, [this](qint64 positionMs) {
        if (!m_playStartPending || positionMs <= 0
            || m_player->state() != KaraokePlayer::State::Playing)
            return;
        m_playStartPending = false;
        if (!m_previewing && m_libraryController)
            m_libraryController->recordPlay(m_playSongId, m_songIdentity, m_player->song().mp3Path,
                                            m_player->song().cdgPath);
    });
    connect(m_player, &KaraokePlayer::settingsChanged, this, &MainWindow::updateControls);
    connect(m_player, &KaraokePlayer::frameChanged, m_lyrics, &LyricsView::setFrame);
    connect(m_player, &KaraokePlayer::modernLyricsChanged, m_lyrics, &LyricsView::setModernLyrics);
    connect(m_player, &KaraokePlayer::positionChanged, m_lyrics,
            [this](qint64 positionMs) { m_lyrics->setPosition(positionMs); });
    // Next Up follows the playing item, the playlist's order and Autoplay
    // (never the selection), and the player's state (see onStateChanged).
    connect(m_playlistPlayback, &PlaylistPlayback::contextChanged, this, &MainWindow::updateNextUp);
    if (m_playlistView)
        connect(m_playlistView, &PlaylistView::contentsChanged, this, &MainWindow::updateNextUp);
    // Skip trailing silence during Autoplay (Settings > Playback).
    m_audibleEnds = new AudibleEnds(
        m_libraryController ? m_libraryController->enrichmentCachePath() : QString(), this);
    new SmartAutoplayEnd(m_player, m_playlistPlayback, m_playlistStore, m_preferences,
                         m_audibleEnds, this);
    connect(m_lyrics, &LyricsView::controlsRequested, this, &MainWindow::hideLyrics);
    if (m_library) {
        connect(m_library, &LibraryView::singRequested, this, &MainWindow::singLibrarySong);
        connect(m_library, &LibraryView::addRequested,
                m_playlistView, &PlaylistView::addSong);
        connect(m_playlistView, &PlaylistView::displayedPlaylistChanged,
                m_library, &LibraryView::setPlaylistAvailable);
        connect(m_playlistView, &PlaylistView::playRequested,
                this, &MainWindow::playPlaylistItem);
        // Escape in the playlist returns to the search box.
        connect(m_playlistView, &PlaylistView::backRequested, this, [this] {
            m_library->searchBox()->setFocus(Qt::OtherFocusReason);
        });
        connect(m_playlistPlayback, &PlaylistPlayback::autoplayRequested,
                this, [this](PlaylistEntry entry) { playPlaylistItem(entry, true); });
        m_library->setPlaylistAvailable(m_playlistView->displayedPlaylistId() != 0);
        // Only the pane in use shows its selection in gold: the one last
        // clicked, or holding the keyboard.
        connect(qApp, &QApplication::focusChanged, this, [this](QWidget*, QWidget* now) {
            if (now && m_home->isAncestorOf(now))
                setPlaylistInUse(m_playlistView->isAncestorOf(now));
        });
        m_library->resultsList()->viewport()->installEventFilter(this);
        m_playlistView->itemList()->viewport()->installEventFilter(this);
        connect(m_playlistView, &PlaylistView::interacted, this, [this] { setPlaylistInUse(true); });
        connect(m_library, &LibraryView::interacted, this, [this] { setPlaylistInUse(false); });
        // Now Playing follows name corrections for the song loaded, and the
        // rows' Key follows songs found again after a scan.
        const auto retitle = [this] {
            m_titlePath.clear();
            m_titleSongId = -1;
            m_songKeyForId = -1;  // an original key can come with the catalogue
            m_identities.clear();  // the files may have changed
            m_remembered->invalidate();
            refreshRowKeys();
            updateControls();
        };
        connect(m_libraryController, &LibraryController::catalogueChanged, this, retitle);
        connect(m_libraryController, &LibraryController::songKeysChanged, this, [this] {
            m_songKeyForId = -1;
            updateControls();
        });
        // The Key column appears once there is something to show in it.
        connect(m_libraryController, &LibraryController::songKeySummaryChanged,
                this, &MainWindow::updateKeyColumn);
        m_libraryController->requestSongKeySummary();
        connect(m_libraryController, &LibraryController::libraryReady, this, retitle);
        // Key/Tempo and Play follow the selection when nothing is being sung.
        connect(m_library, &LibraryView::selectionChanged, this, &MainWindow::updateControls);
        connect(m_playlistView, &PlaylistView::selectionChanged, this, &MainWindow::updateControls);
        const auto transpose = [this](qint64 songId) { return rowTranspose(songId); };
        m_library->setTransposeProvider(transpose);
        m_playlistView->setTransposeProvider(transpose);
        // Enter is decided here first (see eventFilter).
        m_library->searchBox()->installEventFilter(this);
        m_playlistView->itemList()->installEventFilter(this);
        if (m_libraryController->hasActiveRoot())
            m_library->refreshSearch();
    }

    m_lyrics->setFrame(m_player->currentFrame());
    onStateChanged(m_player->state());
    installShortcuts();
    // Sound: the volume always, the chosen output only if it is to be kept.
    m_player->setVolumePercent(m_preferences->number(pref::Volume, 100));
    if (m_preferences->flag(pref::RememberAudioOutput, true))
        m_player->setAudioOutput(m_preferences->text(pref::AudioOutput));
    else
        m_preferences->reset(pref::AudioOutput);  // this session starts on the usual output
    connect(m_preferences, &AppPreferences::changed, this, &MainWindow::applyPreference);
    for (const QString& key : {pref::ShowLabelColumn, pref::ShowPlaysColumn, pref::ShowKeyColumn,
                               pref::ConfirmRemoveSong, pref::AnalyseSongKeys})
        applyPreference(key);
    // Everything above is stated at 100%: bring it to the interface scale.
    theme::rescale(this);
    focusHome();
}

QWidget* MainWindow::buildPlayerBar()
{
    auto* bar = new QFrame(m_home);
    bar->setObjectName(QStringLiteral("playerBar"));

    // Top row: the brand and what is playing.
    auto* brandMark = new QLabel(bar);
    brandMark->setObjectName(QStringLiteral("brandMark"));
    theme::setFixedSize(brandMark, 34, 34);
    brandMark->setAlignment(Qt::AlignCenter);
    const auto drawBrand = [this, brandMark] {
        brandMark->setPixmap(ui::glyphIcon(ui::Glyph::App, theme::color::accent)
                                 .pixmap(QSize(theme::px(22), theme::px(22)), devicePixelRatioF()));
    };
    drawBrand();
    connect(theme::notifier(), &theme::Notifier::changed, brandMark, drawBrand);
    auto* appTitle = makeLabel(QStringLiteral("Frankie's Karaoke Studio"), bar,
                               QStringLiteral("appTitle"));
    auto* nowPlaying = new QFrame(bar);
    nowPlaying->setObjectName(QStringLiteral("nowPlaying"));
    m_nowPlaying = nowPlaying;
    nowPlaying->installEventFilter(this);
    // A new scale changes every width on the line: laid out again once the
    // new fonts are in place.
    connect(theme::notifier(), &theme::Notifier::changed, nowPlaying, [this] {
        QTimer::singleShot(0, this, &MainWindow::fitNowPlayingLine);
    });
    auto* nowCaption = makeLabel(QStringLiteral("NOW PLAYING:"), nowPlaying,
                                 QStringLiteral("nowPlayingCaption"));
    // Long names are shortened with "..." rather than widening the window.
    m_songLabel = makeElidedLabel(nowPlaying, QStringLiteral("nowPlayingSong"));
    m_statusLabel = makeElidedLabel(nowPlaying, QStringLiteral("playerStatus"));
    m_statusLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    // The song's own key and the key heard with Key applied, in its own
    // place (hidden while the key is not known), so nothing moves in the
    // controls below while Key is pressed.
    m_songKeyLabel = makeLabel(QString(), nowPlaying, QStringLiteral("songKeyInfo"));
    m_songKeyLabel->setVisible(false);
    // The song Autoplay plays next, on the same line (see updateNextUp).
    m_nextUpCaption = makeLabel(QStringLiteral("NEXT UP:"), nowPlaying,
                                QStringLiteral("nowPlayingCaption"));
    m_nextUpLabel = makeElidedLabel(nowPlaying, QStringLiteral("nextUpSong"));
    m_nextUpCaption->setVisible(false);
    m_nextUpLabel->setVisible(false);
    auto* nowLayout = new QHBoxLayout(nowPlaying);
    nowLayout->setContentsMargins(14, 7, 14, 7);
    nowLayout->setSpacing(8);
    nowLayout->addWidget(nowCaption);
    nowLayout->addWidget(m_songLabel, 3);
    nowLayout->addWidget(m_songKeyLabel);
    theme::addSpacing(nowLayout, 8);
    nowLayout->addWidget(m_nextUpCaption);
    nowLayout->addWidget(m_nextUpLabel, 2);
    nowLayout->addWidget(m_statusLabel, 2);

    auto* topRow = new QHBoxLayout;
    topRow->setSpacing(10);
    topRow->addWidget(brandMark);
    topRow->addWidget(appTitle);
    theme::addSpacing(topRow, 12);
    topRow->addWidget(nowPlaying, 1);
    theme::addSpacing(topRow, 4);

    // Bottom row: transport, Autoplay, Key and Tempo, then page buttons.
    // Play and Pause share one place: only the one that applies is shown.
    m_playButton = new ui::IconButton(ui::Glyph::Play, QStringLiteral("Play"), bar);
    m_playButton->setObjectName(QStringLiteral("playPauseButton"));
    m_playButton->setIcon(ui::glyphIcon(ui::Glyph::Play, theme::color::onAccent));
    m_pauseButton = new ui::IconButton(ui::Glyph::Pause, QStringLiteral("Pause"), bar);
    m_pauseButton->setObjectName(QStringLiteral("playPauseButton"));
    m_pauseButton->setIcon(ui::glyphIcon(ui::Glyph::Pause, theme::color::onAccent));
    m_stopButton = new ui::IconButton(ui::Glyph::Stop, QStringLiteral("Stop"), bar);
    m_stopButton->setObjectName(QStringLiteral("transportButton"));
    for (QPushButton* button : {m_playButton, m_pauseButton, m_stopButton})
        theme::setFixedSize(button, 48, 38);

    const auto makeStepper = [bar](const QString& title, QPushButton*& down, QLabel*& value,
                                   QPushButton*& up, QPushButton*& reset) {
        auto* row = new QHBoxLayout;
        row->setSpacing(6);
        row->addWidget(makeLabel(title, bar, QStringLiteral("controlCaption")));
        down = makeButton(QStringLiteral("\u2212"), bar, QStringLiteral("stepButton"));
        value = makeLabel(QString(), bar, QStringLiteral("settingValue"));
        value->setAlignment(Qt::AlignCenter);
        QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        mono.setBold(true);
        value->setFont(mono);
        theme::setFontPixelSize(value, 14);
        up = makeButton(QStringLiteral("+"), bar, QStringLiteral("stepButton"));
        reset = makeButton(QStringLiteral("Reset"), bar, QStringLiteral("linkButton"));
        row->addWidget(down);
        row->addWidget(value);
        row->addWidget(up);
        row->addWidget(reset);
        return row;
    };
    QHBoxLayout* keyRow = makeStepper(QStringLiteral("Key:"), m_keyDownButton, m_keyValueLabel,
                                      m_keyUpButton, m_keyResetButton);
    m_keyValueLabel->setText(QStringLiteral("0"));
    QHBoxLayout* tempoRow = makeStepper(QStringLiteral("Tempo:"), m_tempoDownButton,
                                        m_tempoValueLabel, m_tempoUpButton, m_tempoResetButton);
    m_tempoValueLabel->setText(QStringLiteral("100%"));

    m_lyricsButton = makeButton(QStringLiteral("Lyrics"), bar, QStringLiteral("ghostButton"));
    m_lyricsButton->setIcon(ui::glyphIcon(ui::Glyph::Lyrics, theme::color::text));
    m_lyricsButton->setToolTip(QStringLiteral("Back to the lyrics (Enter)"));
    m_settingsButton = new QToolButton(bar);
    m_settingsButton->setObjectName(QStringLiteral("settingsButton"));
    m_settingsButton->setFocusPolicy(Qt::NoFocus);
    m_settingsButton->setText(QStringLiteral("Settings"));
    m_settingsButton->setIcon(ui::glyphIcon(ui::Glyph::Gear, theme::color::text));
    theme::setIconSize(m_settingsButton, 18);
    m_settingsButton->setToolButtonStyle(Qt::ToolButtonIconOnly);
    m_settingsButton->setToolTip(QStringLiteral("Settings"));

    const auto separator = [bar](QHBoxLayout* row) {
        theme::addSpacing(row, 10);
        row->addWidget(makeSeparator(bar));
        theme::addSpacing(row, 10);
    };
    auto* controlRow = new QHBoxLayout;
    controlRow->setSpacing(6);
    controlRow->addWidget(m_playButton);
    controlRow->addWidget(m_pauseButton);
    controlRow->addWidget(m_stopButton);
    if (m_playlistView) {
        separator(controlRow);
        controlRow->addWidget(makeLabel(QStringLiteral("Autoplay"), bar,
                                        QStringLiteral("controlCaption")));
        controlRow->addWidget(m_playlistView->takeAutoplayButton());
        controlRow->addWidget(m_playlistView->autoplayStateLabel());
    }
    separator(controlRow);
    controlRow->addLayout(keyRow);
    separator(controlRow);
    controlRow->addLayout(tempoRow);
    controlRow->addStretch();
    // Lyrics and Settings sit at the top right, beside Now Playing. There is
    // no Exit button: the window's close button, the Exit shortcut and
    // Settings > General > Quit Application close the program.
    // Song Sharing: shown only on a computer connected to receive songs.
    m_checkSongsButton = makeButton(QStringLiteral("Check for New Songs"), bar, QStringLiteral("ghostButton"));
    m_checkSongsButton->setFocusPolicy(Qt::NoFocus);
    m_checkSongsButton->setToolTip(QStringLiteral("Songs sent from the Song Maker computer"));
    m_checkSongsButton->hide();
    topRow->addWidget(m_checkSongsButton);
    topRow->addWidget(m_lyricsButton);
    topRow->addWidget(m_settingsButton);

    auto* layout = new QVBoxLayout(bar);
    layout->setContentsMargins(18, 12, 18, 12);
    layout->setSpacing(12);
    layout->addLayout(topRow);
    layout->addLayout(controlRow);
    return bar;
}

void MainWindow::installShortcuts()
{
    // Each action goes through the same button or slot as the mouse, so a
    // disabled button (no song, no selection, a preview) does nothing here
    // either. Letters and Space typed into a text box always go to the box.
    const QHash<QString, QKeySequence> keys = shortcuts::effective(*m_preferences);
    for (const shortcuts::Action& definition : shortcuts::actions()) {
        auto* action = new QAction(definition.title, this);
        action->setObjectName(definition.id);
        action->setShortcutContext(Qt::WindowShortcut);
        action->setShortcut(keys.value(definition.id));
        const QString id = definition.id;
        connect(action, &QAction::triggered, this, [this, id] { runAction(id); });
        addAction(action);
        m_actions.insert(id, action);
    }
}

void MainWindow::runAction(const QString& id)
{
    if (QApplication::activeModalWidget())
        return;
    // While the lyrics are up only the song itself can be controlled (play,
    // pause, stop, Key, Tempo, lyrics) or the program left: nothing on the
    // hidden home screen is acted on.
    const bool songControl = id.startsWith(QLatin1String("playback."))
        || id.startsWith(QLatin1String("key.")) || id.startsWith(QLatin1String("tempo."));
    if (lyricsVisible() && !songControl && id != QLatin1String("app.exit"))
        return;
    // Play, Key and Tempo on the lyrics page are for the song being sung,
    // never for a song selected on the hidden home screen (the lyrics can
    // stay up after a song ends).
    if (lyricsVisible() && !songActive()
        && (id.startsWith(QLatin1String("key.")) || id.startsWith(QLatin1String("tempo."))
            || (id == QLatin1String("playback.playPause") && playStartsSelection())))
        return;
    // A maintenance preview is never replaced from the keyboard.
    if (m_previewing
        && (id == QLatin1String("library.sing") || id == QLatin1String("playlist.play")
            || id == QLatin1String("playback.restart") || id == QLatin1String("app.openFile")))
        return;
    const auto press = [](QAbstractButton* button) {
        if (button && button->isEnabled())
            button->click();
    };
    const auto sortBy = [this](LibrarySort sort) {
        if (m_library && m_library->sortBox()->isEnabled())
            m_library->sortBox()->setCurrentIndex(m_library->sortBox()->findData(int(sort)));
    };
    if (id == QLatin1String("playback.playPause"))
        press(m_player->state() == KaraokePlayer::State::Playing ? m_pauseButton : m_playButton);
    else if (id == QLatin1String("playback.stop"))
        press(m_stopButton);
    else if (id == QLatin1String("playback.restart")) {
        // The song loaded, from its beginning, as in v0.1.0 (not a preview,
        // and never the selection, which only Play starts).
        if (m_player->hasSong() && !m_previewing) {
            m_playlistPlayback->cancelPendingAutoplay();
            m_player->stop();
            m_errorText.clear();
            m_player->play();
            updateControls();
        }
    } else if (id == QLatin1String("playback.autoplay"))
        press(m_playlistView ? m_playlistView->autoplayButton() : nullptr);
    else if (id == QLatin1String("playback.lyrics"))
        press(m_lyricsButton);
    else if (id == QLatin1String("key.down"))
        press(m_keyDownButton);
    else if (id == QLatin1String("key.up"))
        press(m_keyUpButton);
    else if (id == QLatin1String("key.reset"))
        press(m_keyResetButton);
    else if (id == QLatin1String("tempo.down"))
        press(m_tempoDownButton);
    else if (id == QLatin1String("tempo.up"))
        press(m_tempoUpButton);
    else if (id == QLatin1String("tempo.reset"))
        press(m_tempoResetButton);
    else if (!m_library && !id.startsWith(QLatin1String("app.")))
        return;
    else if (id == QLatin1String("library.focusSearch")) {
        if (lyricsVisible())
            return;
        setPlaylistInUse(false);
        m_library->searchBox()->setFocus(Qt::ShortcutFocusReason);
        m_library->searchBox()->selectAll();
    } else if (id == QLatin1String("library.clearSearch"))
        m_library->searchBox()->clear();
    else if (id == QLatin1String("library.sing"))
        press(m_library->singButton());
    else if (id == QLatin1String("library.add"))
        press(m_library->addToPlaylistButton());
    else if (id == QLatin1String("library.sort.artistAsc"))
        sortBy(LibrarySort::ArtistAsc);
    else if (id == QLatin1String("library.sort.artistDesc"))
        sortBy(LibrarySort::ArtistDesc);
    else if (id == QLatin1String("library.sort.titleAsc"))
        sortBy(LibrarySort::TitleAsc);
    else if (id == QLatin1String("library.sort.titleDesc"))
        sortBy(LibrarySort::TitleDesc);
    else if (id == QLatin1String("library.sort.mostPlayed"))
        sortBy(LibrarySort::MostPlayed);
    else if (id == QLatin1String("library.sort.recentlyPlayed"))
        sortBy(LibrarySort::RecentlyPlayed);
    else if (id == QLatin1String("library.sort.labelAsc"))
        sortBy(LibrarySort::LabelAsc);
    else if (id == QLatin1String("playlist.play"))
        press(m_playlistView->playButton());
    else if (id == QLatin1String("playlist.moveUp"))
        press(m_playlistView->moveUpButton());
    else if (id == QLatin1String("playlist.moveDown"))
        press(m_playlistView->moveDownButton());
    else if (id == QLatin1String("playlist.remove"))
        press(m_playlistView->removeButton());
    else if (id == QLatin1String("playlist.new"))
        press(m_playlistView->newButton());
    else if (id == QLatin1String("playlist.rename"))
        press(m_playlistView->renameButton());
    else if (id == QLatin1String("playlist.delete"))
        press(m_playlistView->deleteButton());
    else if (id == QLatin1String("playlist.next"))
        m_playlistView->showAdjacentPlaylist(1);
    else if (id == QLatin1String("playlist.previous"))
        m_playlistView->showAdjacentPlaylist(-1);
    else if (id == QLatin1String("app.settings"))
        openSettings();
    else if (id == QLatin1String("app.review"))
        openMetadataReview();
    else if (id == QLatin1String("app.openFile"))
        chooseSong();
    else if (id == QLatin1String("app.changeFolder")) {
        if (m_library)
            m_library->chooseFolder();
    } else if (id == QLatin1String("app.rescan")) {
        if (m_libraryController)
            m_libraryController->requestRefreshScan();
    } else if (id == QLatin1String("app.exit"))
        close();
}

void MainWindow::applyPreference(const QString& key)
{
    if (key.startsWith(pref::ShortcutPrefix)) {
        // One change can free or take another action's keys: redo them all.
        const QHash<QString, QKeySequence> keys = shortcuts::effective(*m_preferences);
        for (auto it = m_actions.cbegin(); it != m_actions.cend(); ++it)
            it.value()->setShortcut(keys.value(it.key()));
    } else if (key == pref::ShowLabelColumn && m_library) {
        m_library->setColumnVisible(LibraryResultsModel::LabelColumn,
                                    m_preferences->flag(key, true));
    } else if (key == pref::ShowPlaysColumn && m_library) {
        m_library->setColumnVisible(LibraryResultsModel::PlaysColumn,
                                    m_preferences->flag(key, true));
    } else if (key == pref::ShowKeyColumn && m_library) {
        m_library->setColumnVisible(LibraryResultsModel::KeyColumn,
                                    m_preferences->flag(key, true));
        updateKeyColumn();
    } else if (key == pref::AnalyseSongKeys && m_libraryController) {
        m_libraryController->setSongKeyAnalysisEnabled(m_preferences->flag(key, false));
        updateKeyColumn();
    } else if (key == pref::ConfirmRemoveSong && m_playlistView) {
        m_playlistView->setConfirmRemove(m_preferences->flag(key, true));
    } else if (key == pref::Volume) {
        m_player->setVolumePercent(m_preferences->number(key, 100));
    } else if (key == pref::AudioOutput) {
        m_player->setAudioOutput(m_preferences->text(key));
    } else if (key == pref::DefaultKey || key == pref::DefaultTempo) {
        refreshRowKeys();  // songs with nothing remembered start from these
        updateControls();
    } else if (key == pref::KeepDisplayAwake) {
        applyDisplaySleep();
    } else if (key == pref::ScalePercent) {
        theme::setScalePercent(m_preferences->number(key, 100));
        fitScaleToScreen();
    } else if (key == pref::CompactRows) {
        theme::setCompactRows(m_preferences->flag(key, false));
    } else if (key == pref::AlternateRows) {
        theme::setAlternateRows(m_preferences->flag(key, true));
    }
}

void MainWindow::updateKeyColumn()
{
    if (!m_library || !m_libraryController)
        return;
    const auto summary = m_libraryController->songKeySummary();
    const bool available = m_libraryController->songKeyAnalysisEnabled()
        || (summary && (summary->confident > 0 || summary->manual > 0 || summary->made > 0));
    m_library->setKeyColumnAvailable(available);
    // The playlists show keys exactly when the library can.
    if (m_playlistView)
        m_playlistView->setKeyColumnShown(available && m_preferences->flag(pref::ShowKeyColumn, true));
}

void MainWindow::applyDisplaySleep()
{
    m_displaySleepBlocker.setActive(m_player->state() == KaraokePlayer::State::Playing
                                    && m_preferences->flag(pref::KeepDisplayAwake, true));
}

void MainWindow::setSongMakerFolder(const QString& dataFolder)
{
    m_songMakerFolder = dataFolder;
    // Shown where the engine is installed, or where songs were made before
    // (to play, change and export them).
    const bool engine = maker::EngineSetup::load(maker::EngineSetup::defaultFolder(dataFolder), nullptr).has_value();
    const bool songs = !dataFolder.isEmpty()
                       && !maker::savedSongProjects(QDir(dataFolder).filePath(QStringLiteral("My Karaoke Songs"))).isEmpty();
    // Settings > Song Maker is offered where songs can be made (the engine
    // is installed) or were made before (to play, change and export them).
    m_songMakerAvailable = !dataFolder.isEmpty() && (engine || songs);
    qCInfo(lcUi) << "Song Maker:" << (engine ? "engine installed" : "no engine") << "| made songs:" << songs;
}

SongMakerDialog* MainWindow::openSongMaker()
{
    if (m_songMakerFolder.isEmpty())
        return nullptr;
    if (!m_songMaker) {
        SongMakerDialog::Context context;
        context.dataFolder = m_songMakerFolder;
        context.sharing = m_songSharing;
        context.preview = [this](const QString& mp3) { return playSongFile(mp3); };
        const auto playing = [this](const QString& mp3) {
            return m_player->hasSong() && QFileInfo(m_player->song().mp3Path) == QFileInfo(mp3);
        };
        context.releasePreview = [this, playing](const QString& mp3) {
            if (playing(mp3))
                m_player->stop();  // stopped, the player lets go of the file
        };
        context.previewState = [this, playing](const QString& mp3) {
            using S = SongMakerDialog::PlayItState;
            if (!playing(mp3))
                return S::NotPlaying;
            switch (m_player->state()) {
            case KaraokePlayer::State::Playing: return S::Playing;
            case KaraokePlayer::State::Paused: return S::Paused;
            default: return S::NotPlaying;
            }
        };
        context.controlPreview = [this, playing](const QString& mp3, SongMakerDialog::PlayItAction action) {
            if (!playing(mp3))
                return;  // the main window has moved on to something else: left alone
            const KaraokePlayer::State state = m_player->state();
            switch (action) {
            case SongMakerDialog::PlayItAction::Pause:
                if (state == KaraokePlayer::State::Playing)
                    onPause();
                break;
            case SongMakerDialog::PlayItAction::Resume:
                if (state == KaraokePlayer::State::Paused) {
                    m_errorText.clear();
                    m_player->play();
                }
                break;
            case SongMakerDialog::PlayItAction::Stop:
                if (state == KaraokePlayer::State::Playing || state == KaraokePlayer::State::Paused)
                    onStop();  // as the main window's own Stop: the lyrics screen closes too
                break;
            }
            updateControls();
        };
        m_songMaker = new SongMakerDialog(std::move(context), this);
        m_songMaker->setAttribute(Qt::WA_DeleteOnClose);
        // Its Play It buttons follow the main window's playing.
        connect(m_player, &KaraokePlayer::stateChanged, m_songMaker, [this] {
            if (m_songMaker)
                m_songMaker->playbackChanged();
        });
    }
    m_songMaker->show();
    m_songMaker->raise();
    m_songMaker->activateWindow();
    return m_songMaker;
}

bool MainWindow::playSongFile(const QString& mp3Path)
{
    m_playlistPlayback->cancelPendingAutoplay();
    if (!loadSong(mp3Path))
        return false;
    m_playSongId = 0;
    m_playlistPlayback->clear();
    updateControls();
    m_player->play();
    return true;
}

SettingsDialog* MainWindow::openSettings()
{
    if (!m_settings) {
        SettingsDialog::Context context;
        context.preferences = m_preferences;
        context.libraryController = m_libraryController;
        context.libraryView = m_library;
        context.playlistStore = m_playlistStore;
        context.songSettings = m_settingsStore;
        context.player = m_player;
        context.dataLocations = m_dataLocations;
        context.openSongFile = [this] { chooseSong(); };
        context.openNeedsReview = [this] { openMetadataReview(); };
        // After Settings has closed, as the window's close button would.
        context.quit = [this] { QTimer::singleShot(0, this, [this] { close(); }); };
        context.updater = m_updater;
        context.installUpdate = [this] { installUpdate(); };
        context.songActive = [this] { return songActive(); };
        context.songSharing = m_songSharing;
        if (m_songMakerAvailable) {
            // Settings is modal: it closes first, then the Song Maker opens.
            context.openSongMaker = [this] {
                QTimer::singleShot(0, this, [this] {
                    if (m_settings)
                        m_settings->close();
                    openSongMaker();
                });
            };
        }
        context.songSettingsForgotten = [this] {
            m_remembered->invalidate();
            // A song loaded but not being sung starts from the defaults too.
            if (m_player->hasSong() && !songActive() && !m_previewing) {
                const SongSettings defaults = defaultSongSettings();
                m_player->setKeySemitones(defaults.keySemitones);
                m_player->setTempoPercent(defaults.tempoPercent);
            }
            refreshRowKeys();
            updateControls();
        };
        m_settings = new SettingsDialog(context, this);
        m_settings->setAttribute(Qt::WA_DeleteOnClose);
        connect(m_settings, &QDialog::finished, this, &MainWindow::restoreFocus);
    }
    QElapsedTimer timer;
    timer.start();
    // Modal, but a window of its own rather than a macOS sheet (whose
    // slide-in animation made Settings feel slow to open).
    m_settings->setWindowModality(Qt::ApplicationModal);
    m_settings->show();
    m_settings->raise();
    m_settings->activateWindow();
    qCInfo(lcTiming).noquote() << "Settings: show" << timer.nsecsElapsed() / 1000000.0 << "ms";
    return m_settings;
}

bool MainWindow::songActive() const
{
    const auto state = m_player->state();
    return !m_previewing
        && (state == KaraokePlayer::State::Playing || state == KaraokePlayer::State::Paused);
}

void MainWindow::restoreFocus()
{
    if (lyricsVisible())
        setFocus(Qt::OtherFocusReason);
    else
        focusHome();
}

void MainWindow::focusHome()
{
    if (m_library && m_library->searchBox()->isEnabled())
        m_library->searchBox()->setFocus(Qt::OtherFocusReason);
    else
        setFocus(Qt::OtherFocusReason);
}

MainWindow::~MainWindow() = default;

bool MainWindow::lyricsVisible() const
{
    return m_pages->currentWidget() == m_lyrics;
}

bool MainWindow::libraryVisible() const
{
    return m_library && m_pages->currentWidget() == m_home;
}

void MainWindow::setPlaylistInUse(bool playlist)
{
    m_playlistView->setActive(playlist);
    m_library->setActive(!playlist);
    // The gold pane is always the one the keyboard acts on: Up/Down and Enter
    // go to the playlist list or to the library's search box. (Buttons never
    // take the keyboard themselves.)
    QWidget* keyboard = playlist ? static_cast<QWidget*>(m_playlistView->itemList())
                                 : static_cast<QWidget*>(m_library->searchBox());
    if (!lyricsVisible() && keyboard->isEnabled() && focusWidget() != keyboard)
        keyboard->setFocus(Qt::MouseFocusReason);
    updateControls();  // Play, Key and Tempo follow the pane's selection
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_nowPlaying && event->type() == QEvent::Resize)
        fitNowPlayingLine();
    if (event->type() == QEvent::MouseButtonPress && m_library) {
        if (watched == m_playlistView->itemList()->viewport())
            setPlaylistInUse(true);
        else if (watched == m_library->resultsList()->viewport()
                 || watched == m_library->searchBox())
            setPlaylistInUse(false);
    }
    if (event->type() == QEvent::KeyPress && isEnterKey(static_cast<QKeyEvent*>(event))) {
        // A maintenance preview is never replaced from the keyboard.
        if (m_previewing)
            return true;
        // While a song is on, Enter in the search box or the playlist only
        // ever returns to its lyrics; it never starts another song.
        if (songActive()) {
            showLyrics();
            return true;
        }
        // With nothing searched for and no song chosen, Enter does not pick
        // the first song of the whole library.
        if (m_library && watched == m_library->searchBox()
            && m_library->searchBox()->text().trimmed().isEmpty()
            && m_library->selectedSongId() == 0)
            return true;
    }
    return QWidget::eventFilter(watched, event);
}

void MainWindow::keyPressEvent(QKeyEvent* event)
{
    if (!QApplication::activeModalWidget()) {
        if (lyricsVisible() && event->key() == Qt::Key_Escape)
            hideLyrics();
        else if (!lyricsVisible() && isEnterKey(event) && songActive())
            showLyrics();
    }
    // No other key, including Space, performs an action.
    event->accept();
}

void MainWindow::closeEvent(QCloseEvent* event)
{
    // The Song Maker first: a song being made, or unsaved changes, are not
    // dropped without asking.
    if (m_songMaker && m_songMaker->isVisible() && !m_songMaker->requestClose()) {
        event->ignore();
        return;
    }
    if (m_preferences->flag(pref::ConfirmExit, false) && !m_exitConfirmed
        && !(m_exitConfirmation && m_exitConfirmation())) {
        event->ignore();
        if (m_exitConfirmation)
            return;  // declined
        // Non-blocking, so playback is never run from a nested event loop.
        auto* box = new QMessageBox(QMessageBox::Question, QStringLiteral("Exit"),
                                    QStringLiteral("Exit Frankie's Karaoke Studio?"),
                                    QMessageBox::Yes | QMessageBox::No, this);
        box->setDefaultButton(QMessageBox::No);
        box->setAttribute(Qt::WA_DeleteOnClose);
        connect(box, &QMessageBox::finished, this, [this](int result) {
            if (result == QMessageBox::Yes) {
                m_exitConfirmed = true;
                close();
            } else {
                restoreFocus();
            }
        });
        box->open();
        return;
    }
    m_exitConfirmed = false;
    if (m_preferences->flag(pref::RememberWindow, true))
        m_preferences->setText(pref::WindowGeometry, QString::fromLatin1(saveGeometry().toBase64()));
    m_playlistPlayback->cancelPendingAutoplay();
    m_player->stop();
    event->accept();
}

void MainWindow::setKeepScaleWithinScreen(bool keep)
{
    m_keepScaleWithinScreen = keep;
    m_fittedRoom = {};
    if (!keep) {
        for (const QMetaObject::Connection& connection : std::as_const(m_screenConnections))
            disconnect(connection);
        m_screenConnections.clear();
        theme::setScaleLimitPercent(theme::kMaxScalePercent);
        return;
    }
    watchScreen();
    fitScaleToScreen();
}

void MainWindow::watchScreen()
{
    for (const QMetaObject::Connection& connection : std::as_const(m_screenConnections))
        disconnect(connection);
    m_screenConnections.clear();
    if (!m_keepScaleWithinScreen)
        return;
    // Moved to another screen, or this screen changed (resolution, Windows
    // display scaling, taskbar): fit again.
    if (QWindow* window = windowHandle()) {
        m_screenConnections.append(connect(window, &QWindow::screenChanged, this, [this] {
            watchScreen();
            fitScaleToScreen();
        }));
    }
    if (QScreen* where = screen()) {
        m_screenConnections.append(connect(where, &QScreen::geometryChanged, this,
                                           &MainWindow::fitScaleToScreen));
        m_screenConnections.append(connect(where, &QScreen::availableGeometryChanged, this,
                                           &MainWindow::fitScaleToScreen));
        m_screenConnections.append(connect(where, &QScreen::logicalDotsPerInchChanged, this,
                                           &MainWindow::fitScaleToScreen));
    }
}

void MainWindow::fitScaleToScreen()
{
    const QScreen* where = screen();
    if (!m_keepScaleWithinScreen || m_fittingScale || !where)
        return;
    const QScopedValueRollback<bool> fitting(m_fittingScale, true);
    const bool fullScreen = windowState() & Qt::WindowFullScreen;
    QSize room = fullScreen ? where->geometry().size() : where->availableGeometry().size();
    if (!fullScreen)
        room -= frameGeometry().size() - geometry().size();  // title bar and borders
    // Nothing to do when neither the room nor the choice changed (screens
    // report many changes that leave the room as it was).
    const auto currentlyFits = [this, room] {
        const QSize needed = minimumSizeHint();
        return needed.width() <= room.width() && needed.height() <= room.height();
    };
    if (room == m_fittedRoom && theme::chosenScalePercent() == m_fittedChosenScale && currentlyFits())
        return;
    m_fittedRoom = room;
    m_fittedChosenScale = theme::chosenScalePercent();
    const auto ratio = [this, room] {
        const QSize needed = minimumSizeHint();
        if (!needed.isValid() || needed.isEmpty())
            return 1.0;
        return std::min(double(room.width()) / needed.width(), double(room.height()) / needed.height());
    };
    // Sizes grow in step with the scale, so start from an estimate, then make
    // sure: a step smaller until everything fits (80% is the smallest).
    const int step = theme::kScaleStepPercent;
    const int estimate = int(theme::scalePercent() * ratio() + 1e-6) / step * step;
    theme::setScaleLimitPercent(estimate >= theme::chosenScalePercent() ? theme::kMaxScalePercent
                                                                        : estimate);
    while (ratio() < 1.0 && theme::scalePercent() > theme::kMinScalePercent)
        theme::setScaleLimitPercent(theme::scalePercent() - step);
    // A window that grew to an earlier, larger minimum is not shrunk by the
    // system (full screen neither): bring it back within the screen.
    if (isVisible() && (width() > room.width() || height() > room.height())) {
        if (fullScreen)
            setGeometry(where->geometry());
        else
            resize(size().boundedTo(room));
    }
    if (theme::scalePercent() < theme::chosenScalePercent()) {
        qCInfo(lcUi) << "Interface size" << theme::scalePercent() << "% instead of"
                     << theme::chosenScalePercent() << "% so the window fits the screen" << room
                     << "(device pixel ratio" << where->devicePixelRatio() << ")";
    }
}

void MainWindow::changeEvent(QEvent* event)
{
    QWidget::changeEvent(event);
    if (event->type() == QEvent::WindowStateChange)
        fitScaleToScreen();  // full screen has more room than a window
    if (event->type() == QEvent::ActivationChange && isActiveWindow()) {
        QWidget* focused = QApplication::focusWidget();
        if (lyricsVisible()) {
            if (focused != this)
                setFocus(Qt::OtherFocusReason);
        } else if (!focused || focused == this || !m_home->isAncestorOf(focused)) {
            focusHome();
        }
    }
}

MetadataReviewDialog* MainWindow::openMetadataReview()
{
    if (!m_libraryController)
        return nullptr;
    if (!m_review) {
        m_review = new MetadataReviewDialog(m_libraryController, this);
        m_review->setPreviewAvailable(true);
        connect(m_review, &MetadataReviewDialog::previewRequested, this, [this](qint64 songId) {
            QString error;
            if (!previewSong(songId, &error) && m_review)
                m_review->showPreviewMessage(error);
        });
        connect(m_review, &MetadataReviewDialog::previewStopRequested,
                this, &MainWindow::stopPreview);
        // Closing the maintenance screen ends its preview.
        connect(m_review, &QDialog::finished, this, &MainWindow::stopPreview);
        connect(m_player, &KaraokePlayer::frameChanged, m_review, [this](const QImage& frame) {
            if (m_previewing)
                m_review->showPreviewFrame(frame);
        });
        theme::rescale(m_review);
    }
    m_review->refresh();
    m_review->show();
    m_review->raise();
    m_review->activateWindow();
    return m_review;
}

bool MainWindow::previewSong(qint64 songId, QString* error)
{
    m_playlistPlayback->cancelPendingAutoplay();
    const auto fail = [error](const QString& message) {
        if (error)
            *error = message;
        return false;
    };
    if (!m_libraryController)
        return fail(QStringLiteral("The song library is unavailable."));
    QString lookupError;
    const PlaybackPaths paths = m_libraryController->playbackPathsForAny(songId, &lookupError);
    if (!paths.playable() || !QFileInfo::exists(paths.mp3Path)
        || !QFileInfo::exists(paths.graphicsPath)) {
        qCWarning(lcUi).noquote() << "Preview song is unavailable:" << lookupError << paths.reason;
        return fail(QStringLiteral("This song can't be played right now (is its music drive connected?)."));
    }
    if (!loadSong(paths.mp3Path))
        return fail(QStringLiteral("This song could not be opened."));
    // Set after loading: stopping the previous song must not end the preview.
    // The song is known, but a preview never counts as a play.
    m_playSongId = songId;
    m_playlistPlayback->clear();
    setPreviewing(true);
    m_player->play();
    if (m_player->state() == KaraokePlayer::State::Error) {
        setPreviewing(false);
        return fail(QStringLiteral("This song could not be played."));
    }
    return true;
}

void MainWindow::stopPreview()
{
    if (!m_previewing)
        return;
    m_playlistPlayback->cancelPendingAutoplay();
    m_player->stop();
    setPreviewing(false);
}

void MainWindow::setPreviewing(bool previewing)
{
    if (m_previewing == previewing)
        return;
    m_previewing = previewing;
    updateControls();
    if (!m_review)
        return;
    const SongPair& song = m_player->song();
    m_review->setPreviewState(previewing, previewing
        ? QFileInfo(song.mp3Path).completeBaseName() : QString());
    if (previewing)
        m_review->showPreviewFrame(m_player->currentFrame());
}

void MainWindow::singLibrarySong(qint64 songId)
{
    m_playlistPlayback->cancelPendingAutoplay();
    if (!m_libraryController)
        return;
    if (!m_libraryController->songFolderConnected(songId)) {
        m_library->showMessage(QStringLiteral("This song's music drive is not connected."));
        m_libraryController->recheckRoot();  // shown as not available
        return;
    }
    QString error;
    const PlaybackPaths paths = m_libraryController->playbackPathsFor(songId, &error);
    if (!paths.playable() || !QFileInfo::exists(paths.mp3Path)
        || !QFileInfo::exists(paths.graphicsPath)) {
        qCWarning(lcUi).noquote() << "Catalogue song is missing:" << error << paths.reason;
        m_library->showMessage(
            QStringLiteral("This song can't be found. The library will be checked again."));
        m_libraryController->requestRefreshScan();
        return;
    }
    if (!loadSong(paths.mp3Path))
        return;
    m_playSongId = songId;
    noteLoadedSong();
    m_playlistPlayback->clear();
    updateControls();
    // Singing a library song starts it straight away (and shows its lyrics),
    // just like Play.
    m_player->play();
}

void MainWindow::playPlaylistItem(PlaylistEntry entry, bool autoplay)
{
    if (!autoplay)
        m_playlistPlayback->cancelPendingAutoplay();
    const auto unavailable = [this] {
        const QString message = QStringLiteral("This song can't be found right now.");
        if (m_playlistView)
            m_playlistView->showMessage(message);
        m_errorText = message;
        updateControls();
    };
    if (!m_libraryController || !m_playlistStore) {
        unavailable();
        return;
    }
    QString error;
    const PlaylistSongResolution resolution =
        m_libraryController->resolvePlaylistSong(entry, &error);
    if (!resolution) {
        unavailable();
        return;
    }
    if (resolution.updateStoredSongId
        && !m_playlistStore->updateSongId(entry.itemId, resolution.songId, &error)) {
        qCWarning(lcUi).noquote()
            << "Could not cache resolved playlist song ID; continuing playback:" << error;
    }
    const PlaybackPaths paths = m_libraryController->playbackPathsForAny(
        resolution.songId, &error);
    if (!paths.playable() || !QFileInfo::exists(paths.mp3Path)
        || !QFileInfo::exists(paths.graphicsPath)) {
        unavailable();
        return;
    }
    if (!loadSong(paths.mp3Path)) {
        if (autoplay)
            unavailable();
        return;
    }
    if (m_player->state() == KaraokePlayer::State::Error
        || m_player->state() == KaraokePlayer::State::Empty) {
        m_playlistPlayback->clear();
        return;
    }
    m_playSongId = resolution.songId;
    noteLoadedSong();
    updateControls();
    m_playlistPlayback->startedFromPlaylist(entry.playlistId, entry.itemId);
    m_player->play();
}

void MainWindow::chooseSong()
{
    m_playlistPlayback->cancelPendingAutoplay();
    QSettings settings;
    QString startDir = settings.value(QStringLiteral("lastSongFolder")).toString();
    if (startDir.isEmpty() || !QFileInfo(startDir).isDir())
        startDir = QStandardPaths::writableLocation(QStandardPaths::MusicLocation);

    const QString path = QFileDialog::getOpenFileName(
        this, QStringLiteral("Open Song"), startDir,
        QStringLiteral("Karaoke songs (*.mp3 *.cdg *.MP3 *.CDG)"));
    restoreFocus();
    if (path.isEmpty())
        return;  // Cancelled: whatever was playing carries on.

    settings.setValue(QStringLiteral("lastSongFolder"), QFileInfo(path).absolutePath());
    openSong(path);
}

bool MainWindow::openSong(const QString& path)
{
    if (!loadSong(path))
        return false;
    // A file opened directly counts as its catalogue song when it is one.
    if (m_libraryController)
        m_playSongId = m_libraryController->songIdForMp3File(m_player->song().mp3Path);
    noteLoadedSong();
    m_playlistPlayback->clear();
    updateControls();
    return true;
}

bool MainWindow::loadSong(const QString& path)
{
    qCInfo(lcUi) << "Opening" << path;
    // Any other song ends a preview. It is stopped first, so a replacement
    // that turns out to be unplayable cannot leave the preview running unseen.
    stopPreview();
    hideLyrics();
    m_errorText.clear();

    const SongPairResult result = resolveSongPair(path);
    if (!result.pair.isValid()) {
        qCWarning(lcUi) << "Cannot open song:" << result.error;
        showError(result.error);
        updateControls();
        return false;
    }
    const SongPair previousSong = m_player->song();
    const bool hadPreviousSong = m_player->hasSong();
    // Background key analysis leaves the music drive to the song.
    if (m_libraryController)
        m_libraryController->holdSongKeysForSong();
    if (!m_player->load(result.pair)) {
        const bool previousSongKept = hadPreviousSong && m_player->hasSong()
            && m_player->song().mp3Path == previousSong.mp3Path
            && m_player->song().cdgPath == previousSong.cdgPath;
        if (!previousSongKept
            && (m_player->state() == KaraokePlayer::State::Error
                || m_player->state() == KaraokePlayer::State::Empty))
            m_playlistPlayback->clear();
        return false; // load() reports its own errors.
    }

    // A new song is loaded; the caller names its catalogue song, if any. (A
    // rejected load keeps the previous song, and with it the previous id.)
    m_playSongId = 0;
    m_songIdentity = songIdentity(result.pair);
    m_identityWarningLogged = false;
    if (m_songIdentity.isEmpty()) {
        qCWarning(lcUi) << "Song settings cannot be saved because its files could not be fingerprinted";
        m_identityWarningLogged = true;
    }
    // A song sung before keeps its own Key/Tempo; any other starts from the
    // defaults chosen in Settings (normally 0 and 100%).
    const SongSettings settings = songSettingsFor(m_songIdentity);
    m_player->setKeySemitones(settings.keySemitones);
    m_player->setTempoPercent(settings.tempoPercent);
    updateControls();
    return true;
}

void MainWindow::onPlay()
{
    // Nothing being sung: Play starts the song selected, as Sing This Song
    // or the playlist's Play would.
    if (playStartsSelection()) {
        if (hasPlayableSelection())
            playSelectedSong();
        return;
    }
    setPreviewing(false);  // the main Play button is normal singing
    m_playlistPlayback->cancelPendingAutoplay();
    m_errorText.clear();
    m_player->play();
    updateControls();
}

void MainWindow::onPause()
{
    m_player->pause();
}

void MainWindow::onStop()
{
    m_playlistPlayback->cancelPendingAutoplay();
    m_player->stop();
    hideLyrics();
}

MainWindow::ControlTarget MainWindow::controlTarget() const
{
    using State = KaraokePlayer::State;
    using Kind = ControlTarget::Kind;
    if (m_previewing)
        return {};  // Key/Tempo belong to singing, not to a maintenance preview
    const State state = m_player->state();
    const bool hasSong = m_player->hasSong();
    if (hasSong && (state == State::Playing || state == State::Paused || state == State::Ready))
        return {Kind::Loaded, m_playSongId};
    // Without a library the song last opened stays the one to play.
    if (!m_library)
        return hasSong ? ControlTarget{Kind::Loaded, m_playSongId} : ControlTarget{};
    if (const qint64 songId = selectedSongId())
        return {Kind::Selected, songId};
    return {};
}

bool MainWindow::playStartsSelection() const
{
    using State = KaraokePlayer::State;
    if (!m_library || m_previewing)
        return false;
    const State state = m_player->state();
    return !(m_player->hasSong()
             && (state == State::Playing || state == State::Paused || state == State::Ready));
}

bool MainWindow::hasPlayableSelection() const
{
    if (!m_library)
        return false;
    // A playlist row goes to the playlist's Play even when its song cannot
    // be found now (which then says so).
    return m_playlistView->isActive() ? m_playlistView->selectedItemId() != 0
                                      : m_library->selectedSongId() != 0;
}

void MainWindow::noteLoadedSong()
{
    if (m_playSongId <= 0 || m_songIdentity.isEmpty())
        return;
    std::optional<SongSettings> settings;
    if (m_settingsStore->hasSettingsFor(m_songIdentity)) {
        settings = m_settingsStore->settingsFor(m_songIdentity).clamped();
        // Moved or renamed since its settings were remembered: they are
        // remembered for where it is now, so its rows show them after a
        // restart too.
        const QString last = m_settingsStore->lastPathFor(m_songIdentity);
        if (!last.isEmpty()
            && last != QFileInfo(m_player->song().mp3Path).absoluteFilePath())
            m_settingsStore->store(m_songIdentity, *settings, m_player->song());
    }
    m_remembered->learn(m_playSongId, m_songIdentity, settings);
    refreshRowKeys();
}

qint64 MainWindow::selectedSongId() const
{
    if (!m_library)
        return 0;
    return m_playlistView->isActive() ? m_playlistView->selectedSongId()
                                      : m_library->selectedSongId();
}

void MainWindow::playSelectedSong()
{
    if (m_playlistView->isActive())
        m_playlistView->playSelected();
    else
        singLibrarySong(m_library->selectedSongId());
}

void MainWindow::changeSettings(const std::function<void(SongSettings&)>& change)
{
    const ControlTarget target = controlTarget();
    if (target.kind == ControlTarget::Kind::Selected) {
        changeSelectedSettings(target.songId, change);
        return;
    }
    if (target.kind == ControlTarget::Kind::None)
        return;
    SongSettings settings{m_player->keySemitones(), m_player->tempoPercent()};
    change(settings);
    settings = settings.clamped();
    m_player->setKeySemitones(settings.keySemitones);
    m_player->setTempoPercent(settings.tempoPercent);
    persistCurrentSettings();
    refreshRowKeys();
    updateControls();
}

bool MainWindow::changeSelectedSettings(qint64 songId,
                                        const std::function<void(SongSettings&)>& change)
{
    // Remembered under the song's identity, exactly as if it were playing,
    // so it starts from them. Nothing is played or loaded.
    QString error;
    const PlaybackPaths paths = m_libraryController->playbackPathsForAny(songId, &error);
    SongPair pair;
    if (paths.playable() && QFileInfo::exists(paths.mp3Path) && QFileInfo::exists(paths.graphicsPath))
        pair = resolveSongPair(paths.mp3Path).pair;
    const QString identity = pair.isValid() ? identityOf(pair) : QString();
    if (identity.isEmpty()) {
        qCWarning(lcUi).noquote() << "Key/Tempo of song" << songId << "not changed:" << error
                                  << paths.reason;
        const QString message = QStringLiteral(
            "This song's Key and Tempo can't be changed right now (is its music drive connected?).");
        if (m_playlistView->isActive())
            m_playlistView->showMessage(message);
        else
            m_library->showMessage(message);
        return false;
    }
    SongSettings settings = songSettingsFor(identity);
    change(settings);
    settings = settings.clamped();
    const bool saved = m_settingsStore->store(identity, settings, pair);
    m_remembered->learn(songId, identity, settings);
    // The same song, stopped in the player, would start from them too.
    if (m_player->hasSong() && identity == m_songIdentity) {
        m_player->setKeySemitones(settings.keySemitones);
        m_player->setTempoPercent(settings.tempoPercent);
    }
    qCInfo(lcUi) << "Key/Tempo for song" << songId << "before it plays:" << settings.keySemitones
                 << settings.tempoPercent << (saved ? "(saved)" : "(NOT saved)");
    if (!saved) {
        // Still used until the program closes, but not kept after that.
        const QString message = QStringLiteral(
            "This song's Key and Tempo are used for now, but could not be saved for next time.");
        if (m_playlistView->isActive())
            m_playlistView->showMessage(message);
        else
            m_library->showMessage(message);
    }
    refreshRowKeys();
    updateControls();
    return true;
}

SongSettings MainWindow::defaultSongSettings() const
{
    // A song sung before keeps its own Key/Tempo; any other starts from the
    // defaults chosen in Settings (normally 0 and 100%).
    return SongSettings{m_preferences->number(pref::DefaultKey, 0),
                        m_preferences->number(pref::DefaultTempo, 100)}.clamped();
}

SongSettings MainWindow::songSettingsFor(const QString& identity) const
{
    return !identity.isEmpty() && m_settingsStore->hasSettingsFor(identity)
        ? m_settingsStore->settingsFor(identity).clamped()
        : defaultSongSettings();
}

SongSettings MainWindow::selectedSongSettings(qint64 songId)
{
    return m_remembered->settingsFor(songId).value_or(defaultSongSettings());
}

QString MainWindow::identityOf(const SongPair& pair)
{
    const QFileInfo mp3(pair.mp3Path);
    const QFileInfo cdg(pair.cdgPath);
    const QString key = QStringLiteral("%1|%2|%3|%4|%5|%6")
        .arg(mp3.absoluteFilePath()).arg(mp3.size()).arg(mp3.lastModified().toMSecsSinceEpoch())
        .arg(cdg.absoluteFilePath()).arg(cdg.size()).arg(cdg.lastModified().toMSecsSinceEpoch());
    if (const auto known = m_identities.constFind(key); known != m_identities.cend())
        return *known;
    const QString identity = songIdentity(pair);
    if (!identity.isEmpty())
        m_identities.insert(key, identity);
    return identity;
}

int MainWindow::rowTranspose(qint64 songId)
{
    // The song being sung shows the Key heard now.
    if (songActive() && songId == m_playSongId)
        return m_player->keySemitones();
    return selectedSongSettings(songId).keySemitones;
}

void MainWindow::refreshRowKeys()
{
    if (!m_library)
        return;
    m_library->refreshKeys();
    m_playlistView->refreshKeys();
}

void MainWindow::persistCurrentSettings()
{
    // A preview never writes Key/Tempo memory.
    if (!m_player->hasSong() || m_previewing)
        return;
    if (m_songIdentity.isEmpty()) {
        if (!m_identityWarningLogged) {
            qCWarning(lcUi) << "Song settings cannot be saved because its identity is unavailable";
            m_identityWarningLogged = true;
        }
        return;
    }
    const SongSettings settings{m_player->keySemitones(), m_player->tempoPercent()};
    m_settingsStore->store(m_songIdentity, settings, m_player->song());
    m_remembered->learn(m_playSongId, m_songIdentity, settings);
}

void MainWindow::showLyrics()
{
    if (m_previewing)
        return;  // a preview's lyrics stay in the maintenance screen
    // Coming back from the lyrics returns the keyboard to where it was.
    if (!lyricsVisible()) {
        QWidget* focused = focusWidget();
        m_homeFocus = focused && m_home->isAncestorOf(focused) ? focused : nullptr;
    }
    m_lyrics->setFrame(m_player->currentFrame());
    // Re-entering fullscreen after the user leaves it is the one intentional
    // window-state change: Play/Enter must always fill the screen.
    if (!isFullScreen())
        showFullScreen();
    m_pages->setCurrentWidget(m_lyrics);
    setFocus(Qt::OtherFocusReason);
}

void MainWindow::hideLyrics()
{
    const bool fromLyrics = lyricsVisible();
    m_pages->setCurrentWidget(m_home);
    QWidget* focused = focusWidget();
    if (fromLyrics && m_homeFocus && m_homeFocus->isVisible() && m_homeFocus->isEnabled())
        m_homeFocus->setFocus(Qt::OtherFocusReason);
    else if (fromLyrics || !focused || focused == this || !m_home->isAncestorOf(focused))
        focusHome();  // (already on the home screen: the keyboard stays put)
    // Back on the home screen: notice a music drive connected meanwhile.
    if (fromLyrics && m_libraryController)
        m_libraryController->recheckRoot();
}

void MainWindow::onStateChanged(KaraokePlayer::State state)
{
    // A play counts once per start from the beginning (not on resume after
    // Pause, never for a maintenance preview), when its audio first advances.
    const KaraokePlayer::State previous = m_lastPlayerState;
    m_lastPlayerState = state;
    // The song being sung shows its live Key in the rows; once it is not,
    // its remembered one (or the default) again.
    const auto active = [](KaraokePlayer::State s) {
        return s == KaraokePlayer::State::Playing || s == KaraokePlayer::State::Paused;
    };
    if (active(previous) != active(state))
        refreshRowKeys();
    if (state == KaraokePlayer::State::Playing) {
        if (previous != KaraokePlayer::State::Paused && previous != KaraokePlayer::State::Playing)
            m_playStartPending = !m_previewing && m_playSongId != 0 && m_libraryController;
    } else if (state != KaraokePlayer::State::Paused) {
        m_playStartPending = false;
    }
    if (m_libraryController) {
        m_libraryController->setPlaybackActive(
            state == KaraokePlayer::State::Playing || state == KaraokePlayer::State::Paused);
    }
    m_errorText.clear();
    applyDisplaySleep();
    if (state == KaraokePlayer::State::Playing && !m_previewing)
        m_sungThisSession = true;
    switch (state) {
    case KaraokePlayer::State::Playing:
        // A preview's lyrics stay in the maintenance screen.
        if (!m_previewing)
            showLyrics();
        break;
    case KaraokePlayer::State::Finished:
        setPreviewing(false);
        // The lyrics may stay up at the end of a song (Settings); Autoplay
        // still moves on to the next playlist song.
        if (m_preferences->flag(pref::ReturnHomeAtEnd, true))
            hideLyrics();
        break;
    case KaraokePlayer::State::Stopped:
    case KaraokePlayer::State::Error:
    case KaraokePlayer::State::Empty:
        setPreviewing(false);
        hideLyrics();
        break;
    default:
        break;
    }
    updateControls();
    updateNextUp();
}

void MainWindow::onError(const QString& message)
{
    hideLyrics();
    showError(message);
    updateControls();
}

void MainWindow::setUpdater(Updater* updater)
{
    m_updater = updater;
    if (!m_updater)
        return;
    connect(m_updater, &Updater::stateChanged, this, [this] {
        switch (m_updater->state()) {
        case Updater::State::Available:
            // Offered once at start-up: only before anything has been sung,
            // and never over another window.
            if (std::exchange(m_offerUpdate, false) && !m_sungThisSession && !songActive()
                && !QApplication::activeModalWidget() && !m_settings) {
                auto* box = new QMessageBox(
                    QMessageBox::Question, QStringLiteral("Frankie's Karaoke Studio"),
                    QStringLiteral("A new version of Frankie's Karaoke Studio is ready: version %1.\n\n"
                                   "Install it now? The program will close, update itself and open "
                                   "again in about a minute. Songs, playlists and settings are kept.")
                        .arg(m_updater->available()->version.toString()),
                    QMessageBox::NoButton, this);
                QPushButton* now = box->addButton(QStringLiteral("Install Now"), QMessageBox::AcceptRole);
                box->addButton(QStringLiteral("Later"), QMessageBox::RejectRole);
                box->setDefaultButton(now);
                box->setAttribute(Qt::WA_DeleteOnClose);
                connect(box, &QMessageBox::finished, this, [this, box, now] {
                    if (box->clickedButton() == now)
                        installUpdate();
                    else
                        restoreFocus();
                });
                box->open();
            }
            break;
        case Updater::State::Ready:
            if (std::exchange(m_installWhenReady, false)) {
                if (songActive()) {
                    showError(QStringLiteral("The update is ready. It will be offered again when no song "
                                             "is playing (Settings > About)."));
                    break;
                }
                QString error;
                if (m_updater->startInstall(&error)) {
                    // The installer waits for the program to close.
                    if (m_settings)
                        m_settings->close();
                    m_exitConfirmed = true;
                    close();
                }
            }
            break;
        case Updater::State::Failed:
            if (std::exchange(m_installWhenReady, false))
                showError(QStringLiteral("The update did not work: %1.\n\nNothing has been changed.")
                              .arg(m_updater->message()));
            break;
        default:
            break;
        }
    });
}

void MainWindow::installUpdate()
{
    if (!m_updater || !m_updater->available())
        return;
    if (songActive()) {
        showError(QStringLiteral("Please stop the song before updating."));
        return;
    }
    m_installWhenReady = true;
    if (m_updater->state() == Updater::State::Ready) {
        // Ready already: go on at once, as on reaching Ready.
        emit m_updater->stateChanged();
        return;
    }
    m_updater->download();
}

void MainWindow::setSongSharing(SongSharing* sharing)
{
    m_songSharing = sharing;
    if (m_checkSongsButton) {
        disconnect(m_checkSongsButton, &QPushButton::clicked, this, nullptr);
        connect(m_checkSongsButton, &QPushButton::clicked, this, [this] { openReceiveSongs(); });
    }
    if (sharing) {
        connect(sharing, &SongSharing::connectionChanged, this, [this] { refreshCheckSongsButton(); });
        connect(sharing, &SongSharing::songsReceived, this, [this] { refreshCheckSongsButton(); });
    }
    refreshCheckSongsButton();
}

void MainWindow::refreshCheckSongsButton(int available)
{
    if (!m_checkSongsButton)
        return;
    m_checkSongsButton->setVisible(m_songSharing && m_songSharing->receives());
    m_checkSongsButton->setText(available > 0 ? QStringLiteral("New Songs (%1)").arg(available)
                                              : QStringLiteral("Check for New Songs"));
}

ReceiveSongsDialog* MainWindow::openReceiveSongs()
{
    if (!m_songSharing || !m_songSharing->receives())
        return nullptr;
    if (m_receiveSongs) {
        m_receiveSongs->raise();
        m_receiveSongs->activateWindow();
        return m_receiveSongs;
    }
    ReceiveSongsDialog::Context context;
    context.sharing = m_songSharing;
    context.songActive = [this] { return songActive(); };
    auto* dialog = new ReceiveSongsDialog(context, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    m_receiveSongs = dialog;
    refreshCheckSongsButton();
    connect(dialog, &QDialog::finished, this, &MainWindow::restoreFocus);
    dialog->open();
    return dialog;
}

void MainWindow::scheduleSongCheck(int delayMs)
{
    if (!m_songSharing || !m_songSharing->receives() || !m_preferences
        || !m_preferences->flag(pref::CheckForSongs, true))
        return;
    QTimer::singleShot(delayMs, this, [this] {
        if (m_sungThisSession || songActive() || m_receiveSongs || !m_songSharing
            || !m_songSharing->receives() || m_songSharing->busy())
            return;
        const QPointer<MainWindow> self(this);
        m_songSharing->check([self](const songs::CheckResult& result) {
            if (!self || !result.ok)
                return;
            int available = 0;
            for (const songs::AvailableSong& song : result.songs) {
                available += song.status == songs::LocalStatus::New || song.status == songs::LocalStatus::Updated
                    ? 1 : 0;
            }
            self->refreshCheckSongsButton(available);
        });
    });
}

void MainWindow::scheduleUpdateCheck(int delayMs)
{
    if (!m_updater || m_updater->state() == Updater::State::NotConfigured)
        return;
    QTimer::singleShot(delayMs, this, [this] {
        if (m_sungThisSession || m_updater->state() != Updater::State::Idle)
            return;
        m_offerUpdate = true;
        m_updater->check();
    });
}

void MainWindow::showUpdateResult(bool installed, const QString& version, const QString& detail)
{
    const QString current = QCoreApplication::applicationVersion();
    QString text;
    if (installed && version == current) {
        text = QStringLiteral("Frankie's Karaoke Studio has been updated to version %1. Songs, playlists "
                              "and settings are as they were.").arg(version);
    } else {
        text = QStringLiteral("The update to version %1 could not be installed%2. Version %3 is still "
                              "installed and works as before.")
                   .arg(version, detail.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(detail), current);
    }
    if (!m_showErrorDialogs) {
        m_errorText = text;
        updateControls();
        return;
    }
    auto* box = new QMessageBox(installed && version == current ? QMessageBox::Information : QMessageBox::Warning,
                                QStringLiteral("Frankie's Karaoke Studio"), text, QMessageBox::Ok, this);
    box->setAttribute(Qt::WA_DeleteOnClose);
    connect(box, &QDialog::finished, this, &MainWindow::restoreFocus);
    box->open();
}

void MainWindow::showError(const QString& message)
{
    m_errorText = message;
    if (!m_showErrorDialogs)
        return;
    // Non-blocking so playback timers are never run from a nested event loop.
    auto* box = new QMessageBox(QMessageBox::Warning, QStringLiteral("Frankie's Karaoke Studio"),
                                message, QMessageBox::Ok, this);
    box->setAttribute(Qt::WA_DeleteOnClose);
    connect(box, &QDialog::finished, this, &MainWindow::restoreFocus);
    box->open();
}

QString MainWindow::statusText() const
{
    return m_statusLabel->text();
}

QString MainWindow::songTitle()
{
    const QString path = m_player->song().mp3Path;
    if (path != m_titlePath || m_playSongId != m_titleSongId) {
        m_titlePath = path;
        m_titleSongId = m_playSongId;
        m_title = m_player->song().displayName();
        const auto song = m_libraryController && m_playSongId != 0
            ? m_libraryController->songRef(m_playSongId) : std::nullopt;
        if (song && !song->title.trimmed().isEmpty()) {
            const QString artist = song->artist.trimmed();
            m_title = artist.isEmpty() ? song->title.trimmed()
                                       : artist + QStringLiteral(" \u2013 ") + song->title.trimmed();
        }
    }
    return m_title;
}

QString MainWindow::songText() const
{
    return m_songLabel->text();
}

QString MainWindow::nextUpText() const
{
    return m_nextUpLabel ? m_nextUpLabel->text() : QString();
}

bool MainWindow::nextUpShown() const
{
    return m_nextUpLabel && !m_nextUpLabel->isHidden();
}

void MainWindow::updateNextUp()
{
    if (!m_nextUpLabel)
        return;
    using State = KaraokePlayer::State;
    const State state = m_player->state();
    const std::optional<PlaybackContext> context = m_playlistPlayback->context();
    QString next;
    if (context && !m_previewing && (state == State::Playing || state == State::Paused)
        && m_playlistStore && m_playlistStore->isOpen() && m_playlistStore->autoplay()) {
        if (const std::optional<PlaylistEntry> entry =
                m_playlistStore->itemAfter(context->playlistId, context->itemId)) {
            // Named as Now Playing names a song: from the library when it
            // knows the song (found as playing it would find it, never by
            // a remembered id alone), else as the playlist remembers it.
            const PlaylistSongResolution resolution = m_libraryController
                ? m_libraryController->resolvePlaylistSong(*entry) : PlaylistSongResolution{};
            const auto song = resolution ? m_libraryController->songRef(resolution.songId)
                                         : std::nullopt;
            QString title = song ? song->title.trimmed() : entry->title.trimmed();
            QString artist = song ? song->artist.trimmed() : entry->artist.trimmed();
            if (title.isEmpty()) {
                title = QFileInfo(entry->mp3RelPath).completeBaseName();
                artist.clear();
            }
            next = artist.isEmpty() ? title : artist + QStringLiteral(" \u2013 ") + title;
        }
    }
    m_nextUpLabel->setText(next);
    m_nextUpLabel->setToolTip(next.isEmpty() ? QString() : QStringLiteral("Next up: %1").arg(next));
    fitNowPlayingLine();
}

void MainWindow::fitNowPlayingLine()
{
    if (!m_nowPlaying || !m_nextUpLabel)
        return;
    // Worked out again only when something it depends on has changed (it is
    // asked on every position tick, when usually nothing has).
    const QString inputs = QStringLiteral("%1|%2|%3|%4|%5|%6|%7")
        .arg(m_nowPlaying->width()).arg(theme::px(100)).arg(m_songLabel->text(), m_nextUpLabel->text(),
             m_statusLabel->text(), m_songKeyLabel->isHidden() ? QString() : m_songKeyLabel->text())
        .arg(m_nowPlaying->isVisible());
    if (inputs == m_fittedInputs)
        return;
    m_fittedInputs = inputs;
    // Measured in the fonts the style sheet gives them at this scale.
    for (QWidget* part : m_nowPlaying->findChildren<QWidget*>())
        part->ensurePolished();
    // The room the song, Next Up and the status share: the line less its
    // other parts (captions, key, gaps), Next Up's caption counted apart.
    const QLayout* layout = m_nowPlaying->layout();
    const QMargins margins = layout->contentsMargins();
    int room = m_nowPlaying->contentsRect().width() - margins.left() - margins.right();
    int shown = 0;
    for (int i = 0; i < layout->count(); ++i) {
        QLayoutItem* item = layout->itemAt(i);
        QWidget* widget = item->widget();
        if (widget == m_nextUpCaption || widget == m_nextUpLabel || (widget && widget->isHidden()))
            continue;
        ++shown;
        if (widget != m_songLabel && widget != m_statusLabel)
            room -= item->sizeHint().width();
    }
    room = std::max(0, room - layout->spacing() * std::max(0, shown - 1));
    const auto textWidth = [](const QLabel* label) {
        return label->text().isEmpty() ? 0 : label->fontMetrics().horizontalAdvance(label->text()) + 2;
    };
    ui::NowPlayingWidths widths;
    widths.room = room;
    widths.nextCaption = m_nextUpCaption->sizeHint().width() + 2 * layout->spacing();
    widths.song = textWidth(m_songLabel);
    widths.next = textWidth(m_nextUpLabel);
    widths.status = textWidth(m_statusLabel);
    widths.nextShortest = m_nextUpLabel->fontMetrics().averageCharWidth() * 18;
    const ui::NowPlayingFit fit = ui::fitNowPlaying(widths);
    if (m_nextUpLabel->isHidden() == fit.showNext) {
        m_nextUpCaption->setVisible(fit.showNext);
        m_nextUpLabel->setVisible(fit.showNext);
    }
    // Only maximum widths are set, so the window never grows for these.
    const auto limit = [](QWidget* label, int width) {
        label->setMaximumWidth(width < 0 ? QWIDGETSIZE_MAX : width);
    };
    limit(m_songLabel, fit.songMax);
    limit(m_nextUpLabel, fit.nextMax);
    limit(m_statusLabel, fit.statusMax);
}

void MainWindow::updateControls()
{
    using State = KaraokePlayer::State;
    const State state = m_player->state();
    const bool hasSong = m_player->hasSong();

    // Now Playing is what is being played: nothing once it is stopped or has
    // finished, and never a song that is only selected.
    const bool playing = hasSong && (state == State::Playing || state == State::Paused);
    m_songLabel->setText(playing ? songTitle() : QStringLiteral("Nothing playing"));

    const QString time = formatTime(m_player->positionMs());
    const QString total = m_player->durationMs() > 0
        ? QStringLiteral(" of %1").arg(formatTime(m_player->durationMs()))
        : QString();

    QString status;
    switch (state) {
    case State::Empty:
        status = m_library ? QStringLiteral("Choose a song from the library or a playlist.")
                           : QStringLiteral("Open a song file from Settings.");
        break;
    case State::Ready:
        status = QStringLiteral("Ready. Press Play to start.");
        break;
    case State::Playing:
        status = QStringLiteral("Playing  %1%2").arg(time, total);
        break;
    case State::Paused:
        status = QStringLiteral("Paused at %1. Press Resume to carry on.").arg(time);
        break;
    case State::Stopped:
        status = m_library ? QStringLiteral("Stopped. Choose a song and press Play.")
                           : QStringLiteral("Stopped. Press Play to start from the beginning.");
        break;
    case State::Finished:
        status = m_library ? QStringLiteral("Finished. Choose a song and press Play.")
                           : QStringLiteral("Finished. Press Play to sing it again.");
        break;
    case State::Error:
        status = QStringLiteral("Sorry, this song could not be played.");
        break;
    }
    if (!m_errorText.isEmpty())
        status = m_errorText;

    m_statusLabel->setText(status);
    m_statusLabel->setStyleSheet(m_errorText.isEmpty() && state != State::Error
                                     ? QString()
                                     : theme::dangerStyle());

    m_playButton->setText(state == State::Paused ? QStringLiteral("Resume") : QStringLiteral("Play"));
    m_playButton->setToolTip(m_playButton->text());
    const ControlTarget target = controlTarget();
    m_playButton->setEnabled(state != State::Playing
                             && (playStartsSelection() ? hasPlayableSelection() : hasSong));
    m_pauseButton->setEnabled(state == State::Playing);
    // Play and Pause share one place in the player bar.
    m_pauseButton->setVisible(state == State::Playing);
    m_playButton->setVisible(state != State::Playing);
    m_stopButton->setEnabled(state == State::Playing || state == State::Paused);
    m_lyricsButton->setEnabled(songActive());
    // The library marks the version being sung (not a maintenance preview).
    if (m_library)
        m_library->setPlayingSongId(songActive() ? m_playSongId : 0);

    // Key and Tempo show the settings of the song they act on: the one being
    // sung, or the selected one before it plays (a preview's, unchangeable).
    SongSettings shown;
    if (target.kind == ControlTarget::Kind::Selected)
        shown = selectedSongSettings(target.songId);
    else if (target.kind == ControlTarget::Kind::Loaded || (m_previewing && hasSong))
        shown = SongSettings{m_player->keySemitones(), m_player->tempoPercent()};
    const int key = shown.keySemitones;
    const int tempo = shown.tempoPercent;
    m_keyValueLabel->setText(key > 0 ? QStringLiteral("+%1").arg(key) : QString::number(key));
    // Original key -> current key, only beside a song being sung whose key
    // is known (never for a maintenance preview).
    const int liveKey = m_player->keySemitones();
    const qint64 keySongId = songActive() ? m_playSongId : 0;
    if (keySongId != m_songKeyForId) {
        m_songKeyForId = keySongId;
        m_songKeyIndex = -1;
        if (keySongId > 0 && m_libraryController) {
            if (const std::optional<SongKeyInfo> info = m_libraryController->songKey(keySongId))
                m_songKeyIndex = info->shownKeyIndex();
        }
    }
    if (m_songKeyIndex >= 0) {
        const QString original = songKeyName(m_songKeyIndex);
        const QString current = transposedKeyName(m_songKeyIndex, liveKey);
        const QString shift = liveKey > 0 ? QStringLiteral("+%1").arg(liveKey) : QString::number(liveKey);
        m_songKeyLabel->setText(QStringLiteral("Key %1").arg(songKeyDisplay(m_songKeyIndex, liveKey)));
        m_songKeyLabel->setToolTip(liveKey == 0
            ? QStringLiteral("Original key: %1").arg(original)
            : QStringLiteral("Original key: %1\nCurrent key: %2 (%3)").arg(original, current, shift));
    }
    m_songKeyLabel->setVisible(keySongId > 0 && m_songKeyIndex >= 0);
    m_tempoValueLabel->setText(QStringLiteral("%1%").arg(tempo));
    // Key/Tempo belong to singing, not to a maintenance preview.
    const bool adjustable = target.kind != ControlTarget::Kind::None;
    m_keyDownButton->setEnabled(adjustable && key > kMinKey);
    m_keyUpButton->setEnabled(adjustable && key < kMaxKey);
    m_keyResetButton->setEnabled(adjustable);
    m_tempoDownButton->setEnabled(adjustable && tempo > kMinTempo);
    m_tempoUpButton->setEnabled(adjustable && tempo < kMaxTempo);
    m_tempoResetButton->setEnabled(adjustable);
    // Last: the line's texts (song, status, key) are as they now are.
    fitNowPlayingLine();
}
