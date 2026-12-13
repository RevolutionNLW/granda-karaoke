#include "SongEditor.h"

#include "maker/MusicMethods.h"

#include "SongPreview.h"
#include "SongTimeline.h"
#include "maker/AudioConvert.h"
#include "maker/BeatTracker.h"
#include "maker/LyricsEditing.h"
#include "maker/PlaybackLyrics.h"
#include "maker/PreviewAudio.h"
#include "maker/Waveform.h"
#include "ui/Theme.h"

#include <QApplication>
#include <QClipboard>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFileInfo>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QScrollArea>
#include <QShortcut>
#include <QSpinBox>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QUndoStack>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

using namespace maker;

namespace {

QPushButton* button(const QString& text, QWidget* parent, const QString& tip = {})
{
    auto* b = new QPushButton(text, parent);
    b->setAutoDefault(false);
    if (!tip.isEmpty())
        b->setToolTip(tip);
    return b;
}

QString clockText(qint64 ms)
{
    ms = std::max<qint64>(0, ms);
    return QStringLiteral("%1:%2.%3")
        .arg(ms / 60000)
        .arg((ms / 1000) % 60, 2, 10, QLatin1Char('0'))
        .arg((ms / 100) % 10);
}

// The count-in that belongs to a line starting at startMs: the nearest
// within a beat (at least 0.6 s).
int countInNear(const KaraokeProject& p, qint64 startMs)
{
    const double bpm = p.timing.hasGrid() ? p.timing.bpmAt(startMs) : 0;
    const qint64 near = std::max<qint64>(600, bpm > 0 ? std::llround(60000.0 / bpm) : 0);
    int best = -1;
    for (int i = 0; i < p.countIns.size(); ++i) {
        const qint64 d = std::llabs(p.countIns[i].entranceMs - startMs);
        if (d <= near && (best < 0 || d < std::llabs(p.countIns[best].entranceMs - startMs)))
            best = i;
    }
    return best;
}

// The line a count-in leads into: the timed line starting nearest its
// entrance, within a beat (at least 0.6 s, as countInNear). -1: none.
int ownerLine(const KaraokeProject& p, qint64 entranceMs)
{
    const double bpm = p.timing.hasGrid() ? p.timing.bpmAt(entranceMs) : 0;
    const qint64 near = std::max<qint64>(600, bpm > 0 ? std::llround(60000.0 / bpm) : 0);
    int best = -1;
    for (int i = 0; i < p.lyrics.lines.size(); ++i) {
        const qint64 start = p.lyrics.lines[i].startMs;
        if (start < 0)
            continue;
        const qint64 d = std::llabs(start - entranceMs);
        if (d <= near && (best < 0 || d < std::llabs(p.lyrics.lines[best].startMs - entranceMs)))
            best = i;
    }
    return best;
}

// Count-ins set by hand stay with their own line (the one they lead into,
// as it was before the change) when it moves, and go with it when it is
// deleted, merged into the line before or untimed: none is left leading
// into nothing, or handed to a neighbour.
void countInsFollowLines(const KaraokeProject& before, KaraokeProject& after)
{
    // Count-ins added or removed by the change itself are as it left them.
    if (before.countIns.size() != after.countIns.size())
        return;
    const auto& was = before.lyrics.lines;
    const auto& now = after.lyrics.lines;
    const bool sameLines = was.size() == now.size();
    QList<bool> gone(after.countIns.size(), false);
    for (int c = 0; c < after.countIns.size(); ++c) {
        CountIn& count = after.countIns[c];
        // Moved by hand in this same change: where it was put.
        if (!count.manual || count.entranceMs != before.countIns[c].entranceMs)
            continue;
        const int owner = ownerLine(before, count.entranceMs);
        if (owner < 0)
            continue;
        const qint64 start = was[owner].startMs;
        if (sameLines) {
            if (now[owner].startMs < 0)
                gone[c] = true;
            else
                count.entranceMs += now[owner].startMs - start;
        } else {
            // A line added, split, deleted or merged: every other line keeps
            // its start, so the owner is still there only if its start is.
            gone[c] = std::none_of(now.cbegin(), now.cend(), [start](const LyricLine& l) { return l.startMs == start; });
        }
    }
    for (int c = int(gone.size()) - 1; c >= 0; --c) {
        if (gone[c])
            after.countIns.removeAt(c);
    }
}

constexpr int kMergeNudge = 1000;
constexpr int kMergeDots = 2000;
constexpr int kMergeTapTempo = 3000;
constexpr int kMergeTapAlong = 4000;
constexpr qint64 kTapPauseMs = 2500;

} // namespace

// One change to the project, undone and redone by putting back the whole
// project as it was (a few kilobytes).
class SnapshotCommand : public QUndoCommand {
public:
    SnapshotCommand(SongEditor* editor, KaraokeProject before, KaraokeProject after, const QString& text, int id)
        : QUndoCommand(text)
        , m_editor(editor)
        , m_before(std::move(before))
        , m_after(std::move(after))
        , m_id(id)
    {
    }
    void undo() override { m_editor->restore(m_before); }
    void redo() override
    {
        if (m_first) {
            m_first = false;  // already done
            return;
        }
        m_editor->restore(m_after);
    }
    int id() const override { return m_id; }
    bool mergeWith(const QUndoCommand* other) override
    {
        if (other->id() != m_id)
            return false;
        m_after = static_cast<const SnapshotCommand*>(other)->m_after;
        return true;
    }

private:
    SongEditor* m_editor;
    KaraokeProject m_before;
    KaraokeProject m_after;
    int m_id;
    bool m_first = true;
};

