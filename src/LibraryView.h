#pragma once

#include <QWidget>

#include <functional>
#include <utility>

class LibraryController;
class LibraryResultsModel;
class QComboBox;
class QLabel;
class QLineEdit;
class SongKeyPicker;
class QTreeView;
class QPushButton;
class QStackedWidget;
class QVBoxLayout;

class LibraryView : public QWidget {
    Q_OBJECT

public:
    using FolderChooser = std::function<QString(QWidget*)>;

    explicit LibraryView(LibraryController* controller, QWidget* parent = nullptr);

    void activate();
    void showMessage(const QString& message);
    void setFolderChooser(FolderChooser chooser) { m_folderChooser = std::move(chooser); }

    QLineEdit* searchBox() const { return m_searchBox; }
    QComboBox* sortBox() const { return m_sortBox; }
    QTreeView* resultsList() const { return m_results; }
    QPushButton* chooseFolderButton() const { return m_chooseFolderButton; }
    QPushButton* singButton() const { return m_singButton; }
    QPushButton* addToPlaylistButton() const { return m_addToPlaylistButton; }
    QPushButton* setKeyButton() const { return m_setKeyButton; }
    QLabel* statusLabel() const { return m_statusLabel; }
    QPushButton* rescanButton() const { return m_rescanButton; }
    QLabel* hintLabel() const { return m_hintLabel; }
    QLabel* messageLabel() const { return m_messageLabel; }
    int songResultCount() const;
    qint64 selectedSongId() const;
    void setPlaylistAvailable(bool available);
    // The search box and sort choice, as one bar. The view shows it above its
    // results until a host window takes it to place elsewhere; the view keeps
    // driving it either way.
    QWidget* takeSearchBar();
    // The pane in use shows its selection in gold; the other keeps its
    // selection, shown quietly.
    void setActive(bool active);
    bool isActive() const { return m_active; }
    // The song now being sung (0 for none), marked with a play symbol.
    void setPlayingSongId(qint64 songId);
    // Label and Plays can be hidden (Settings); Artist, Song and Disc stay.
    void setColumnVisible(int column, bool visible);
    // Whether any song key can be shown (analysis on, or keys already known):
    // the Key column stays out of the way until then.
    void setKeyColumnAvailable(bool available);
    // Each song's Key setting in semitones, for its row's Key ("C \u2192 D");
    // refreshKeys() shows a change.
    using TransposeProvider = std::function<int(qint64 songId)>;
    void setTransposeProvider(TransposeProvider provider);
    void refreshKeys();
    // Set Song Key: the original key of the selected song, chosen by hand.
    // Returns the popup (nullptr when no song is selected).
    SongKeyPicker* openSongKeyPicker();

signals:
    void singRequested(qint64 songId);
    // The library was used with the mouse (e.g. its sort or buttons).
    void interacted();
    void addRequested(qint64 songId);
    // Another song (or none) is selected.
    void selectionChanged();

public slots:
    void refreshSearch();
    void chooseFolder();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private slots:
    void updateState();
    void singSelected();

private:
    void moveSelection(int delta);
    void applyColumnWidths();
    void updateSelectionActions();
    void updateHint();
    // A failed Set Song Key says so until the next try, or another song.
    void showKeyError(qint64 songId, const QString& message);
    void clearKeyError();

    LibraryController* m_controller;
    QLabel* m_statusLabel;
    QPushButton* m_rescanButton = nullptr;  // checks every music folder again
    QStackedWidget* m_content;
    QWidget* m_setupPage;
    QWidget* m_searchPage;
    QVBoxLayout* m_searchLayout;
    QLabel* m_setupLabel;
    QPushButton* m_chooseFolderButton;
    QWidget* m_searchBar;
    QLineEdit* m_searchBox;
    QComboBox* m_sortBox;
    QLabel* m_hintLabel;
    class QFrame* m_footer = nullptr;
    bool m_hintWanted = true;  // shown with an empty search, room permitting
    QTreeView* m_results;
    LibraryResultsModel* m_resultsModel;
    QLabel* m_messageLabel;
    QString m_keyError;  // the message shown for a key that could not be saved
    qint64 m_keyErrorSongId = 0;
    QPushButton* m_singButton;
    QPushButton* m_addToPlaylistButton;
    QPushButton* m_setKeyButton;
    class QTimer* m_debounce;
    FolderChooser m_folderChooser;
    bool m_playlistAvailable = false;
    bool m_active = true;
    bool m_keyColumnWanted = true;  // the user's choice; see applyColumnWidths()
    bool m_keyColumnAvailable = false;
    TransposeProvider m_transpose;
    // The (trimmed) search text the results show, so typing only spaces
    // does not search again and lose the list's place.
    QString m_shownQuery;
};
