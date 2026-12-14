#pragma once

#include "maker/KaraokeProject.h"
#include "maker/LyricsAlignment.h"
#include "maker/MakerEngine.h"

#include <QDialog>

#include <atomic>
#include <memory>
#include <QHash>
#include <QMessageBox>
#include <QPointer>

#include <functional>
#include <optional>

class QButtonGroup;
class QCheckBox;
class QComboBox;
class QLabel;
class QThread;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QRadioButton;
class QStackedWidget;
class QTableWidget;
class QTimer;
class RefineTimingDialog;
class SongEditor;
class SongSharing;
namespace maker {
class PartListener;
class VoiceTimer;
}

// The Karaoke Song Maker (see docs/design/v0.2.0-karaoke-maker.md): make a
// karaoke song from a music file on this computer, check and correct its
// words and timing, play it, keep it in "My Karaoke Songs" and export
// finished songs for Frankie's laptop as ordinary MP3 + CD+G pairs.
// Shown only where the Song Maker engine is installed.
class SongMakerDialog : public QDialog {
    Q_OBJECT

public:
    // Play It plays the song in the main window; the Song Maker's own
    // buttons pause, resume and stop that playing.
    enum class PlayItState { NotPlaying, Playing, Paused };
    enum class PlayItAction { Pause, Resume, Stop };

    struct Context {
        QString dataFolder;  // the program's data folder
        // Plays an MP3 + CD+G pair in the main window (as a singer sees it).
        std::function<bool(const QString& mp3Path)> preview;
        // Stops the main window playing this file, if it is, so that it can
        // be replaced or removed (on Windows an open file cannot be).
        std::function<void(const QString& mp3Path)> releasePreview;
        // What the main window is doing with this file: NotPlaying when it
        // has something else (or nothing) loaded, or has stopped or finished.
        std::function<PlayItState(const QString& mp3Path)> previewState;
        // Pauses, resumes or stops the main window, only while it has this
        // file (anything else it plays is left alone).
        std::function<void(const QString& mp3Path, PlayItAction action)> controlPreview;
        // Asks a question (tests answer without a window); default: a message box.
        std::function<QMessageBox::StandardButton(const QString& text, QMessageBox::StandardButtons buttons)> ask;
        // Shows what Refine Timing Automatically would change; true to use
        // the ticked changes (tests tick and answer without a window);
        // default: the dialog, shown until it is closed.
        std::function<bool(RefineTimingDialog& dialog)> reviewRefinement;
        // Edit Song Details: asks for the title, artist and original key
        // (given: the song's now; key -1 not set); true to use them.
        // Default: a small window with all three.
        std::function<bool(QString* title, QString* artist, int* originalKey)> askDetails;
        // Song Sharing (see SongSharing.h): Finish & Push and Push to
        // Frankie's Laptop send saved songs with it. None: no pushing.
        SongSharing* sharing = nullptr;
    };

    explicit SongMakerDialog(Context context, QWidget* parent = nullptr);
    ~SongMakerDialog() override;

    QString songsFolder() const;
    QString workFolder() const;