SongEditor::SongEditor(QWidget* parent)
    : QWidget(parent)
    , m_stop(std::make_shared<std::atomic_bool>(false))
{
    m_wall.start();
    m_undo = new QUndoStack(this);
    m_audio = new PreviewAudio(this, qEnvironmentVariable("FKS_MAKER_AUDIO_SINK"));

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);

    // The player.
    auto* transport = new QHBoxLayout;
    m_play = button(tr("Play"), this, tr("Play or pause the music (Space)"));
    m_play->setObjectName(QStringLiteral("editorPlay"));
    m_time = new QLabel(QStringLiteral("0:00.0"), this);
    m_time->setObjectName(QStringLiteral("editorTime"));
    m_loopLine = button(tr("Repeat"), this, tr("Play the chosen line over and over (L); again to stop. "
                                                "Shift-drag on the timeline to repeat any part."));
    m_loopLine->setCheckable(true);
    m_recording = new QComboBox(this);
    m_recording->setObjectName(QStringLiteral("editorRecording"));
    m_recording->setToolTip(tr("Which recording to listen to while checking"));
    m_style = new QComboBox(this);
    m_style->setObjectName(QStringLiteral("editorStyle"));
    m_style->addItem(tr("Modern lyrics"));
    m_style->addItem(tr("CD+G lyrics"));
    m_style->setToolTip(tr("How the lyrics look on Frankie's laptop: modern (when the song carries them) "
                           "or the CD+G every karaoke player shows"));
    for (QComboBox* box : {m_recording, m_style}) {
        box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        box->setMinimumContentsLength(9);
    }
    auto* zoomOut = button(QStringLiteral("−"), this, tr("See more of the song (Ctrl-scroll on the timeline)"));
    auto* zoomIn = button(QStringLiteral("+"), this, tr("See the song closer"));
    m_undoButton = button(tr("Undo"), this);
    m_redoButton = button(tr("Redo"), this);
    transport->addWidget(m_play);
    transport->addWidget(m_time);
    theme::addSpacing(transport, 8);
    transport->addWidget(m_loopLine);
    theme::addSpacing(transport, 8);
    transport->addWidget(zoomOut);
    transport->addWidget(zoomIn);
    theme::addSpacing(transport, 8);
    transport->addWidget(m_recording, 1);
    transport->addWidget(m_style, 1);
    transport->addStretch();
    transport->addWidget(m_undoButton);
    transport->addWidget(m_redoButton);
    layout->addLayout(transport);

    m_timeline = new SongTimeline(this);
    layout->addWidget(m_timeline);

    // The lines (filled by the dialog) beside the preview and the beat.
    m_splitter = new QSplitter(Qt::Horizontal, this);
    m_splitter->setChildrenCollapsible(false);
    // Above the lines: what to check.
    auto* left = new QWidget(m_splitter);
    auto* leftLayout = new QVBoxLayout(left);
    leftLayout->setContentsMargins(0, 0, 0, 0);
    auto* checkRow = new QHBoxLayout;
    m_checkLabel = new QLabel(left);
    m_checkLabel->setObjectName(QStringLiteral("editorCheck"));
    m_checkLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_nextCheck = button(tr("Next Check (N)"), left, tr("Go to the next thing to check"));
    m_nextCheck->setObjectName(QStringLiteral("editorNextCheck"));
    m_looksRight = button(tr("It Is Right"), left, tr("The chosen thing to check is right: it is not shown again"));
    m_looksRight->setObjectName(QStringLiteral("editorLooksRight"));
    m_again = button(tr("Again"), left, tr("Do a part of the automatic work again (what you set by hand is kept)"));
    m_again->setObjectName(QStringLiteral("editorAgain"));
    auto* againMenu = new QMenu(m_again);
    againMenu->addAction(tr("Time the Words Again"), this, &SongEditor::timeWordsAgain);
    m_timeChosen = againMenu->addAction(tr("Time the Words of the Chosen Lines"), this,
                                        &SongEditor::timeWordsOfChosenLines);
    m_timePlaced = againMenu->addAction(tr("Time the Words of the Lines Placed by Hand"), this,
                                        &SongEditor::timeWordsOfPlacedLines);
    againMenu->addAction(tr("Find the Beat Again"), this, &SongEditor::findTheBeatAgain);
    againMenu->addSeparator();
    m_refine = againMenu->addAction(tr("Refine Timing Automatically…"), this, &SongEditor::refineTiming);
    m_refine->setObjectName(QStringLiteral("editorRefineTiming"));
    againMenu->addSeparator();
    QMenu* remake = againMenu->addMenu(tr("Make the Music Again"));
    remake->setObjectName(QStringLiteral("editorRemakeMusic"));
    m_remakeMenu = remake;
    // The two usual ways first; the others under More Methods.
    QMenu* more = nullptr;
    for (const maker::MusicMethod& way : maker::musicMethods()) {
        if (way.more && !more) {
            more = remake->addMenu(tr("More Methods"));
            more->setObjectName(QStringLiteral("editorMoreMethods"));
            m_moreMethods = more;
        }
        const QString method = way.engineName;
        const QString text = way.label;
        QAction* action = (way.more ? more : remake)->addAction(text, this, [this, method] {
            if (m_project)
                emit remakeMusicRequested(method);
        });
        action->setData(method);
        action->setProperty("fksText", text);
        action->setCheckable(true);
        m_methodActions.append(action);
    }
    // The music in use is ticked (and More Methods says it holds it); music
    // made already says it is ready.
    connect(remake, &QMenu::aboutToShow, this, [this] {
        const QString used = m_project ? maker::engineMusicMethod(m_project->instrumentalMethod) : QString();
        bool inMore = false;
        for (QAction* action : std::as_const(m_methodActions)) {
            const QString method = action->data().toString();
            action->setChecked(m_project && method == used);
            if (action->isChecked() && action->parent() == m_moreMethods)
                inMore = true;
            const bool ready = !action->isChecked() && m_musicReady && m_musicReady(method);
            action->setText(action->property("fksText").toString()
                            + (ready ? tr(" (Ready, No Waiting)") : QString()));
        }
        if (m_moreMethods)
            m_moreMethods->setTitle(inMore ? tr("More Methods (In Use)") : tr("More Methods"));
    });
    m_again->setMenu(againMenu);
    checkRow->addWidget(m_checkLabel, 1);
    checkRow->addWidget(m_nextCheck);
    checkRow->addWidget(m_looksRight);
    checkRow->addWidget(m_again);
    leftLayout->addLayout(checkRow);
    m_table = new QTableWidget(0, 2, left);
    leftLayout->addWidget(m_table, 1);
    m_table->setObjectName(QStringLiteral("lyricLines"));
    m_table->setHorizontalHeaderLabels({tr("Starts at"), tr("Words")});
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_table->verticalHeader()->setVisible(false);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    theme::setMinimumWidth(m_table, 220);
    // The words as plain text, to check or correct elsewhere (and paste
    // back as they are: part names in brackets, one line of the song a
    // line). Right-click on the lines, or Ctrl-C (Cmd-C) there when no
    // line's words are being typed.
    m_table->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_table, &QWidget::customContextMenuRequested, this, [this](const QPoint& at) {
        if (!m_project)
            return;
        QMenu menu(this);
        QAction* copy = menu.addAction(tr("Copy All the Words as Text"), this, &SongEditor::copyWordsAsText);
        copy->setEnabled(!m_project->lyrics.lines.isEmpty());
        menu.exec(m_table->viewport()->mapToGlobal(at));
    });
    auto* copyWords = new QShortcut(QKeySequence::Copy, m_table);
    copyWords->setContext(Qt::WidgetShortcut);
    connect(copyWords, &QShortcut::activated, this, &SongEditor::copyWordsAsText);

    // Beside them: the preview, and (a tab away, so the preview keeps its
    // room on a small screen) the beat and the count-in.
    m_side = new QTabWidget(m_splitter);
    m_side->setObjectName(QStringLiteral("editorSide"));
    auto* panel = new QWidget(m_side);
    auto* panelLayout = new QVBoxLayout(panel);
    panelLayout->setContentsMargins(0, 0, 0, 0);
    m_preview = new SongPreview(panel);
    theme::setMinimumHeight(m_preview, 80);
    panelLayout->addWidget(m_preview, 1);

    m_side->addTab(panel, tr("Lyrics Preview"));

    auto* beatScroll = new QScrollArea(m_side);
    beatScroll->setWidgetResizable(true);
    beatScroll->setFrameShape(QFrame::NoFrame);
    beatScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* beatPage = new QWidget(beatScroll);
    auto* beatPageLayout = new QVBoxLayout(beatPage);
    auto* beat = new QGroupBox(tr("Beat"), beatPage);
    auto* beatLayout = new QGridLayout(beat);
    m_bpm = new QDoubleSpinBox(beat);
    m_bpm->setObjectName(QStringLiteral("editorTempo"));
    m_bpm->setRange(0, kMaxBpm);
    m_bpm->setDecimals(1);
    m_bpm->setSpecialValueText(QStringLiteral("—"));
    m_bpm->setSuffix(tr(" a minute"));
    m_bpm->setKeyboardTracking(false);
    m_bpm->setToolTip(tr("Beats a minute (type a tempo, or tap it with T)"));
    m_meter = new QComboBox(beat);
    m_meter->setObjectName(QStringLiteral("editorMeter"));
    for (const Meter& m : Meter::offered())
        m_meter->addItem(m.text());
    m_meter->setToolTip(tr("Time signature"));
    m_beatNote = new QLabel(beat);
    m_beatNote->setWordWrap(true);
    m_beatNote->setObjectName(QStringLiteral("settingsHint"));
    m_tapTempo = button(tr("Tap Tempo (T)"), beat, tr("While the music plays, tap T on each beat (from the first beat of a bar)"));
    m_tapAlong = button(tr("Tap Along (A)"), beat, tr("While the music plays, tap A on the beat: the beats move to your taps, the tempo stays"));
    m_beatHere = button(tr("Beat Here (B)"), beat, tr("The nearest beat is exactly where the music is now"));
    m_barHere = button(tr("Bar Starts Here"), beat, tr("A bar begins on the beat nearest to where the music is now"));
    m_findBeat = button(tr("Find the Beat Again"), beat, tr("Listen to the music again for its beat (what you set by hand is kept)"));
    beatLayout->addWidget(m_bpm, 0, 0);
    beatLayout->addWidget(m_meter, 0, 1);
    beatLayout->addWidget(m_beatNote, 1, 0, 1, 2);
    beatLayout->addWidget(m_tapTempo, 2, 0);
    beatLayout->addWidget(m_tapAlong, 2, 1);
    beatLayout->addWidget(m_beatHere, 3, 0);
    beatLayout->addWidget(m_barHere, 3, 1);
    beatLayout->addWidget(m_findBeat, 4, 0, 1, 2);
    beatPageLayout->addWidget(beat);

    auto* countIn = new QGroupBox(tr("Count-in before the chosen line"), beatPage);
    auto* countInLayout = new QHBoxLayout(countIn);
    m_countIn = new QCheckBox(tr("Dots"), countIn);
    m_countIn->setObjectName(QStringLiteral("editorCountIn"));
    m_countIn->setToolTip(tr("Show count-in dots before this line: one goes on each beat, the singing starts as the last goes"));
    m_dots = new QSpinBox(countIn);
    m_dots->setObjectName(QStringLiteral("editorCountInDots"));
    m_dots->setRange(2, kMaxCountInDots);
    m_dots->setToolTip(tr("How many dots (beats)"));
    m_countInAuto = button(tr("Automatic"), countIn, tr("Let the program decide this count-in again"));
    countInLayout->addWidget(m_countIn);
    countInLayout->addWidget(m_dots);
    countInLayout->addStretch();
    countInLayout->addWidget(m_countInAuto);
    beatPageLayout->addWidget(countIn);
    beatPageLayout->addStretch();
    beatScroll->setWidget(beatPage);
    m_side->addTab(beatScroll, tr("Beat and Count-in"));
    theme::setMinimumWidth(m_side, 260);
    m_splitter->addWidget(left);
    m_splitter->addWidget(m_side);
    m_splitter->setStretchFactor(0, 3);
    m_splitter->setStretchFactor(1, 2);
    layout->addWidget(m_splitter, 1);

    // Line tools.
    auto* tools = new QHBoxLayout;
    m_startHere = button(tr("Starts Here"), this, tr("The chosen line starts where the music is now"));
    m_split = button(tr("Split"), this, tr("Split the chosen line where the music is now (or in the middle)"));
    m_join = button(tr("Join"), this, tr("Join the chosen line with the next"));
    m_copy = button(tr("Copy"), this, tr("A copy of the chosen line after it, to place (for a repeated line)"));
    m_newLine = button(tr("New Line"), this, tr("A new line after the chosen one, starting where the music is now"));
    m_deleteLine = button(tr("Delete"), this, tr("Delete the chosen line (Undo brings it back)"));
    m_instrumentalSection = button(tr("Instrumental"), this, tr("Mark the repeated part as an instrumental section"));
    for (QPushButton* b : {m_startHere, m_split, m_join, m_copy, m_newLine, m_deleteLine, m_instrumentalSection})
        tools->addWidget(b);
    // The way the music in use was made (changed with Again > Make the Music
    // Again), in the room the line tools leave.
    m_musicMethod = new QLabel(this);
    m_musicMethod->setObjectName(QStringLiteral("editorMusicMethod"));
    m_musicMethod->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_musicMethod->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_musicMethod->setToolTip(tr("How the voice was taken out of the music you hear. To try another way: Again > "
                                 "Make the Music Again (the ways made already switch at once)."));
    tools->addWidget(m_musicMethod, 1);
    layout->addLayout(tools);

    // The player.
    connect(m_play, &QPushButton::clicked, m_audio, &PreviewAudio::toggle);
    connect(m_audio, &PreviewAudio::playingChanged, this, [this](bool playing) {
        m_play->setText(playing ? tr("Pause") : tr("Play"));
        // The player ends a part to repeat that lies past the song's end:
        // it is no longer shown either.
        if (!playing && !m_audio->looping() && m_timeline->showsLoop())
            clearLoop();
    });
    connect(m_audio, &PreviewAudio::positionChanged, this, &SongEditor::onPosition);
    connect(m_audio, &PreviewAudio::problem, this, [this](const QString& text) {
        emit message(tr("The music cannot be played: %1").arg(text), true);
    });
    connect(m_loopLine, &QPushButton::clicked, this, [this](bool on) { on ? loopLine() : clearLoop(); });
    connect(zoomIn, &QPushButton::clicked, m_timeline, &SongTimeline::zoomIn);
    connect(zoomOut, &QPushButton::clicked, m_timeline, &SongTimeline::zoomOut);
    connect(m_undoButton, &QPushButton::clicked, m_undo, &QUndoStack::undo);
    connect(m_redoButton, &QPushButton::clicked, m_undo, &QUndoStack::redo);
    connect(m_undo, &QUndoStack::indexChanged, this, &SongEditor::updateButtons);
    connect(m_recording, &QComboBox::activated, this, [this] { loadRecording(); });
    connect(m_style, &QComboBox::currentIndexChanged, this, [this](int index) {
        m_preview->setMode(index == 1 ? SongPreview::Mode::Cdg : SongPreview::Mode::Modern);
    });

    // The timeline.
    connect(m_timeline, &SongTimeline::seekRequested, this, &SongEditor::seek);
    connect(m_timeline, &SongTimeline::lineSelected, this, [this](int line) {
        setCurrentLine(line);
        emit lineChosen(line);
    });
    connect(m_timeline, &SongTimeline::lineMoved, this, [this](int line, qint64 ms) {
        edit(tr("Move a line"), [&](KaraokeProject& p) { return moveLine(p.lyrics, line, ms); });
    });
    connect(m_timeline, &SongTimeline::lineStartDragged, this, [this](int line, qint64 ms) {
        edit(tr("Change when a line starts"), [&](KaraokeProject& p) { return setLineStart(p.lyrics, line, ms); });
    });
    connect(m_timeline, &SongTimeline::lineEndDragged, this, [this](int line, qint64 ms) {
        edit(tr("Change when a line ends"), [&](KaraokeProject& p) { return setLineEnd(p.lyrics, line, ms); });
    });
    connect(m_timeline, &SongTimeline::wordStartDragged, this, [this](int line, int word, qint64 ms) {
        edit(tr("Change when a word starts"), [&](KaraokeProject& p) { return setWordStart(p.lyrics, line, word, ms); });
    });
    connect(m_timeline, &SongTimeline::countInStartDragged, this, [this](int index, qint64 firstDotMs) {
        edit(tr("Change a count-in"), [&](KaraokeProject& p) {
            if (index < 0 || index >= p.countIns.size() || !p.timing.hasGrid())
                return false;
            CountIn& c = p.countIns[index];
            const double go = std::floor(p.timing.beatAt(c.entranceMs) + 0.2);
            const double first = std::round(p.timing.beatAt(firstDotMs));
            c.dots = int(std::clamp(go - first + 1, 2.0, double(kMaxCountInDots)));
            c.manual = true;
            c.enabled = true;
            return true;
        });
    });
    connect(m_timeline, &SongTimeline::loopChosen, this, &SongEditor::setLoop);
    connect(m_timeline, &SongTimeline::menuRequested, this, &SongEditor::showMenu);

    // The lines' table.
    connect(m_table, &QTableWidget::itemSelectionChanged, this, [this] {
        if (m_selecting)
            return;
        const int row = m_table->currentRow();
        const auto rows = m_table->selectionModel()->selectedRows();
        setCurrentLine(rows.isEmpty() ? -1 : (rows.size() == 1 ? rows.first().row() : row));
        if (m_line >= 0 && m_project && m_project->lyrics.lines[m_line].startMs >= 0 && !m_audio->isPlaying())
            seek(m_project->lyrics.lines[m_line].startMs);
    });

    // The beat.
    connect(m_bpm, &QDoubleSpinBox::valueChanged, this, [this](double bpm) {
        if (bpm > 0)
            setTempo(bpm);
    });
    connect(m_meter, &QComboBox::activated, this, [this](int index) {
        const QList<Meter> offered = Meter::offered();
        if (index >= 0 && index < offered.size())
            setMeter(offered[index]);
    });
    // Taps are on the music as it plays.
    const auto tap = [this](bool along) {
        if (!m_audio->isPlaying()) {
            emit message(along ? tr("Play the music, then tap A on each beat.")
                               : tr("Play the music, then tap T on each beat (from the first beat of a bar)."),
                         false);
            return;
        }
        const qint64 now = m_audio->positionNow();
        if (now < 0)
            return;  // the music is still on its way to where it was moved
        if (along)
            tapAlong(now, m_wall.elapsed());
        else
            tapTempo(now, m_wall.elapsed());
    };
    connect(m_tapTempo, &QPushButton::clicked, this, [tap] { tap(false); });
    connect(m_tapAlong, &QPushButton::clicked, this, [tap] { tap(true); });
    connect(m_beatHere, &QPushButton::clicked, this, [this] {
        if (const qint64 now = m_audio->positionNow(); now >= 0)
            beatHere(now);
    });
    connect(m_barHere, &QPushButton::clicked, this, [this] {
        if (const qint64 now = m_audio->positionNow(); now >= 0)
            barStartsHere(now);
    });
    connect(m_findBeat, &QPushButton::clicked, this, &SongEditor::findTheBeatAgain);

    // The count-in.
    connect(m_countIn, &QCheckBox::clicked, this, [this](bool on) {
        if (!m_project || m_line < 0)
            return;
        const qint64 start = m_project->lyrics.lines[m_line].startMs;
        edit(on ? tr("Show a count-in") : tr("Switch a count-in off"), [&](KaraokeProject& p) {
            if (start < 0)
                return false;
            const int i = countInNear(p, start);
            if (i < 0) {
                if (!on)
                    return false;
                p.countIns.append(CountIn{start, m_dots->value(), true, true});
            } else {
                p.countIns[i].enabled = on;
                p.countIns[i].manual = true;
            }
            return true;
        });
    });
    connect(m_dots, &QSpinBox::valueChanged, this, [this](int dots) {
        if (!m_project || m_line < 0 || m_selecting)
            return;
        const qint64 start = m_project->lyrics.lines[m_line].startMs;
        edit(tr("Change the count-in dots"), [&](KaraokeProject& p) {
            if (start < 0)
                return false;
            const int i = countInNear(p, start);
            if (i < 0) {
                p.countIns.append(CountIn{start, dots, true, true});
            } else {
                p.countIns[i].dots = dots;
                p.countIns[i].manual = true;
                p.countIns[i].enabled = true;
            }
            return true;
        }, kMergeDots + m_line);
    });
    connect(m_countInAuto, &QPushButton::clicked, this, [this] {
        if (!m_project || m_line < 0)
            return;
        const qint64 start = m_project->lyrics.lines[m_line].startMs;
        edit(tr("Automatic count-in"), [&](KaraokeProject& p) {
            const int i = start < 0 ? -1 : countInNear(p, start);
            if (i < 0 || (!p.countIns[i].manual && p.countIns[i].enabled))
                return false;
            p.countIns.removeAt(i);
            return true;
        });
    });

    // What to check.
    connect(m_nextCheck, &QPushButton::clicked, this, &SongEditor::nextFlag);
    connect(m_looksRight, &QPushButton::clicked, this, &SongEditor::looksRight);

    // Line tools.
    connect(m_startHere, &QPushButton::clicked, this, [this] {
        const qint64 at = position();
        lineTool(tr("Start a line here"), [at](KaraokeProject& p, int line) -> std::optional<int> {
            const bool timed = p.lyrics.lines[line].startMs >= 0;
            if (timed ? moveLine(p.lyrics, line, at) : placeLine(p.lyrics, line, at))
                return line;
            return std::nullopt;
        });
    });
    connect(m_split, &QPushButton::clicked, this, [this] {
        const qint64 at = position();
        lineTool(tr("Split a line"), [at](KaraokeProject& p, int line) -> std::optional<int> {
            const LyricLine& l = p.lyrics.lines[line];
            if (l.words.size() < 2)
                return std::nullopt;
            int word = int(l.words.size()) / 2;
            if (l.startMs >= 0 && at > l.startMs && at < l.endMs) {
                for (int w = 1; w < l.words.size(); ++w) {
                    if (l.words[w].startMs >= at) {
                        word = w;
                        break;
                    }
                }
            }
            if (splitLine(p.lyrics, line, word))
                return line;
            return std::nullopt;
        });
    });
    connect(m_join, &QPushButton::clicked, this, [this] {
        if (m_project && m_line >= 0 && m_line + 1 < m_project->lyrics.lines.size()
            && !m_project->lyrics.lines[m_line + 1].section.isEmpty()) {
            emit message(tr("The next line starts the part “%1”, so the two cannot be joined (the part would "
                            "start earlier). Clear the part's name first (right-click the line, Name the Part Starting Here, and leave it empty).")
                             .arg(m_project->lyrics.lines[m_line + 1].section),
                         true);
            return;
        }
        lineTool(tr("Join two lines"), [](KaraokeProject& p, int line) -> std::optional<int> {
            if (mergeWithNext(p.lyrics, line))
                return line;
            return std::nullopt;
        });
    });
    connect(m_copy, &QPushButton::clicked, this, [this] {
        lineTool(tr("Copy a line"), [](KaraokeProject& p, int line) -> std::optional<int> {
            const int copy = duplicateLine(p.lyrics, line);
            if (copy < 0)
                return std::nullopt;
            return copy;
        });
    });
    connect(m_newLine, &QPushButton::clicked, this, [this] {
        const qint64 at = position();
        const int before = m_line + 1;
        const bool added = edit(tr("Add a line"), [&](KaraokeProject& p) {
            const int line = insertLine(p.lyrics, std::clamp(before, 0, int(p.lyrics.lines.size())), tr("New words"));
            if (line < 0)
                return false;
            placeLine(p.lyrics, line, at);  // where the music is, if there is room
            return true;
        });
        if (!added)
            return;
        const int line = std::clamp(before, 0, int(m_project->lyrics.lines.size()) - 1);
        setCurrentLine(line);
        emit lineChosen(line);
        QTimer::singleShot(0, this, [this, line] {
            if (line < m_table->rowCount() && m_table->item(line, 1))
                m_table->editItem(m_table->item(line, 1));
        });
    });
    connect(m_deleteLine, &QPushButton::clicked, this, [this] {
        lineTool(tr("Delete a line"), [](KaraokeProject& p, int line) -> std::optional<int> {
            if (p.lyrics.lines.size() <= 1 || !deleteLine(p.lyrics, line))
                return std::nullopt;
            return std::min(line, int(p.lyrics.lines.size()) - 1);
        });
    });
    connect(m_instrumentalSection, &QPushButton::clicked, this, [this] {
        if (!m_audio->looping()) {
            emit message(tr("First choose the instrumental part: Shift-drag over it on the timeline."), false);
            return;
        }
        const qint64 from = m_audio->loopFromMs(), to = m_audio->loopToMs();
        edit(tr("Mark an instrumental section"), [&](KaraokeProject& p) {
            p.sections.append(SongSection{QStringLiteral("instrumental"), tr("Instrumental"), from, to, true});
            std::stable_sort(p.sections.begin(), p.sections.end(),
                             [](const SongSection& a, const SongSection& b) { return a.startMs < b.startMs; });
            return true;
        });
    });

    // Keys (not while typing in the table: the text field has them).
    const auto key = [this](const QKeySequence& sequence, auto slot) {
        auto* shortcut = new QShortcut(sequence, this);
        shortcut->setContext(Qt::WidgetWithChildrenShortcut);
        connect(shortcut, &QShortcut::activated, this, slot);
    };
    key(QKeySequence(Qt::Key_Space), [this] { m_audio->toggle(); });
    key(QKeySequence(Qt::Key_T), [tap] { tap(false); });
    key(QKeySequence(Qt::Key_A), [tap] { tap(true); });
    key(QKeySequence(Qt::Key_B), [this] {
        if (const qint64 now = m_audio->positionNow(); now >= 0)
            beatHere(now);
    });
    key(QKeySequence(Qt::Key_L), [this] { m_audio->looping() ? clearLoop() : loopLine(); });
    key(QKeySequence(Qt::Key_N), [this] { nextFlag(); });
    key(QKeySequence(Qt::Key_BracketLeft), [this] { nudge(-50); });
    key(QKeySequence(Qt::Key_BracketRight), [this] { nudge(50); });
    key(QKeySequence(QKeySequence::Undo), [this] { m_undo->undo(); });
    key(QKeySequence(QKeySequence::Redo), [this] { m_undo->redo(); });
    key(QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Z), [this] { m_undo->redo(); });

    updateButtons();
}

