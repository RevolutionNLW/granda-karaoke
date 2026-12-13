#pragma once

#include "maker/KaraokeProject.h"
#include "maker/LyricsAlignment.h"
#include "maker/ReviewFlags.h"
#include "maker/VoiceTiming.h"

#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QPointer>
#include <QSet>
#include <QWidget>

#include <atomic>
#include <functional>
#include <memory>
#include <optional>

class QAction;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QPushButton;
class QSpinBox;
class QSplitter;
class QTabWidget;
class QTableWidget;
class QThread;
class QUndoStack;
class SongPreview;
class SongTimeline;
namespace maker {
class PreviewAudio;
struct Waveform;
}

// The Song Maker's editor (see docs/design/v0.2.0-modern-karaoke.md, stage
// D): the song's own player, its timeline (music outline, beats, sections,
// lines, words, count-in dots), a preview of the lyrics as Frankie will see
// them (modern or CD+G), the beat (tempo, time signature, Tap Tempo, Tap
// Along, Beat Here, Bar Starts Here, Find the Beat Again), the count-in
// before the chosen line and the line tools (start here, split, join, copy,
// new, delete, instrumental) and what to check (stage E: the next thing to
// check, "It Is Right", time the words again). Every change is undoable and
// only changes the
// project: the music is never separated again. The lines' table is the
// dialog's (it fills it); the editor keeps the chosen line in step with it.
class SongEditor : public QWidget {
    Q_OBJECT

public:
    explicit SongEditor(QWidget* parent = nullptr);
    ~SongEditor() override;

    // Opens a project for editing (not owned: it must stay until close()).
    // instrumentalMp3: the music the song is made with (its audio comes
    // kMp3LyricsOffsetMs later than song time); originalPath: the original
    // recording (may be gone); voiceMp3: the voice alone (may be missing; it
    // comes as late as the instrumental).
    void open(maker::KaraokeProject* project, const QString& instrumentalMp3, const QString& originalPath,
              const QString& voiceMp3 = {});
    // The music without the voice was made again (or put back): listened to
    // from now on.
    void setInstrumental(const QString& instrumentalMp3);
    QString instrumental() const { return m_instrumental; }
    // Stops the music and forgets the project (and what can be undone).
    void close();
    // Lets go of every recording file (Windows cannot replace or remove a
    // file that is open): the music stops, and waveforms and beats being
    // found are stopped and waited for. reloadRecording() opens the
    // recording again (after a save that failed).
    void releaseRecordings();
    void reloadRecording() { loadRecording(); }
    bool isOpen() const { return m_project != nullptr; }
    // All the words as plain text on the clipboard (as the lines show them).
    void copyWordsAsText();

    // Changes the project undoably; the automatic count-ins and sections are
    // made again after it. False (nothing recorded) if the change says it
    // could not be made or changed nothing. Edits with the same mergeId one
    // after another are undone together.
    using Change = std::function<bool(maker::KaraokeProject&)>;
    // Whether the music made a way ("ensemble", "roformer", "difference", "stems") is
    // ready to listen to at once (shown in Make the Music Again).
    void setMusicReady(std::function<bool(const QString& method)> ready) { m_musicReady = std::move(ready); }
    QMenu* remakeMenuForTesting() const { return m_remakeMenu; }
    // Every way in Make the Music Again (More Methods' too).
    QList<QAction*> remakeActionsForTesting() const { return m_methodActions; }
    // "Vocal removal: ..." (the way the music in use was made).
    QString musicMethodTextForTesting() const;
    bool edit(const QString& what, const Change& change, int mergeId = -1);
    // The project was replaced from outside (shown again; undo history kept).
    void refresh();

    int currentLine() const { return m_line; }
    void setCurrentLine(int line);
    qint64 position() const;
    void seek(qint64 songMs);
    void setLoop(qint64 fromMs, qint64 toMs);
    void clearLoop();