    // For tests: the pages and their controls.
    enum class Page { Songs, New, Working, Review };
    Page page() const;
    QListWidget* songList() const { return m_songs; }
    QTableWidget* lineTable() const { return m_lines; }
    QLabel* statusLabel() const { return m_status; }
    QPushButton* newSongButton() const { return m_newSong; }
    QPushButton* startButton() const { return m_start; }
    QPushButton* cancelButton() const { return m_cancel; }
    // Finish (saves the song) and Finish & Push (saves it, then sends it).
    QPushButton* saveButton() const { return m_save; }
    QPushButton* finishAndPushButton() const { return m_finishPush; }
    // Songs page: sends the selected saved song, and what was last sent.
    QPushButton* pushButton() const { return m_push; }
    QLabel* pushStatusLabel() const { return m_pushStatus; }
    bool pushing() const { return m_pushing; }
    // Sends a saved song (its project file) with Song Sharing.
    void pushSong(const QString& projectPath);
    QPushButton* previewButton() const { return m_previewButton; }
    QPushButton* earlierButton() const { return m_earlier; }
    QPushButton* deleteButton() const { return m_delete; }
    QPushButton* backButton() const { return m_reviewBack; }
    QPushButton* laterButton() const { return m_later; }
    QPushButton* goToCheckButton() const { return m_goToCheck; }
    QPushButton* pausePreviewButton() const { return m_pausePreview; }
    QPushButton* stopPreviewButton() const { return m_stopPreview; }
    // The FKS opening for this song (on unless turned off).
    QCheckBox* openingChoice() const { return m_opening; }
    // The MP3 with the opening is being made before saving.
    bool makingOpening() const { return m_openingThread != nullptr; }
    QString openingMp3ForTesting() const { return m_openingMp3; }
    bool isRemakingMusic() const { return m_remakeJob != nullptr; }
    // The main window's playing changed (it started, paused, stopped,
    // finished, or moved to another song): the Play It buttons follow.
    void playbackChanged();
    QLabel* reviewHintLabel() const { return m_reviewHint; }
    // Timing words by listening (Again > Time the Words of ...).
    // ... and refining the timing (Again > Refine Timing Automatically).
    bool timingWords() const { return m_wordTimer != nullptr || m_refiner != nullptr; }
    bool refiningTiming() const { return m_refiner != nullptr; }
    QLineEdit* titleEdit() const { return m_title; }
    QLineEdit* artistEdit() const { return m_artist; }
    QPlainTextEdit* lyricsEdit() const { return m_lyricsText; }
    QRadioButton* listenChoice() const { return m_listen; }
    QPushButton* advancedButton() const { return m_advancedButton; }
    // How a new song's voice is removed (its items' data: the engine's names).
    QComboBox* newMusicMethod() const { return m_newMethod; }
    QPushButton* wordsFileButton() const { return m_wordsFile; }
    // Reads the words from a text file into the words box (false, with the
    // reason shown, if it cannot be read).
    bool loadWordsFile(const QString& path);
    SongEditor* editor() const { return m_editor; }
    // Where unsaved changes to a saved song are kept until it is saved (a
    // copy of its project, written a moment after each change).
    QString autosavePath(const QString& projectPath) const;
    // For tests: write the pending autosave now.
    void autosaveNow();
    maker::MakeJob* job() const { return m_job; }
    const maker::KaraokeProject& project() const { return m_project; }
    // Instead of the file chooser (tests and drag-and-drop).
    void setMusicFile(const QString& path);
    // Opens a saved song (its project file) or an unfinished one (its draft)
    // for editing.
    bool editSong(const QString& projectPath);
    // Exports the given saved songs (project files) into a folder; returns a
    // summary in plain words. Songs exported there before and changed since
    // replace their earlier export only if the user says so (asked once);
    // the earlier files are kept first, in the program's data folder.
    QString exportTo(const QStringList& projectPaths, const QString& folder);
    // Where Export for Frankie's Laptop puts songs: the folder last chosen
    // with Change Folder, else defaultExportFolder().
    QString exportFolder() const;
    // Remembered for next time (in the program's data folder); false if the
    // folder is refused (inside the program's own data) or not remembered.
    bool setExportFolder(const QString& folder);
    // "Frankies Karaoke Songs" in this computer's Music folder.
    static QString defaultExportFolder();
    // Exports the selected songs to exportFolder(), as the button does;
    // returns the summary shown.
    QString exportSelectedSongs();
    QLabel* exportFolderLabel() const { return m_exportFolderLabel; }
    QPushButton* exportButton() const { return m_export; }
    QPushButton* detailsButton() const { return m_details; }
    QPushButton* playButton() const { return m_play; }
    // Edit Song Details: gives a saved song another title, artist or
    // original key (its folder, files, tags and lyrics follow; nothing is
    // made again). originalKey: 0-23, -1 not set, none to keep the song's.
    // Shows and returns whether it was done.
    bool editSongDetails(const QString& projectPath, const QString& title, const QString& artist,
                         std::optional<int> originalKey = std::nullopt);
    // Make a New Song: the original key chosen (data: 0-23, -1 not set).
    QComboBox* newKeyBox() const { return m_newKey; }
    void refreshSongs();
    // Before the program closes: true if the window may go (a song being
    // made is stopped after asking; unsaved changes are saved or dropped as
    // the user says); false if the user chose to stay.
    bool requestClose();

protected:
    void closeEvent(QCloseEvent* event) override;
    void reject() override;

private:
    QWidget* buildSongsPage();
    QWidget* buildNewPage();
    QWidget* buildWorkingPage();
    QWidget* buildReviewPage();
    void showPage(Page page);
    void startMaking();
    void onJobChanged();
    void onJobFinished();
    void showReview();
    void fillLines();
    void onLineEdited(int row, int column);
    void shiftSelected(qint64 deltaMs);
    void previewCurrent();
    void saveCurrent();
    void exportSelected();
    void playSelected();
    void editSelected();
    void editSelectedDetails();
    bool askDetails(QString* title, QString* artist, int* originalKey);
    void discardWork();
    void setStatus(const QString& text, bool problem = false);
    QStringList selectedProjects() const;
    bool anyUnfinishedSelected() const;
    void deleteSelected();
    void changed();         // the lyrics or times were changed
    void savedSongChanged();
    bool checkpoint();      // an unfinished song's draft is kept on disk
    // Leaving the review: false if the user chose to stay.
    bool leaveReview();
    QMessageBox::StandardButton ask(const QString& text, QMessageBox::StandardButtons buttons);
    QString draftPath() const;
    void openEditor();
    QString remakeRoot() const;
    QString remakeFolder(const QString& method) const;
    QString instrumentalFor(const QString& method) const;
    QString currentInstrumental() const;
    // instrumentalFor, with kept music checked in full again.
    QString keptNow(const QString& method) const;
    void remakeMusic(const QString& method);
    void useMethod(const QString& method, const maker::SoundLevel& level);
    void stopRemaking();
    void releasePreview();
    PlayItState previewState() const;
    void controlPreview(PlayItAction action);
    bool stillFindingTheBeat(const QString& wanted);
    bool stillTimingWords(const QString& wanted);
    void timeWords(const QList<int>& lines);
    void onWordsTimed();
    void stopTimingWords();
    void refineTiming(const QList<int>& chosenLines);
    void onTimingRefined();
    void updateTimingSummary();
    void goToLineToCheck();
    void removeAutosave();