SongEditor::~SongEditor()
{
    // The undo history goes first, while the editor is whole: clearing it
    // signals a change, and the editor must not answer that half-destroyed.
    m_undo->disconnect(this);
    delete m_undo;
    m_undo = nullptr;
    m_stop->store(true);
    m_audio->unload();
    for (const QPointer<QThread>& thread : std::as_const(m_threads)) {
        if (thread)
            thread->wait();
    }
}

QSize SongEditor::sizeHint() const
{
    const QSize least = minimumSizeHint().expandedTo(minimumSize());
    return {std::max(least.width(), theme::px(800)), least.height()};
}

void SongEditor::open(KaraokeProject* project, const QString& instrumentalMp3, const QString& originalPath,
                      const QString& voiceMp3)
{
    close();
    m_project = project;
    m_instrumental = instrumentalMp3;
    m_original = originalPath;
    m_voice = voiceMp3;
    m_stop = std::make_shared<std::atomic_bool>(false);
    m_recording->clear();
    if (QFileInfo::exists(instrumentalMp3))
        m_recording->addItem(tr("Music without the voice"), instrumentalMp3);
    if (!originalPath.isEmpty() && QFileInfo::exists(originalPath))
        m_recording->addItem(tr("Original recording"), originalPath);
    if (!voiceMp3.isEmpty() && QFileInfo::exists(voiceMp3))
        m_recording->addItem(tr("The voice alone"), voiceMp3);
    m_timeline->setProject(m_project);
    // Half a minute at a time (close enough to see the words), or the whole
    // of a shorter song.
    m_timeline->showSpan(0, std::clamp<qint64>(m_project->lyrics.durationMs, 5000, 30000));
    m_line = -1;
    showProject();
    loadRecording();
}