    // Tap Tempo and Tap Along, at a song time (the keys T and A tap at the
    // music's position; tests tap directly). wallMs: when it was tapped.
    void tapTempo(qint64 songMs, qint64 wallMs);
    void tapAlong(qint64 songMs, qint64 wallMs);
    void beatHere(qint64 songMs);
    void barStartsHere(qint64 songMs);
    void setTempo(double bpm);
    void setMeter(const maker::Meter& meter);
    void findTheBeatAgain();

    // What to check (worked out again after every change).
    const QList<maker::ReviewFlag>& flags() const { return m_flags; }
    int currentFlag() const { return m_flag; }  // index into flags(), or -1
    // N: goes to the next thing to check after the chosen one (round again
    // after the last): chooses its line, moves the music there and says what
    // to check.
    void nextFlag();
    // "It Is Right": the chosen thing to check is not flagged again.
    bool looksRight();
    // The lines not changed or checked by hand timed again from what was
    // heard (the music is not listened to again). False if nothing changed.
    bool timeWordsAgain();
    // Again > Time the Words of the Chosen Lines / of the Lines Placed by
    // Hand: each line's words timed to the singing from where the line
    // starts (which stays exactly there, as does every other line). The
    // editor asks for the lines to be listened to (timeWordsRequested); the
    // window listens and gives back what was heard (applyWordTiming, one
    // undoable change). Chosen: the rows chosen in the lines' table, or the
    // current line.
    QList<int> chosenLines() const;
    bool timeWordsOfChosenLines();
    bool timeWordsOfPlacedLines();
    bool applyWordTiming(const maker::WordTimingPlan& plan, const QList<QList<maker::HeardWord>>& heardByPart,
                         maker::WordTimingReport* report = nullptr);
    // Again > Refine Timing Automatically: the window times the whole song's
    // words to the singing again (refineTimingRequested, with the chosen
    // lines), shows what would change, and gives back the lines to change
    // (applyRefinedTiming, one undoable change; lines that would run into a
    // line kept as it is keep their timing: *givenWay counts them).
    bool refineTiming();
    bool applyRefinedTiming(const QList<maker::RefinedLine>& proposal, int* changed = nullptr, int* givenWay = nullptr);
    // While the window listens: no second request.
    void setTimingWords(bool busy);
    bool timingWords() const { return m_timingWords; }
    // Names the part of the song that begins with a line ("Chorus").
    bool nameSection(int line, const QString& label);
    // Marks the lines to check in the lines' table (after it is filled).
    void markLines();

    // Its least size: it takes whatever room the window gives it (a page
    // that scrolls would otherwise be made as tall as everything would like).
    QSize sizeHint() const override;

    QTableWidget* lineTable() const { return m_table; }
    SongTimeline* timeline() const { return m_timeline; }
    SongPreview* preview() const { return m_preview; }
    maker::PreviewAudio* audio() const { return m_audio; }
    QUndoStack* undoStack() const { return m_undo; }
    QPushButton* playButton() const { return m_play; }
    QComboBox* recordingChoice() const { return m_recording; }
    QComboBox* lyricsStyleChoice() const { return m_style; }
    QCheckBox* countInChoice() const { return m_countIn; }
    QSpinBox* countInDots() const { return m_dots; }
    QDoubleSpinBox* tempoBox() const { return m_bpm; }
    QComboBox* meterChoice() const { return m_meter; }
    QLabel* beatLabel() const { return m_beatNote; }
    QTabWidget* sideTabs() const { return m_side; }
    bool findingTheBeat() const { return m_finding; }
    QLabel* checkLabel() const { return m_checkLabel; }
    QPushButton* nextCheckButton() const { return m_nextCheck; }
    QPushButton* looksRightButton() const { return m_looksRight; }
    QPushButton* againButton() const { return m_again; }

signals:
    void edited();              // the project changed (an edit, undo or redo)
    void lineChosen(int line);  // chosen here (timeline, a new or split line)
    void message(const QString& text, bool problem);
    // The words of these (timed) lines are to be timed to the singing.
    void timeWordsRequested(const QList<int>& lines);
    // The whole song's timing is to be refined (chosenLines: offered as
    // "only these").
    void refineTimingRequested(const QList<int>& chosenLines);
    // "Make the Music Again" a given way (an engine name: see
    // maker/MusicMethods.h): the window makes it (from the original) and gives it back
    // with setInstrumental().
    void remakeMusicRequested(const QString& method);

private:
    friend class SnapshotCommand;
    void restore(const maker::KaraokeProject& snapshot);
    void showProject();
    void showBeat();
    void showCountIn();
    void showFlags();
    void chooseFlag(int index);
    void updateButtons();
    void onPosition(qint64 songMs);
    void loadRecording();
    void loadWaveform();
    void runInBackground(std::function<void()> work);
    int countInForLine(int line) const;
    // A tool on the chosen line: returns the line to choose next, or nothing
    // if it could not be done.
    using LineTool = std::function<std::optional<int>(maker::KaraokeProject&, int line)>;
    void lineTool(const QString& what, const LineTool& tool);
    void showMenu(const QPoint& globalPos, qint64 ms, int line, int countIn);
    void loopLine();
    void nudge(qint64 deltaMs);