    Context m_context;
    QStackedWidget* m_pages = nullptr;
    // Songs
    QListWidget* m_songs = nullptr;
    QPushButton* m_newSong = nullptr;
    QPushButton* m_play = nullptr;
    QPushButton* m_edit = nullptr;
    QPushButton* m_details = nullptr;
    QPushButton* m_export = nullptr;
    QLabel* m_exportFolderLabel = nullptr;
    QPushButton* m_changeExportFolder = nullptr;
    QPushButton* m_showExportFolder = nullptr;
    void showExportFolder();
    void changeExportFolder();
    void updateExportFolderLabel();
    // An unfinished song whose words heard could not be read when it was
    // made: offers to time it again with them (what was set by hand kept).
    void offerWordsHeardLater();
    // The folder is the program's data folder or inside it (links followed).
    bool isInsideProgramData(const QString& folder) const;
    // The answer to a question with only OK (tests answer without a window).
    void tell(const QString& text);
    QPushButton* m_delete = nullptr;
    QLabel* m_engineHint = nullptr;
    // New
    QLabel* m_fileLabel = nullptr;
    QLineEdit* m_title = nullptr;
    QLineEdit* m_artist = nullptr;
    QRadioButton* m_typed = nullptr;
    QRadioButton* m_listen = nullptr;
    QPushButton* m_wordsFile = nullptr;
    QWidget* m_advanced = nullptr;       // the choice to let the computer write the words
    QPushButton* m_advancedButton = nullptr;
    QComboBox* m_newMethod = nullptr;
    QComboBox* m_newKey = nullptr;
    QString m_suppliedWords;             // the words given, as they were when making started
    bool m_computerWrites = false;       // ... or the computer writes them (advanced)
    QPlainTextEdit* m_lyricsText = nullptr;
    QPushButton* m_start = nullptr;
    // Working
    QLabel* m_stage = nullptr;
    QProgressBar* m_progress = nullptr;
    QLabel* m_timeLeft = nullptr;
    QPushButton* m_cancel = nullptr;
    // Review
    SongEditor* m_editor = nullptr;
    QTableWidget* m_lines = nullptr;  // the editor's
    QTimer* m_autosave = nullptr;
    QLabel* m_reviewHint = nullptr;
    QString m_hintNote;                   // said once, before where the timing stands
    QPushButton* m_goToCheck = nullptr;  // to the first line without a time, or to check
    QPushButton* m_earlier = nullptr;
    QPushButton* m_later = nullptr;
    QPushButton* m_previewButton = nullptr;
    QPushButton* m_pausePreview = nullptr;
    QPushButton* m_stopPreview = nullptr;
    QPushButton* m_save = nullptr;
    QPushButton* m_finishPush = nullptr;
    QPushButton* m_push = nullptr;
    QLabel* m_pushStatus = nullptr;
    bool m_pushAfterSave = false;
    bool m_pushing = false;
    void refreshPushControls();
    bool sendingSong() const;
    void pushAfterSaving(const QString& projectPath);
    QCheckBox* m_opening = nullptr;
    QPushButton* m_reviewBack = nullptr;
    QLabel* m_status = nullptr;