void SongEditor::setInstrumental(const QString& instrumentalMp3)
{
    if (!m_project || instrumentalMp3 == m_instrumental)
        return;
    const int index = m_recording->findData(m_instrumental);
    m_waveforms.remove(m_instrumental);
    m_instrumental = instrumentalMp3;
    if (index >= 0) {
        m_recording->setItemData(index, instrumentalMp3);
        if (index == m_recording->currentIndex())
            loadRecording();
    }
    updateButtons();
}

void SongEditor::close()
{
    m_project = nullptr;  // first: nothing is shown or changed while closing
    m_stop->store(true);  // waveforms and beats still being found are not wanted
    m_audio->unload();
    m_audio->clearLoop();
    m_timeline->setLoop(0, 0);
    m_timeline->setProject(nullptr);
    m_timeline->setWaveform(nullptr);
    m_preview->clear();
    m_flags.clear();
    m_flag = -1;
    showFlags();
    m_undo->clear();
    m_waveforms.clear();
    m_waveLoading.clear();
    m_taps.clear();
    m_finding = false;
    m_line = -1;
    onPosition(0);  // nothing loaded: no playhead left where the last song was
    updateButtons();
}

bool SongEditor::edit(const QString& what, const Change& change, int mergeId)
{
    if (!m_project)
        return false;
    const KaraokeProject before = *m_project;
    KaraokeProject after = before;
    if (!change(after))
        return false;
    countInsFollowLines(before, after);
    updateAutomaticTiming(after);
    if (projectToJson(after) == projectToJson(before))
        return false;
    *m_project = after;
    m_undo->push(new SnapshotCommand(this, before, after, what, mergeId));
    showProject();
    emit edited();
    return true;
}