    maker::KaraokeProject* m_project = nullptr;
    QString m_instrumental;
    QString m_original;
    QString m_voice;
    int m_line = -1;
    bool m_selecting = false;

    maker::PreviewAudio* m_audio = nullptr;
    SongTimeline* m_timeline = nullptr;
    SongPreview* m_preview = nullptr;
    QTableWidget* m_table = nullptr;
    QSplitter* m_splitter = nullptr;
    QTabWidget* m_side = nullptr;
    QUndoStack* m_undo = nullptr;

    QPushButton* m_play = nullptr;
    QLabel* m_time = nullptr;
    QPushButton* m_loopLine = nullptr;
    QPushButton* m_undoButton = nullptr;
    QPushButton* m_redoButton = nullptr;
    QComboBox* m_recording = nullptr;
    QComboBox* m_style = nullptr;

    QDoubleSpinBox* m_bpm = nullptr;
    QComboBox* m_meter = nullptr;
    QLabel* m_beatNote = nullptr;
    QPushButton* m_tapTempo = nullptr;
    QPushButton* m_tapAlong = nullptr;
    QPushButton* m_beatHere = nullptr;
    QPushButton* m_barHere = nullptr;
    QPushButton* m_findBeat = nullptr;

    QCheckBox* m_countIn = nullptr;
    QSpinBox* m_dots = nullptr;
    QPushButton* m_countInAuto = nullptr;

    QPushButton* m_startHere = nullptr;
    QPushButton* m_split = nullptr;
    QPushButton* m_join = nullptr;
    QPushButton* m_copy = nullptr;
    QPushButton* m_newLine = nullptr;
    QPushButton* m_deleteLine = nullptr;
    QPushButton* m_instrumentalSection = nullptr;
    QLabel* m_checkLabel = nullptr;
    QPushButton* m_nextCheck = nullptr;
    QPushButton* m_looksRight = nullptr;
    QPushButton* m_again = nullptr;
    QList<maker::ReviewFlag> m_flags;
    int m_flag = -1;
    QHash<QString, std::shared_ptr<const maker::Waveform>> m_waveforms;  // by recording
    QSet<QString> m_waveLoading;  // recordings whose outline is being made

    QList<qint64> m_taps;
    qint64 m_lastTapWall = -1;
    bool m_tapAlongMode = false;
    int m_tapSession = 0;
    QElapsedTimer m_wall;

    bool m_finding = false;
    bool m_timingWords = false;
    QAction* m_timeChosen = nullptr;
    QAction* m_timePlaced = nullptr;
    QAction* m_refine = nullptr;
    std::shared_ptr<std::atomic_bool> m_stop;
    QList<QPointer<QThread>> m_threads;
    std::function<bool(const QString&)> m_musicReady;
    QMenu* m_remakeMenu = nullptr;
    QMenu* m_moreMethods = nullptr;
    QList<QAction*> m_methodActions;
    QLabel* m_musicMethod = nullptr;
};