    QString m_musicFile;
    QPointer<maker::MakeJob> m_job;
    QString m_jobFolder;
    // The music without the voice: as the song has it, and made again the
    // other way (stage F). Methods: "" (the original minus the voice) or
    // "stems" (the model's own).
    QString m_baseMethod;
    QString m_baseInstrumental;
    maker::SoundLevel m_baseLevel;
    // The music kept from other sessions, by way, as found (checked) while
    // the song is open; empty when none is kept.
    mutable QHash<QString, QString> m_keptChecked;
    QString m_voicePath;
    QPointer<maker::PartListener> m_wordTimer;      // listening to time chosen lines' words
    maker::WordTimingPlan m_wordTimingPlan;
    QList<maker::LyricLine> m_wordTimingBefore;     // the lines as they were when asked
    QString m_wordTimingFolder;
    QPointer<maker::VoiceTimer> m_refiner;          // timing the whole song to the singing again
    QList<int> m_refineChosen;                      // the lines chosen when asked
    QStringList m_refineWords;                      // the words as they were when asked
    QString m_refineFolder;
    QPointer<maker::MakeJob> m_remakeJob;
    QString m_remakingFolder;  // where m_remakeJob writes
    QString m_previewMp3;      // last given to the main window to play (Play It)
    // The music with the FKS opening, made in the background before saving or
    // playing it (which starts again when it is ready).
    enum class OpeningThen { Save, Play };
    QThread* m_openingThread = nullptr;
    std::shared_ptr<std::atomic_bool> m_openingStop;
    QString m_openingMp3;          // made, for the music whose SHA-256 is m_openingFrom
    QByteArray m_openingFrom;
    OpeningThen m_openingThen = OpeningThen::Save;
    void makeOpening(const QString& music, const QByteArray& madeFrom, OpeningThen then = OpeningThen::Save);
    // The MP3 with today's FKS opening for `music`, when there is one ready
    // (made here, or the saved song's own); empty when it must be made.
    QString openingReadyFor(const QString& music, const QByteArray& madeFrom) const;
    void stopMakingOpening();
    void syncOpeningChoice();
    maker::KaraokeProject m_project;
    QString m_projectPath;  // the saved song being edited (empty for a new one)
    bool m_filling = false;
    bool m_dirty = false;            // unsaved changes to a saved song
    bool m_recovered = false;        // its unsaved changes were brought back after a crash
    bool m_closeAfterCancel = false;
    bool m_asking = false;           // a question is open (no second one)
};