void SongEditor::restore(const KaraokeProject& snapshot)
{
    if (!m_project)
        return;
    *m_project = snapshot;
    showProject();
    emit edited();
}

void SongEditor::refresh()
{
    if (m_project)
        showProject();
}

void SongEditor::showProject()
{
    if (!m_project)
        return;
    if (m_line >= m_project->lyrics.lines.size())
        m_line = int(m_project->lyrics.lines.size()) - 1;
    m_timeline->projectChanged();
    m_timeline->setSelectedLine(m_line);
    m_preview->setProject(*m_project);
    // What to check, keeping the chosen one if it is still there.
    const ReviewFlag chosen = m_flag >= 0 && m_flag < m_flags.size() ? m_flags[m_flag] : ReviewFlag{};
    const bool hadChosen = m_flag >= 0;
    m_flags = reviewFlags(*m_project);
    m_flag = -1;
    for (int i = 0; hadChosen && i < m_flags.size(); ++i) {
        if (m_flags[i].kind == chosen.kind && m_flags[i].line == chosen.line && m_flags[i].key == chosen.key) {
            m_flag = i;
            break;
        }
    }
    showFlags();
    showBeat();
    showCountIn();
    updateButtons();
    onPosition(m_audio->positionMs());
}

void SongEditor::showFlags()
{
    m_timeline->setFlags(m_flags);
    const int n = int(m_flags.size());
    if (!m_project) {
        m_checkLabel->clear();
        m_checkLabel->setToolTip({});
    } else if (n == 0) {
        m_checkLabel->setText(tr("Nothing to check"));
        m_checkLabel->setToolTip(tr("Nothing looks wrong: play the song through to be sure."));
    } else {
        m_checkLabel->setText(n == 1 ? tr("1 thing to check") : tr("%1 things to check").arg(n));
        m_checkLabel->setToolTip(m_flag >= 0 ? m_flags[m_flag].text : tr("Press Next Check (N) to go to each one."));
    }
    markLines();
}

void SongEditor::markLines()
{
    if (!m_project || m_table->rowCount() != m_project->lyrics.lines.size())
        return;
    const QColor warn(0xF0, 0xC8, 0x40, 90);
    // Only how rows look changes: not an edit of their words or times.
    const QSignalBlocker quiet(m_table);
    QHash<int, QStringList> byLine;  // one pass over the flags, not one per row
    for (const ReviewFlag& f : std::as_const(m_flags)) {
        if (f.line >= 0)
            byLine[f.line] << f.text;
    }
    for (int row = 0; row < m_table->rowCount(); ++row) {
        const QStringList texts = byLine.value(row);
        const QString section = m_project->lyrics.lines[row].section;
        for (int column = 0; column < m_table->columnCount(); ++column) {
            QTableWidgetItem* item = m_table->item(row, column);
            if (!item)
                continue;
            item->setBackground(column == 0 && !texts.isEmpty() ? QBrush(warn) : QBrush());
            QStringList tip = texts;
            if (column == 1 && !section.isEmpty())
                tip.prepend(tr("Starts the part “%1”.").arg(section));
            item->setToolTip(tip.join(QLatin1Char('\n')));
        }
    }
}

void SongEditor::chooseFlag(int index)
{
    if (!m_project || index < 0 || index >= m_flags.size())
        return;
    m_flag = index;
    const ReviewFlag flag = m_flags[index];
    if (flag.line >= 0 && flag.line < m_project->lyrics.lines.size()) {
        const int line = flag.line;
        setCurrentLine(line);
        m_flag = index;  // (choosing the line chooses its first flag)
        emit lineChosen(line);
    }
    qint64 at = flag.fromMs;
    if (flag.line >= 0 && flag.line < m_project->lyrics.lines.size()) {
        const LyricLine& l = m_project->lyrics.lines[flag.line];
        if (flag.word >= 0 && flag.word < l.words.size() && l.words[flag.word].startMs >= 0)
            at = l.words[flag.word].startMs;
        else if (l.startMs >= 0 && flag.kind != FlagKind::CountIn)
            at = l.startMs;
    }
    if (at >= 0) {
        seek(std::max<qint64>(0, at - 1000));  // a moment before, to hear it come
        m_timeline->showTime(at);
    }
    if (flag.kind == FlagKind::Beat || flag.kind == FlagKind::CountIn)
        m_side->setCurrentIndex(1);
    m_checkLabel->setToolTip(flag.text);
    updateButtons();
    emit message(tr("To check (%1 of %2): %3").arg(index + 1).arg(m_flags.size()).arg(flag.text), false);
}

void SongEditor::nextFlag()
{
    if (!m_project || m_flags.isEmpty()) {
        if (m_project)
            emit message(tr("Nothing to check: play the song through to be sure."), false);
        return;
    }
    chooseFlag(m_flag >= 0 ? (m_flag + 1) % int(m_flags.size()) : 0);
}

bool SongEditor::looksRight()
{
    if (!m_project || m_flag < 0 || m_flag >= m_flags.size() || !m_flags[m_flag].canBeChecked())
        return false;
    const ReviewFlag flag = m_flags[m_flag];
    const int was = m_flag;
    const bool done = edit(tr("It is right"), [&](KaraokeProject& p) { return markChecked(p, flag); });
    if (done) {
        // On to the next one: the list keeps its order, so it is now where
        // this one was.
        m_flag = -1;
        if (was < m_flags.size())
            chooseFlag(was);
        else
            emit message(m_flags.isEmpty() ? tr("Nothing more to check.")
                                           : tr("%1 more to check (from the start).").arg(m_flags.size()),
                         false);
        updateButtons();
    }
    return done;
}

bool SongEditor::timeWordsAgain()
{
    if (!m_project)
        return false;
    if (m_project->heard.isEmpty()) {
        emit message(tr("This song was made before the program kept what it heard: the words cannot be timed "
                        "again without making the song again."),
                     true);
        return false;
    }
    int changed = 0;
    const bool done = edit(tr("Time the words again"), [&](KaraokeProject& p) {
        changed = retimeUnmarkedLines(p.lyrics.lines, p.heard, p.lyrics.durationMs);
        return changed > 0;
    });
    if (changed < 0) {
        emit message(tr("There are too many words to time again all at once: time the lines by hand."), true);
        return false;
    }
    emit message(done ? tr("%1 line(s) timed again (the lines you changed or checked are kept).").arg(changed)
                      : tr("The words were timed again: nothing changed."),
                 false);
    return done;
}

