#pragma once

#include "playlist/PlaylistTypes.h"

#include <QWidget>

#include <functional>
#include <optional>

class LibraryController;
class PlaylistPlayback;
class PlaylistStore;
class QComboBox;
class QHBoxLayout;
class QLabel;
class QListWidget;
class QMimeData;
class QPushButton;
class QTabBar;

class PlaylistView : public QWidget {
    Q_OBJECT

public:
    using NamePrompt = std::function<std::optional<QString>(
        QWidget*, const QString& title, const QString& currentName)>;
    using DeleteConfirmation = std::function<bool(QWidget*, const QString& name)>;
    using RemoveConfirmation = std::function<bool(
        QWidget*, const QString& songText, const QString& playlistName)>;

    explicit PlaylistView(PlaylistStore* store, LibraryController* libraryController,
                          PlaylistPlayback* playback, QWidget* parent = nullptr);

    void activate();
    void showMessage(const QString& message);
    qint64 displayedPlaylistId() const;
    qint64 selectedItemId() const;
    // The catalogue song of the selected row (0 for none, or a song that is
    // not in the library now).
    qint64 selectedSongId() const;
    void setNamePrompt(NamePrompt prompt) { m_namePrompt = std::move(prompt); }
    void setDeleteConfirmation(DeleteConfirmation confirm)
    {
        m_deleteConfirmation = std::move(confirm);
    }
    void setRemoveConfirmation(RemoveConfirmation confirm)
    {
        m_removeConfirmation = std::move(confirm);
    }

    QComboBox* playlistChooser() const { return m_chooser; }
    QListWidget* itemList() const { return m_items; }
    QLabel* messageLabel() const { return m_message; }
    QPushButton* newButton() const { return m_newButton; }
    QPushButton* renameButton() const { return m_renameButton; }
    QPushButton* deleteButton() const { return m_deleteButton; }
    QPushButton* playButton() const { return m_playButton; }
    QPushButton* moveUpButton() const { return m_moveUpButton; }
    QPushButton* moveDownButton() const { return m_moveDownButton; }
    QPushButton* removeButton() const { return m_removeButton; }
    QPushButton* autoplayButton() const { return m_autoplayButton; }
    // "ON" or "OFF" beside the switch, in words as well as colour (clicking
    // it flips the switch too).
    QLabel* autoplayStateLabel() const { return m_autoplayState; }
    // Autoplay is shown with the player controls; the view keeps it in step
    // with the playlist store. The state label goes with it.
    QPushButton* takeAutoplayButton();
    QTabBar* playlistTabs() const { return m_tabs; }
    // Asking before a song is removed can be turned off (Settings); deleting
    // a whole playlist always asks.
    void setConfirmRemove(bool confirm) { m_confirmRemove = confirm; }
    // Shows the next (1) or previous (-1) playlist, if there is one.
    void showAdjacentPlaylist(int step);
    // The pane in use shows its selection in gold; the other keeps its
    // selection, shown quietly.
    void setActive(bool active);
    bool isActive() const { return m_active; }
    // The Key column, shown like the library's (when the setting is on and
    // there are keys to show). Display only: rows behave as before.
    void setKeyColumnShown(bool shown);
    bool keyColumnShown() const { return m_showKeys; }
    // The key shown in a row ("" for none), for tests.
    QString rowKeyText(int row) const;
    // Each song's Key setting in semitones, for its row's Key ("C \u2192 D");
    // refreshKeys() shows a change.
    using TransposeProvider = std::function<int(qint64 songId)>;
    void setTransposeProvider(TransposeProvider provider);
    void refreshKeys();

public slots:
    void refresh();
    void addSong(qint64 songId);
    // Asks for the selected row to be played (playRequested).
    void playSelected();

signals:
    void playRequested(PlaylistEntry entry, bool autoplay);
    void displayedPlaylistChanged(bool available);
    void backRequested();
    // The playlist pane was used with the mouse (tabs, buttons, a drop).
    void interacted();
    // Another row (or none) is selected.
    void selectionChanged();
    // The playlists, their songs or Autoplay changed: the song Autoplay
    // plays next may have changed too.
    void contentsChanged();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void refreshPlaylists(qint64 preferredId = 0);
    void refreshItems(qint64 selectItemId = 0, bool ensureVisible = false);
    void updateButtons();
    void updatePlaybackMarkers();
    // Scrolls the playlist so the song being played can be seen, once each
    // time another playlist song starts (never the selection, and never
    // again while it plays: a playlist scrolled elsewhere stays there).
    void revealPlayingRow();
    void showAutoplayState(bool on);
    void createPlaylist();
    void renamePlaylist();
    void deletePlaylist();
    void moveSelected(int delta);
    void removeSelected();
    bool canAcceptDrop(const QMimeData* mimeData) const;
    QString displayText(const PlaylistEntry& entry) const;
    std::optional<QString> askForName(const QString& title,
                                      const QString& currentName = {});
    void setMessageText(const QString& text);
    void showStoreError(const QString& fallback, const QString& detail = {});

    PlaylistStore* m_store;
    LibraryController* m_libraryController;
    PlaylistPlayback* m_playback;
    QComboBox* m_chooser;
    QTabBar* m_tabs;
    QLabel* m_countLabel;
    QWidget* m_columnHeader;
    bool m_active = false;
    bool m_confirmRemove = true;
    bool m_showKeys = false;
    TransposeProvider m_transpose;
    QLabel* m_message;
    QListWidget* m_items;
    QPushButton* m_newButton;
    QPushButton* m_renameButton;
    QPushButton* m_deleteButton;
    QPushButton* m_playButton;
    QPushButton* m_moveUpButton;
    QPushButton* m_moveDownButton;
    QPushButton* m_removeButton;
    QPushButton* m_autoplayButton;
    QLabel* m_autoplayState;
    QHBoxLayout* m_autoplayRow;
    qint64 m_revealedItemId = 0;
    NamePrompt m_namePrompt;
    DeleteConfirmation m_deleteConfirmation;
    RemoveConfirmation m_removeConfirmation;
};