QList<int> SongEditor::chosenLines() const
{
    QList<int> rows;
    if (m_table && m_table->selectionModel()) {
        for (const QModelIndex& index : m_table->selectionModel()->selectedRows())
            rows.append(index.row());
    }
    if (rows.isEmpty() && m_line >= 0)
        rows.append(m_line);
    std::sort(rows.begin(), rows.end());
    rows.erase(std::unique(rows.begin(), rows.end()), rows.end());
    return rows;
}

bool SongEditor::timeWordsOfChosenLines()
{
    if (!m_project || m_timingWords)
        return false;
    QList<int> lines;
    int untimed = 0;
    for (const int l : chosenLines()) {
        if (l < 0 || l >= m_project->lyrics.lines.size())
            continue;
        const LyricLine& line = m_project->lyrics.lines[l];
        if (line.startMs >= 0 && line.endMs > line.startMs)
            lines.append(l);
        else
            ++untimed;
    }
    if (lines.isEmpty()) {
        emit message(untimed > 0 ? tr("Put the line where it starts first (type its time, or play the song and press "
                                      "Starts Here), then time its words.")
                                 : tr("Choose the lines whose words to time."),
                     true);
        return false;
    }
    emit timeWordsRequested(lines);
    return true;
}

bool SongEditor::timeWordsOfPlacedLines()
{
    if (!m_project || m_timingWords)
        return false;
    QList<int> lines;
    for (int l = 0; l < m_project->lyrics.lines.size(); ++l) {
        if (wordsNeedTiming(m_project->lyrics.lines[l]))
            lines.append(l);
    }
    if (lines.isEmpty()) {
        emit message(tr("No line placed by hand is waiting for its words to be timed."), false);
        return false;
    }
    emit timeWordsRequested(lines);
    return true;
}

bool SongEditor::applyWordTiming(const WordTimingPlan& plan, const QList<QList<HeardWord>>& heardByPart,
                                 WordTimingReport* report)
{
    WordTimingReport found;
    const bool done = edit(tr("Time the words automatically"), [&](KaraokeProject& p) {
        const QStringList words = wordsOf(p.lyrics.lines);
        found = timeWordsFromStarts(p.lyrics, plan, heardByPart);
        // Only ever the times (anything else and nothing changes).
        return !found.timed.isEmpty() && wordsOf(p.lyrics.lines) == words;
    });
    if (report)
        *report = found;
    return done;
}

bool SongEditor::refineTiming()
{
    if (!m_project || m_timingWords)
        return false;
    emit refineTimingRequested(chosenLines());
    return true;
}

bool SongEditor::applyRefinedTiming(const QList<RefinedLine>& proposal, int* changed, int* givenWay)
{
    int lines = 0;
    int gaveWay = 0;
    const bool done = edit(tr("Refine the timing automatically"), [&](KaraokeProject& p) {
        lines = maker::applyRefinedTiming(p.lyrics.lines, proposal, &gaveWay);
        return lines > 0;
    });
    if (changed)
        *changed = done ? lines : 0;
    if (givenWay)
        *givenWay = gaveWay;
    return done;
}

void SongEditor::setTimingWords(bool busy)
{
    m_timingWords = busy;
    updateButtons();
}

bool SongEditor::nameSection(int line, const QString& label)
{
    return edit(label.trimmed().isEmpty() ? tr("Remove a part's name") : tr("Name a part"),
                [&](KaraokeProject& p) { return setLineSection(p.lyrics, line, label); });
}

void SongEditor::showBeat()
{
    const bool wasSelecting = m_selecting;
    m_selecting = true;
    const QSignalBlocker blockBpm(m_bpm);
    const QSignalBlocker blockMeter(m_meter);
    if (!m_project) {
        m_bpm->setValue(0);
        m_beatNote->clear();
        m_selecting = wasSelecting;
        return;
    }
    const TimingMap& t = m_project->timing;
    m_bpm->setValue(t.hasGrid() ? std::round(t.averageBpm() * 10) / 10 : 0);
    m_meter->setCurrentIndex(int(Meter::offered().indexOf(t.meter)));
    QString note;
    if (!t.hasGrid())
        note = tr("No beat yet: play the music and tap T on each beat (or Find the Beat Again).");
    else if (t.tempoManual)
        note = tr("Set by hand.");
    else if (t.confidence >= 0.5)
        note = tr("Found by listening (clear).");
    else
        note = tr("Found by listening, but not clearly: please check it, and tap T on the beat if it is wrong.");
    m_beatNote->setText(note);
    m_selecting = wasSelecting;
}

int SongEditor::countInForLine(int line) const
{
    if (!m_project || line < 0 || line >= m_project->lyrics.lines.size() || m_project->lyrics.lines[line].startMs < 0)
        return -1;
    return countInNear(*m_project, m_project->lyrics.lines[line].startMs);
}

void SongEditor::showCountIn()
{
    const bool wasSelecting = m_selecting;
    m_selecting = true;
    const QSignalBlocker blockDots(m_dots);
    const bool usable = m_project && m_line >= 0 && m_project->timing.hasGrid()
                        && m_project->lyrics.lines[m_line].startMs >= 0;
    const int i = usable ? countInForLine(m_line) : -1;
    const int defaultDots = m_project ? defaultCountInDots(m_project->timing.meter) : 4;
    m_countIn->setEnabled(usable);
    m_dots->setEnabled(usable);
    m_countIn->setChecked(i >= 0 && m_project->countIns[i].enabled);
    m_dots->setValue(i >= 0 && m_project->countIns[i].dots > 0 ? m_project->countIns[i].dots : defaultDots);
    m_countInAuto->setEnabled(i >= 0 && (m_project->countIns[i].manual || !m_project->countIns[i].enabled));
    if (i >= 0 && m_project && countInOverlapsSinging(m_project->countIns[i], m_project->timing, m_project->lyrics))
        m_countIn->setToolTip(tr("Some of these dots would show while the words before are still being sung: "
                                 "they are left out of the song. Use fewer dots."));
    else
        m_countIn->setToolTip(tr("Show count-in dots before this line: one goes on each beat, the singing starts as the last goes"));
    m_selecting = wasSelecting;
}

QString SongEditor::musicMethodTextForTesting() const { return m_musicMethod->text(); }

void SongEditor::updateButtons()
{
    const bool open = m_project != nullptr;
    m_musicMethod->setText(open ? tr("Vocal removal: %1").arg(maker::musicMethodLabel(m_project->instrumentalMethod))
                                : QString());
    const int lines = open ? int(m_project->lyrics.lines.size()) : 0;
    const bool line = open && m_line >= 0 && m_line < lines;
    const bool grid = open && m_project->timing.hasGrid();
    const bool sound = open && m_audio->isLoaded();
    m_play->setEnabled(sound);
    m_loopLine->setEnabled(m_audio->looping() || (line && sound && m_project->lyrics.lines[m_line].startMs >= 0));
    m_loopLine->setChecked(m_audio->looping());
    m_undoButton->setEnabled(m_undo->canUndo());
    m_redoButton->setEnabled(m_undo->canRedo());
    m_undoButton->setToolTip(m_undo->canUndo() ? tr("Undo: %1").arg(m_undo->undoText()) : QString());
    m_redoButton->setToolTip(m_undo->canRedo() ? tr("Redo: %1").arg(m_undo->redoText()) : QString());
    m_startHere->setEnabled(line);
    m_split->setEnabled(line && m_project->lyrics.lines[m_line].words.size() >= 2);
    m_join->setEnabled(line && m_line + 1 < lines);
    m_copy->setEnabled(line);
    m_newLine->setEnabled(open);
    m_deleteLine->setEnabled(line && lines > 1);
    m_instrumentalSection->setEnabled(open);
    m_bpm->setEnabled(open);
    m_meter->setEnabled(open);
    m_tapTempo->setEnabled(sound);
    m_tapAlong->setEnabled(sound && grid);
    m_beatHere->setEnabled(grid);
    m_barHere->setEnabled(grid);
    m_findBeat->setEnabled(open && !m_finding && QFileInfo::exists(m_instrumental));
    m_findBeat->setText(m_finding ? tr("Finding the beat…") : tr("Find the Beat Again"));
    m_nextCheck->setEnabled(open && !m_flags.isEmpty());
    m_looksRight->setEnabled(open && m_flag >= 0 && m_flag < m_flags.size() && m_flags[m_flag].canBeChecked());
    m_again->setEnabled(open);
    m_timeChosen->setEnabled(open && !m_timingWords);
    m_timePlaced->setEnabled(open && !m_timingWords);
    m_refine->setEnabled(open && !m_timingWords);
    m_recording->setEnabled(m_recording->count() > 1);
}

void SongEditor::setCurrentLine(int line)
{
    if (!m_project || line < -1 || line >= m_project->lyrics.lines.size())
        line = -1;
    m_line = line;
    m_timeline->setSelectedLine(line);
    // Its first thing to check (if the chosen one is elsewhere).
    if (line >= 0 && (m_flag < 0 || m_flag >= m_flags.size() || m_flags[m_flag].line != line)) {
        m_flag = -1;
        for (int i = 0; i < m_flags.size(); ++i) {
            if (m_flags[i].line == line) {
                m_flag = i;
                break;
            }
        }
        if (m_checkLabel && m_flag >= 0)
            m_checkLabel->setToolTip(m_flags[m_flag].text);
    }
    if (!m_selecting && line >= 0 && line < m_table->rowCount()) {
        m_selecting = true;
        const auto rows = m_table->selectionModel()->selectedRows();
        if (rows.size() != 1 || rows.first().row() != line) {
            m_table->selectRow(line);
            m_table->scrollToItem(m_table->item(line, 0));
        }
        m_selecting = false;
    }
    showCountIn();
    updateButtons();
}

qint64 SongEditor::position() const
{
    return m_audio->positionMs();
}

void SongEditor::seek(qint64 songMs)
{
    if (m_audio->isLoaded()) {
        m_audio->seek(songMs);
    } else {
        onPosition(songMs);
    }
}

void SongEditor::onPosition(qint64 songMs)
{
    m_timeline->setPosition(songMs, m_audio->isPlaying());
    m_preview->setPosition(songMs);
    const qint64 length = m_project ? m_project->lyrics.durationMs : 0;
    m_time->setText(QStringLiteral("%1 / %2").arg(clockText(songMs), clockText(length)));
}

void SongEditor::setLoop(qint64 fromMs, qint64 toMs)
{
    if (toMs - fromMs < 200) {
        clearLoop();
        return;
    }
    m_audio->setLoop(fromMs, toMs);
    m_timeline->setLoop(fromMs, toMs);
    updateButtons();
}

void SongEditor::clearLoop()
{
    m_audio->clearLoop();
    m_timeline->setLoop(0, 0);
    updateButtons();
}

void SongEditor::loopLine()
{
    if (!m_project || m_line < 0)
        return;
    const LyricLine& l = m_project->lyrics.lines[m_line];
    if (l.startMs < 0)
        return;
    setLoop(std::max<qint64>(0, l.startMs - 1000), l.endMs + 500);
    if (!m_audio->isPlaying())
        m_audio->play();
}

void SongEditor::nudge(qint64 deltaMs)
{
    if (!m_project || m_line < 0)
        return;
    const int line = m_line;
    const qint64 start = m_project->lyrics.lines[line].startMs;
    if (start < 0)
        return;
    edit(deltaMs < 0 ? tr("Line earlier") : tr("Line later"),
         [&](KaraokeProject& p) { return moveLine(p.lyrics, line, std::max<qint64>(0, start + deltaMs)); },
         kMergeNudge + line);
}

void SongEditor::lineTool(const QString& what, const LineTool& tool)
{
    if (!m_project || m_line < 0 || m_line >= m_project->lyrics.lines.size())
        return;
    const int line = m_line;
    std::optional<int> next;
    edit(what, [&](KaraokeProject& p) {
        next = tool(p, line);
        return next.has_value();
    });
    if (!next) {
        emit message(tr("That cannot be done here."), false);
        return;
    }
    setCurrentLine(*next);
    emit lineChosen(*next);
}

void SongEditor::copyWordsAsText()
{
    if (!m_project || m_project->lyrics.lines.isEmpty())
        return;
    QApplication::clipboard()->setText(maker::textOf(m_project->lyrics.lines));
    emit message(tr("The words of all %n line(s) are copied as text. Nothing of the song or its times has changed.",
                    nullptr, int(m_project->lyrics.lines.size())),
                 false);
}

void SongEditor::showMenu(const QPoint& globalPos, qint64 ms, int line, int countIn)
{
    if (!m_project)
        return;
    QMenu menu(this);
    menu.addAction(tr("Play from Here"), this, [this, ms] {
        seek(ms);
        m_audio->play();
    });
    if (m_line >= 0) {
        menu.addAction(tr("Chosen Line Starts Here"), this, [this, ms] {
            const int l = m_line;
            edit(tr("Start a line here"), [&](KaraokeProject& p) {
                return p.lyrics.lines[l].startMs >= 0 ? moveLine(p.lyrics, l, ms) : placeLine(p.lyrics, l, ms);
            });
        });
    }
    if (line >= 0 && line != m_line)
        menu.addAction(tr("Choose This Line"), this, [this, line] {
            setCurrentLine(line);
            emit lineChosen(line);
        });
    if (line >= 0 && line < m_project->lyrics.lines.size()) {
        menu.addAction(tr("Name the Part Starting Here…"), this, [this, line] {
            bool ok = false;
            const QString label = QInputDialog::getText(this, tr("Name the part"),
                                                        tr("The part of the song this line begins (for example "
                                                           "Verse 2 or Chorus); empty for none:"),
                                                        QLineEdit::Normal, m_project->lyrics.lines[line].section, &ok);
            if (ok && m_project)
                nameSection(line, label);
        });
    }
    if (m_project->timing.hasGrid()) {
        menu.addSeparator();
        menu.addAction(tr("Beat Here"), this, [this, ms] { beatHere(ms); });
        menu.addAction(tr("Bar Starts Here"), this, [this, ms] { barStartsHere(ms); });
    }
    if (countIn >= 0 && countIn < m_project->countIns.size()) {
        const bool on = m_project->countIns[countIn].enabled;
        menu.addSeparator();
        menu.addAction(on ? tr("Switch These Dots Off") : tr("Switch These Dots On"), this, [this, countIn, on] {
            edit(on ? tr("Switch a count-in off") : tr("Show a count-in"), [&](KaraokeProject& p) {
                if (countIn >= p.countIns.size())
                    return false;
                p.countIns[countIn].enabled = !on;
                p.countIns[countIn].manual = true;
                return true;
            });
        });
    }
    for (int s = 0; s < m_project->sections.size(); ++s) {
        const SongSection& section = m_project->sections[s];
        if (!section.manual || ms < section.startMs || ms >= section.endMs)
            continue;
        menu.addSeparator();
        menu.addAction(tr("Remove the Section “%1”").arg(section.label), this, [this, s] {
            edit(tr("Remove a section"), [&](KaraokeProject& p) {
                if (s >= p.sections.size() || !p.sections[s].manual)
                    return false;
                p.sections.removeAt(s);
                return true;
            });
        });
        break;
    }
    menu.exec(globalPos);
}

// ---- The beat ---------------------------------------------------------------

void SongEditor::setTempo(double bpm)
{
    if (!m_project || m_selecting)
        return;
    bpm = std::clamp(bpm, kMinBpm, kMaxBpm);
    const qint64 at = position();
    edit(tr("Change the tempo"), [&](KaraokeProject& p) {
        const TimingMap& t = p.timing;
        if (t.hasGrid() && std::abs(t.averageBpm() - bpm) < 0.05)
            return false;
        // The bar the music is in keeps its start.
        qint64 gridMs = 0;
        if (t.hasGrid()) {
            int beat = int(std::floor(std::max(0.0, t.beatAt(at))));
            for (int k = 0; k < t.meter.pulsesPerBar() && !t.isDownbeat(beat) && beat > 0; ++k)
                --beat;
            gridMs = std::max<qint64>(0, t.msAt(beat));
        }
        TimingMap m = steadyGrid(bpm, gridMs, p.lyrics.durationMs, t.meter);
        m.meterManual = t.meterManual;
        m.meterConfidence = t.meterConfidence;
        p.timing = m;
        return true;
    });
}

void SongEditor::setMeter(const Meter& meter)
{
    if (!m_project || m_selecting)
        return;
    edit(tr("Change the time signature"), [&](KaraokeProject& p) {
        if (p.timing.meter == meter && p.timing.meterManual)
            return false;
        p.timing.meter = meter;
        p.timing.meterManual = true;
        p.timing.meterConfidence = 1.0;
        return true;
    });
}

void SongEditor::tapTempo(qint64 songMs, qint64 wallMs)
{
    if (!m_project)
        return;
    if (m_tapAlongMode || m_lastTapWall < 0 || wallMs - m_lastTapWall > kTapPauseMs
        || (!m_taps.isEmpty() && songMs <= m_taps.last())) {
        m_taps.clear();
        ++m_tapSession;
    }
    m_tapAlongMode = false;
    m_lastTapWall = wallMs;
    m_taps.append(songMs);
    if (m_taps.size() < 4) {
        emit message(tr("Tap %n more time(s) on the beat.", nullptr, int(4 - m_taps.size())), false);
        return;
    }
    QString why;
    const std::optional<TapTempo> tapped = tempoFromTaps(m_taps, &why);
    if (!tapped) {
        emit message(why, true);
        m_taps.clear();
        return;
    }
    const double period = 60000.0 / tapped->bpm;
    // The first tap begins a bar.
    const double first = double(tapped->beatMs) - std::round(double(tapped->beatMs - m_taps.first()) / period) * period;
    edit(tr("Tap Tempo"), [&](KaraokeProject& p) {
        TimingMap m = steadyGrid(tapped->bpm, std::max<qint64>(0, std::llround(first)), p.lyrics.durationMs, p.timing.meter);
        m.meterManual = p.timing.meterManual;
        m.meterConfidence = p.timing.meterConfidence;
        p.timing = m;
        return true;
    }, kMergeTapTempo + m_tapSession % 1000);
    emit message(tr("Tempo %1 a minute from %2 taps: keep tapping to make it more exact.")
                     .arg(tapped->bpm, 0, 'f', 1)
                     .arg(m_taps.size()),
                 false);
}

void SongEditor::tapAlong(qint64 songMs, qint64 wallMs)
{
    if (!m_project)
        return;
    if (!m_project->timing.hasGrid()) {
        emit message(tr("There is no beat to move yet: use Tap Tempo first."), false);
        return;
    }
    if (!m_tapAlongMode || m_lastTapWall < 0 || wallMs - m_lastTapWall > kTapPauseMs
        || (!m_taps.isEmpty() && songMs <= m_taps.last())) {
        m_taps.clear();
        ++m_tapSession;
    }
    m_tapAlongMode = true;
    m_lastTapWall = wallMs;
    m_taps.append(songMs);
    if (m_taps.size() < 2)
        return;
    QString why;
    const QList<qint64> taps = m_taps;
    const bool moved = edit(tr("Tap Along"), [&](KaraokeProject& p) {
        const std::optional<TimingMap> aligned = alignedToTaps(p.timing, taps, &why);
        if (!aligned)
            return false;
        p.timing = *aligned;
        return true;
    }, kMergeTapAlong + m_tapSession % 1000);
    if (!moved && !why.isEmpty())
        emit message(why, true);
}

void SongEditor::beatHere(qint64 songMs)
{
    if (!m_project || !m_project->timing.hasGrid())
        return;
    QString why;
    const bool done = edit(tr("Beat here"), [&](KaraokeProject& p) {
        return setBeatTime(p.timing, int(std::lround(p.timing.beatAt(songMs))), songMs, &why);
    });
    if (!done && !why.isEmpty())
        emit message(why, true);
}

void SongEditor::barStartsHere(qint64 songMs)
{
    if (!m_project || !m_project->timing.hasGrid())
        return;
    edit(tr("Bar starts here"), [&](KaraokeProject& p) {
        p.timing.downbeat = int(std::lround(p.timing.beatAt(songMs)));
        p.timing.meterManual = true;
        return true;
    });
}

void SongEditor::releaseRecordings()
{
    m_stop->store(true);
    m_audio->unload();
    for (const QPointer<QThread>& thread : std::as_const(m_threads)) {
        if (thread)
            thread->wait();
    }
    m_threads.clear();
    // What they would have sent back is not wanted (it sees the old flag).
    m_stop = std::make_shared<std::atomic_bool>(false);
    m_waveLoading.clear();
    m_finding = false;
    onPosition(0);
    updateButtons();
}

void SongEditor::runInBackground(std::function<void()> work)
{
    QThread* thread = QThread::create(std::move(work));
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    m_threads.removeIf([](const QPointer<QThread>& t) { return t.isNull(); });
    m_threads.append(thread);
    thread->start(QThread::LowPriority);
}

void SongEditor::findTheBeatAgain()
{
    if (!m_project || m_finding || !QFileInfo::exists(m_instrumental))
        return;
    m_finding = true;
    updateButtons();
    emit message(tr("Listening for the beat…"), false);
    const QString music = m_instrumental;
    const QPointer<SongEditor> self(this);
    const auto stop = m_stop;
    runInBackground([self, music, stop] {
        const auto stopped = [stop] { return stop->load(); };
        TimingMap found;
        QString error;
        QTemporaryDir temp;
        bool ok = temp.isValid();
        const QString wav = temp.filePath(QStringLiteral("beat.wav"));
        ConvertControl control;
        control.stop = stopped;
        ok = ok && convertAudio(music, wav, AudioTarget::Wav16kMono, &error, control);
        AudioSamples audio;
        ok = ok && readWavMono(wav, 11025, &audio, &error, kMaxAnalysedMs, stopped);
        if (ok && !audio.truncated) {
            found = timingFromBeats(analyseBeats(audio, stopped));
            // Heard on the MP3: song time is that much earlier.
            for (BeatAnchor& a : found.anchors)
                a.ms = std::max<qint64>(0, a.ms - kMp3LyricsOffsetMs);
            if (found.hasGrid() && found.anchors[0].ms == found.anchors[1].ms)
                found = {};
        }
        QMetaObject::invokeMethod(qApp, [self, found, stop] {
            if (!self || stop->load())
                return;
            self->m_finding = false;
            self->updateButtons();
            if (!self->m_project)
                return;
            if (!found.hasGrid()) {
                emit self->message(tr("No steady beat was heard: play the music and tap T on each beat."), true);
                return;
            }
            self->edit(tr("Find the beat again"), [&](KaraokeProject& p) {
                p.timing = mergedTiming(found, p.timing);
                return true;
            });
            emit self->message(tr("The beat was found again (what you set by hand is kept)."), false);
        });
    });
}

// ---- Recordings -------------------------------------------------------------

void SongEditor::loadRecording()
{
    if (!m_project || m_recording->count() == 0) {
        updateButtons();
        return;
    }
    const QString path = m_recording->currentData().toString();
    // The Song Maker's own MP3s (the music, the voice) come that much late;
    // the original recording does not.
    const qint64 offset = path == m_original ? 0 : kMp3LyricsOffsetMs;
    const bool playing = m_audio->isPlaying();
    const qint64 at = m_audio->isLoaded() ? m_audio->positionMs() : 0;
    const bool looping = m_audio->looping();
    const qint64 loopFrom = m_audio->loopFromMs(), loopTo = m_audio->loopToMs();
    if (!m_audio->load(path, offset, at)) {
        onPosition(0);
        updateButtons();
        return;
    }
    if (looping)
        m_audio->setLoop(loopFrom, loopTo);
    if (playing)
        m_audio->play();
    loadWaveform();
    updateButtons();
}

void SongEditor::loadWaveform()
{
    const QString path = m_recording->currentData().toString();
    if (path.isEmpty())
        return;
    if (const auto known = m_waveforms.value(path)) {
        m_timeline->setWaveform(known);
        return;
    }
    if (m_waveLoading.contains(path))
        return;  // already on its way (shown when it comes, if still wanted)
    m_waveLoading.insert(path);
    // The Song Maker's own MP3s (the music, the voice) come that much late;
    // the original recording does not.
    const qint64 offset = path == m_original ? 0 : kMp3LyricsOffsetMs;
    const QPointer<SongEditor> self(this);
    const auto stop = m_stop;
    runInBackground([self, path, offset, stop] {
        auto outline = std::make_shared<Waveform>();
        QString error;
        const bool ok = maker::loadWaveform(path, offset, outline.get(), &error, [stop] { return stop->load(); });
        QMetaObject::invokeMethod(qApp, [self, path, outline, ok, stop] {
            if (!self || stop->load())
                return;
            self->m_waveLoading.remove(path);
            if (!ok)
                return;
            self->m_waveforms.insert(path, outline);
            if (self->m_recording->currentData().toString() == path)
                self->m_timeline->setWaveform(outline);
        });
    });
}
