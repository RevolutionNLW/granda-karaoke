#include "SongMakerDialog.h"

#include "SongSharing.h"
#include "music/MusicalKey.h"
#include <QFormLayout>
#include <QDialogButtonBox>
#include <QEventLoop>
#include "maker/IntroAudio.h"
#include <QSignalBlocker>
#include <QThread>
#include <QCheckBox>
#include <QComboBox>

#include "SongEditor.h"
#include "RefineTimingDialog.h"

#include "Logging.h"
#include "maker/AudioConvert.h"
#include "maker/CdgLyricsWriter.h"
#include "maker/KaraokeExport.h"
#include "maker/KeptMusic.h"
#include "maker/MusicMethods.h"
#include "maker/LyricsEditing.h"
#include "maker/LyricsAlignment.h"
#include "maker/MakerEngine.h"
#include "maker/PartListener.h"
#include "maker/ReviewFlags.h"
#include "maker/PlaybackLyrics.h"
#include "maker/BeatTracker.h"
#include "lyrics/FksIntro.h"
#include "lyrics/ModernLyrics.h"
#include "maker/SongSaver.h"
#include "maker/SoundLevel.h"
#include "maker/VoiceTimer.h"
#include "maker/VoiceTiming.h"
#include "ui/Theme.h"

#include <QApplication>
#include <QButtonGroup>
#include <QCloseEvent>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QDirIterator>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScrollArea>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStringDecoder>
#include <QTableWidget>
#include <QSet>
#include <QTimer>
#include <QUndoStack>
#include <QUrl>
#include <QUuid>
#include <QVBoxLayout>

using namespace maker;

namespace {

// "Original key": the key the original recording is in, if known - a note
// about the song (shown in the library), never the Key (transpose) setting
// and never used to change the music. Not set, then the major keys and the
// minor keys, each with the program's usual spelling and, for the black
// notes, its other name: "Db major (C#)". Data: 0-23, -1 not set.
QComboBox* originalKeyBox(QWidget* parent, int keyIndex)
{
    auto* box = new QComboBox(parent);
    box->setObjectName(QStringLiteral("originalKey"));
    box->setAccessibleName(QStringLiteral("Original key"));
    box->setToolTip(QStringLiteral("The key the original recording is in, if you know it. It is only a note about "
                                   "the song: the music and the Key setting it is sung at are not changed."));
    box->addItem(QStringLiteral("Not set"), -1);
    static const char* const sharps[12] = {"", "C#", "", "D#", "", "", "F#", "", "G#", "", "A#", ""};
    static const char* const flats[12] = {"", "Db", "", "Eb", "", "", "Gb", "", "Ab", "", "Bb", ""};
    for (const bool minor : {false, true}) {
        box->insertSeparator(box->count());
        for (int tonic = 0; tonic < 12; ++tonic) {
            const music::MusicalKey key{tonic, minor};
            QString note = QString::fromStdString(key.name());
            if (minor)
                note.chop(1);
            QString label = note + (minor ? QStringLiteral(" minor") : QStringLiteral(" major"));
            if (note.size() == 2)  // a black note: its other name too
                label += QStringLiteral(" (%1)").arg(
                    QLatin1String(note.endsWith(QLatin1Char('#')) ? flats[tonic] : sharps[tonic]));
            box->addItem(label, key.index());
        }
    }
    const int at = box->findData(keyIndex);
    box->setCurrentIndex(at >= 0 ? at : 0);
    return box;
}

QString originalKeyLabel(int keyIndex)
{
    const auto key = music::MusicalKey::fromIndex(keyIndex);
    if (!key)
        return QStringLiteral("not set");
    QString note = QString::fromStdString(key->name());
    if (key->minor)
        note.chop(1);
    return note + (key->minor ? QStringLiteral(" minor") : QStringLiteral(" major"));
}

// A project's music method ("" is the first way) from the engine's name.
QString projectMethod(const QString& method) { return projectMusicMethod(method); }

// "Now the music made with Combined (Two AI Models)."
QString methodWords(const QString& method) { return QStringLiteral("with ") + musicMethodLabel(method); }

// The music a new song's work was first made with (written when it starts;
// work begun before the cleaner way existed has none: the first way).
QString jobMethodFile(const QString& jobFolder)
{
    return QDir(jobFolder).filePath(QStringLiteral("music-method.txt"));
}

QLabel* label(const QString& text, QWidget* parent, const QString& objectName = {})
{
    auto* l = new QLabel(text, parent);
    l->setWordWrap(true);
    if (!objectName.isEmpty())
        l->setObjectName(objectName);
    return l;
}

QPushButton* button(const QString& text, QWidget* parent)
{
    auto* b = new QPushButton(text, parent);
    b->setAutoDefault(false);
    return b;
}

QString clock(qint64 ms)
{
    if (ms < 0)
        return QStringLiteral("—");
    return QStringLiteral("%1:%2.%3")
        .arg(ms / 60000)
        .arg((ms / 1000) % 60, 2, 10, QLatin1Char('0'))
        .arg((ms / 100) % 10);
}

// "1:23.4", "1:23", "83.4" -> milliseconds; -1 if not a time.
qint64 parseClock(const QString& text)
{
    static const QRegularExpression pattern(QStringLiteral("^\\s*(?:(\\d+):)?(\\d+(?:[.,]\\d+)?)\\s*$"));
    const auto match = pattern.match(text);
    if (!match.hasMatch())
        return -1;
    const double seconds = match.captured(2).replace(QLatin1Char(','), QLatin1Char('.')).toDouble();
    return qint64(match.captured(1).toLongLong() * 60000 + seconds * 1000 + 0.5);
}

QString songName(const KaraokeProject& p)
{
    return p.lyrics.artist.isEmpty() ? p.lyrics.title : p.lyrics.artist + QStringLiteral(" – ") + p.lyrics.title;
}

// A first guess at title and artist from a file name ("Artist - Title").
void guessNames(const QString& path, QString* title, QString* artist)
{
    const QString base = QFileInfo(path).completeBaseName();
    const QStringList parts = base.split(QStringLiteral(" - "), Qt::SkipEmptyParts);
    if (parts.size() >= 2) {
        *artist = parts.first().trimmed();
        QString last = parts.last().trimmed();
        last.remove(QRegularExpression(QStringLiteral("^\\d+[-.\\s]*\\d*\\s*")));  // "01-02 " track numbers
        *title = last.isEmpty() ? parts.last().trimmed() : last;
    } else {
        *title = base;
        artist->clear();
    }
}

// Work folders still being removed (by path): never listed or reopened.
QSet<QString>& beingRemoved()
{
    static QSet<QString> folders;
    return folders;
}

const QLatin1String kRemovingPrefix("removing-");

// Moves a folder out of the way under a name of its own (its new path), or
// returns it as it is if that is refused.
QString moveAside(const QString& folder)
{
    if (QFileInfo(folder).fileName().startsWith(kRemovingPrefix))
        return folder;
    const QString aside = QFileInfo(folder).dir().filePath(kRemovingPrefix
                                                            + QUuid::createUuid().toString(QUuid::WithoutBraces));
    return QDir().rename(folder, aside) ? aside : folder;
}

void retryRemoving(const QString& folder, int triesLeft)
{
    if (QDir(folder).removeRecursively() || !QDir(folder).exists()) {
        beingRemoved().remove(folder);
        return;
    }
    // Still there: moved aside if it can be by now.
    const QString target = moveAside(folder);
    if (target != folder) {
        beingRemoved().remove(folder);
        beingRemoved().insert(target);
    }
    if (triesLeft <= 0) {
        // Given up for now. A folder moved aside is removed at the next
        // start; one that could not be stays off the song list meanwhile.
        if (QFileInfo(target).fileName().startsWith(kRemovingPrefix))
            beingRemoved().remove(target);
        qCWarning(lcUi).noquote() << "Song Maker: work files could not be removed from" << target << ":"
                                  << QDir(target).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).join(
                                         QStringLiteral(", "));
        return;
    }
    QTimer::singleShot(200, qApp, [target, triesLeft] { retryRemoving(target, triesLeft - 1); });
}

// Removes a folder of work files. On Windows a file just written (by the
// engine, or scanned by antivirus) can be held for a moment: removal is
// tried again a few times before giving up (and saying what was left).
// What is left is first moved out of the way under a name of its own, so
// that a late retry can never touch newer work; if even that is refused,
// the folder is kept off the song list (for as long as the program runs).
void removeWorkFolder(const QString& folder)
{
    if (folder.isEmpty() || QDir(folder).removeRecursively() || !QDir(folder).exists())
        return;
    const QString target = moveAside(folder);
    beingRemoved().insert(target);
    QTimer::singleShot(200, qApp, [target] { retryRemoving(target, 15); });
}

} // namespace

SongMakerDialog::SongMakerDialog(Context context, QWidget* parent)
    : QDialog(parent)
    , m_context(std::move(context))
{
    setWindowTitle(QStringLiteral("Karaoke Song Maker"));
    setObjectName(QStringLiteral("songMaker"));
    auto* layout = new QVBoxLayout(this);
    m_pages = new QStackedWidget(this);
    m_pages->addWidget(buildSongsPage());
    m_pages->addWidget(buildNewPage());
    m_pages->addWidget(buildWorkingPage());
    m_pages->addWidget(buildReviewPage());
    layout->addWidget(m_pages, 1);
    m_status = label(QString(), this, QStringLiteral("settingsHint"));
    layout->addWidget(m_status);
    theme::setMinimumWidth(this, 720);
    theme::setMinimumHeight(this, 440);  // 660 at 150%: fits a 1366x768 laptop (the review scrolls)
    theme::rescale(this);

    // What an interrupted save left is put right. Work that never reached the
    // review (a cancelled or failed song, or one stopped by closing the
    // program) is removed after a day; unfinished songs are kept.
    const QStringList problems = recoverSongsFolder(songsFolder());
    const QDateTime old = QDateTime::currentDateTime().addDays(-1);
    for (const QFileInfo& entry : QDir(workFolder()).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (beingRemoved().contains(entry.absoluteFilePath()))
            continue;
        if (entry.fileName().startsWith(kRemovingPrefix)
            || (entry.lastModified() < old
                && !QFileInfo::exists(QDir(entry.absoluteFilePath()).filePath(QStringLiteral("draft.fksproj")))))
            QDir(entry.absoluteFilePath()).removeRecursively();
    }
    refreshSongs();
    showPage(Page::Songs);
    if (!problems.isEmpty())
        setStatus(problems.join(QLatin1Char('\n')), true);
}

SongMakerDialog::~SongMakerDialog()
{
    if (m_job)
        m_job->cancel();
    stopRemaking();
    stopTimingWords();  // its work folder goes too
    stopMakingOpening();
    // The editor's history goes with the window: that is not "undone back to
    // what was saved" (the kept copy of unsaved changes stays).
    if (m_editor) {
        m_editor->undoStack()->disconnect(this);
        m_editor->disconnect(this);
        // The editor points at this window's project, which goes before the
        // window's children do: it lets go of it now.
        m_editor->close();
    }
}

QString SongMakerDialog::songsFolder() const
{
    return QDir(m_context.dataFolder).filePath(QStringLiteral("My Karaoke Songs"));
}

QString SongMakerDialog::workFolder() const
{
    return QDir(m_context.dataFolder).filePath(QStringLiteral("maker/work"));
}

SongMakerDialog::Page SongMakerDialog::page() const
{
    return Page(m_pages->currentIndex());
}

void SongMakerDialog::showPage(Page page)
{
    if (page != Page::Review && m_editor && m_editor->isOpen()) {
        m_autosave->stop();
        m_editor->releaseRecordings();  // nothing left reading files about to be removed
        releasePreview();
        m_editor->close();  // the music stops; what can be undone is forgotten
        // A save waiting for its FKS opening is not made once the song is
        // left (what was left unsaved stays unsaved).
        stopMakingOpening();
        // Music made again for a saved song and not saved is not wanted (a
        // new song keeps it with its unfinished work).
        stopRemaking();
        if (m_jobFolder.isEmpty() && !m_projectPath.isEmpty())
            QDir(remakeRoot()).removeRecursively();
    }
    m_pages->setCurrentIndex(int(page));
    if (page == Page::Songs)
        refreshSongs();
}

void SongMakerDialog::setStatus(const QString& text, bool problem)
{
    m_status->setText(text);
    m_status->setStyleSheet(problem ? theme::dangerStyle() : QString());
}

// ---- My Karaoke Songs ---------------------------------------------------------

QWidget* SongMakerDialog::buildSongsPage()
{
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->addWidget(label(QStringLiteral("My Karaoke Songs"), page, QStringLiteral("settingsSection")));
    layout->addWidget(label(QStringLiteral("Songs made on this computer. Select one or more to play, change or export "
                                           "them for Frankie's laptop."),
                            page, QStringLiteral("settingsHint")));
    m_songs = new QListWidget(page);
    m_songs->setObjectName(QStringLiteral("madeSongs"));
    m_songs->setSelectionMode(QAbstractItemView::ExtendedSelection);
    layout->addWidget(m_songs, 1);
    auto* row = new QHBoxLayout;
    m_newSong = button(QStringLiteral("Make a New Song…"), page);
    m_play = button(QStringLiteral("Play"), page);
    m_edit = button(QStringLiteral("Change Words and Timing"), page);
    m_details = button(QStringLiteral("Edit Song Details…"), page);
    m_details->setToolTip(QStringLiteral("Change the song's title or artist"));
    m_export = button(QStringLiteral("Export for Frankie's Laptop"), page);
    m_delete = button(QStringLiteral("Delete…"), page);
    row->addWidget(m_newSong);
    row->addStretch();
    row->addWidget(m_play);
    row->addWidget(m_edit);
    row->addWidget(m_details);
    row->addWidget(m_export);
    row->addWidget(m_delete);
    layout->addLayout(row);
    // Where exported songs go: shown, and changed here (remembered).
    auto* folderRow = new QHBoxLayout;
    m_exportFolderLabel = label(QString(), page, QStringLiteral("settingsHint"));
    m_exportFolderLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_exportFolderLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_changeExportFolder = button(QStringLiteral("Change Folder…"), page);
#ifdef Q_OS_MACOS
    m_showExportFolder = button(QStringLiteral("Show in Finder"), page);
#else
    m_showExportFolder = button(QStringLiteral("Show Folder"), page);
#endif
    folderRow->addWidget(m_exportFolderLabel, 1);
    folderRow->addWidget(m_changeExportFolder);
    folderRow->addWidget(m_showExportFolder);
    layout->addLayout(folderRow);
    updateExportFolderLabel();
    // Song Sharing: sending the selected song, and what was last sent.
    auto* pushRow = new QHBoxLayout;
    m_pushStatus = label(QString(), page, QStringLiteral("settingsHint"));
    m_push = button(QStringLiteral("Push to Frankie's Laptop"), page);
    pushRow->addWidget(m_pushStatus, 1);
    pushRow->addWidget(m_push);
    layout->addLayout(pushRow);
    connect(m_push, &QPushButton::clicked, this, [this] {
        const QList<QListWidgetItem*> selected = m_songs->selectedItems();
        if (selected.size() == 1)
            pushSong(selected.first()->data(Qt::UserRole).toString());
    });
    m_engineHint = label(QString(), page, QStringLiteral("settingsHint"));
    layout->addWidget(m_engineHint);

    connect(m_newSong, &QPushButton::clicked, this, [this] {
        m_musicFile.clear();
        m_fileLabel->setText(QStringLiteral("No music chosen yet"));
        m_title->clear();
        m_artist->clear();
        m_newKey->setCurrentIndex(0);  // not set
        m_lyricsText->clear();
        m_advancedButton->setChecked(false);  // the words given, the choice hidden
        m_newMethod->setCurrentIndex(0);       // Combined, the usual way
        m_typed->setChecked(true);
        setStatus({});
        showPage(Page::New);
    });
    connect(m_play, &QPushButton::clicked, this, &SongMakerDialog::playSelected);
    connect(m_edit, &QPushButton::clicked, this, &SongMakerDialog::editSelected);
    connect(m_details, &QPushButton::clicked, this, &SongMakerDialog::editSelectedDetails);
    connect(m_export, &QPushButton::clicked, this, &SongMakerDialog::exportSelected);
    connect(m_changeExportFolder, &QPushButton::clicked, this, &SongMakerDialog::changeExportFolder);
    connect(m_showExportFolder, &QPushButton::clicked, this, &SongMakerDialog::showExportFolder);
    connect(m_delete, &QPushButton::clicked, this, &SongMakerDialog::deleteSelected);
    connect(m_songs, &QListWidget::itemSelectionChanged, this, [this] {
        const int n = int(m_songs->selectedItems().size());
        const bool unfinished = anyUnfinishedSelected();
        m_play->setEnabled(n == 1 && !unfinished);
        m_edit->setEnabled(n == 1);
        m_edit->setText(n == 1 && unfinished ? QStringLiteral("Finish This Song") : QStringLiteral("Change Words and Timing"));
        m_details->setEnabled(n == 1 && !unfinished);
        m_export->setEnabled(n >= 1 && !unfinished);
        m_delete->setEnabled(n >= 1);
        refreshPushControls();
    });
    connect(m_songs, &QListWidget::itemDoubleClicked, this, [this] { playSelected(); });
    return page;
}

void SongMakerDialog::refreshSongs()
{
    m_songs->clear();
    QList<QPair<QDateTime, QListWidgetItem*>> items;
    for (const QString& path : savedSongProjects(songsFolder())) {
        KaraokeProject project;
        if (!loadProject(path, &project, nullptr))
            continue;
        auto* item = new QListWidgetItem(songName(project));
        item->setData(Qt::UserRole, path);
        items.append({project.modified, item});
    }
    // Unfinished songs (made, not yet saved): their drafts in the work area.
    for (const QFileInfo& entry : QDir(workFolder()).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (beingRemoved().contains(entry.absoluteFilePath()) || entry.fileName().startsWith(kRemovingPrefix))
            continue;  // being removed
        const QDir job(entry.absoluteFilePath());
        KaraokeProject project;
        if (!job.exists(QStringLiteral("instrumental.mp3"))
            || !loadProject(job.filePath(QStringLiteral("draft.fksproj")), &project, nullptr))
            continue;
        auto* item = new QListWidgetItem(QStringLiteral("Unfinished: ") + songName(project));
        item->setData(Qt::UserRole, job.filePath(QStringLiteral("draft.fksproj")));
        item->setData(Qt::UserRole + 1, true);
        items.append({project.modified.isValid() ? project.modified : entry.lastModified(), item});
    }
    std::sort(items.begin(), items.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (const auto& [when, item] : items)
        m_songs->addItem(item);
    m_play->setEnabled(false);
    m_edit->setEnabled(false);
    m_details->setEnabled(false);
    m_export->setEnabled(false);
    m_delete->setEnabled(false);
    refreshPushControls();
    QString why;
    const bool engine = EngineSetup::load(EngineSetup::defaultFolder(m_context.dataFolder), &why).has_value();
    m_newSong->setEnabled(engine);
    m_engineHint->setText(engine ? QString() : QStringLiteral("New songs cannot be made here: %1.").arg(why));
    m_engineHint->setVisible(!engine);
}

bool SongMakerDialog::anyUnfinishedSelected() const
{
    for (const QListWidgetItem* item : m_songs->selectedItems()) {
        if (item->data(Qt::UserRole + 1).toBool())
            return true;
    }
    return false;
}

QMessageBox::StandardButton SongMakerDialog::ask(const QString& text, QMessageBox::StandardButtons buttons)
{
    // One question at a time: while one is open, other requests are refused
    // (Cancel/No), and what happened meanwhile is checked again afterwards.
    if (m_asking)
        return buttons & QMessageBox::Cancel ? QMessageBox::Cancel : QMessageBox::No;
    m_asking = true;
    const QMessageBox::StandardButton answer =
        m_context.ask ? m_context.ask(text, buttons)
                      : QMessageBox::question(this, QStringLiteral("Karaoke Song Maker"), text, buttons);
    m_asking = false;
    return answer;
}

bool SongMakerDialog::requestClose()
{
    if (m_job && page() == Page::Working) {
        if (ask(QStringLiteral("Stop making this song?"), QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes)
            return false;
        if (m_job && page() == Page::Working) {
            m_job->cancel();  // the program closing ends it; nothing is kept
            return true;
        }
        // It finished while the question was open: now it is under review.
    }
    return leaveReview();
}

void SongMakerDialog::deleteSelected()
{
    if (sendingSong()) {
        setStatus(QStringLiteral("Please wait a moment: a song is being sent to Frankie's laptop."));
        return;
    }
    const QList<QListWidgetItem*> items = m_songs->selectedItems();
    if (items.isEmpty())
        return;
    const QString text = items.size() == 1
                             ? QStringLiteral("Delete \"%1\"? A saved song goes to the Trash.").arg(items.first()->text())
                             : QStringLiteral("Delete these %1 songs? Saved songs go to the Trash.").arg(items.size());
    if (ask(text, QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes)
        return;
    QStringList problems;
    for (const QListWidgetItem* item : items) {
        const QFileInfo project(item->data(Qt::UserRole).toString());
        const QString folder = project.absolutePath();
        bool ok;
        if (item->data(Qt::UserRole + 1).toBool())
            ok = QDir(folder).removeRecursively();  // unfinished work: not a song yet
        else
            ok = QFile::moveToTrash(folder);
        if (!ok)
            problems << item->text();
    }
    refreshSongs();
    setStatus(problems.isEmpty() ? QStringLiteral("Deleted.")
                                 : QStringLiteral("Could not delete: %1").arg(problems.join(QStringLiteral(", "))),
              !problems.isEmpty());
}

QStringList SongMakerDialog::selectedProjects() const
{
    QStringList paths;
    for (const QListWidgetItem* item : m_songs->selectedItems())
        paths << item->data(Qt::UserRole).toString();
    return paths;
}

void SongMakerDialog::playSelected()
{
    const QStringList paths = selectedProjects();
    if (paths.size() != 1 || !m_context.preview)
        return;
    KaraokeProject project;
    QString error;
    if (!loadProject(paths.first(), &project, &error)) {
        setStatus(error, true);
        return;
    }
    if (!m_context.preview(QFileInfo(paths.first()).dir().filePath(playedMp3File(project))))
        setStatus(QStringLiteral("The song could not be played."), true);
}

void SongMakerDialog::editSelected()
{
    const QStringList paths = selectedProjects();
    if (paths.size() == 1)
        editSong(paths.first());
}

void SongMakerDialog::editSelectedDetails()
{
    if (sendingSong()) {
        setStatus(QStringLiteral("Please wait a moment: a song is being sent to Frankie's laptop."));
        return;
    }
    const QStringList paths = selectedProjects();
    if (paths.size() != 1 || anyUnfinishedSelected())
        return;
    KaraokeProject project;
    QString error;
    if (!loadProject(paths.first(), &project, &error)) {
        setStatus(error, true);
        return;
    }
    QString title = project.lyrics.title;
    QString artist = project.lyrics.artist;
    int originalKey = project.originalKey;
    if (!askDetails(&title, &artist, &originalKey))
        return;
    editSongDetails(paths.first(), title, artist, originalKey);
}

bool SongMakerDialog::askDetails(QString* title, QString* artist, int* originalKey)
{
    if (m_context.askDetails)
        return m_context.askDetails(title, artist, originalKey);
    QDialog dialog(this);
    dialog.setWindowTitle(QStringLiteral("Edit Song Details"));
    auto* form = new QFormLayout(&dialog);
    auto* titleEdit = new QLineEdit(*title, &dialog);
    titleEdit->setObjectName(QStringLiteral("songTitle"));
    auto* artistEdit = new QLineEdit(*artist, &dialog);
    artistEdit->setObjectName(QStringLiteral("songArtist"));
    titleEdit->setMinimumWidth(320);
    form->addRow(QStringLiteral("Title:"), titleEdit);
    form->addRow(QStringLiteral("Artist:"), artistEdit);
    auto* keyBox = originalKeyBox(&dialog, *originalKey);
    form->addRow(QStringLiteral("Original key:"), keyBox);
    auto* hint = label(QStringLiteral("A new title or artist renames the song's files to match. The words, timing "
                                      "and music stay exactly as they are."),
                       &dialog, QStringLiteral("settingsHint"));
    hint->setWordWrap(true);
    form->addRow(hint);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    form->addRow(buttons);
    const auto updateSave = [&] {
        buttons->button(QDialogButtonBox::Save)->setEnabled(!titleEdit->text().trimmed().isEmpty());
    };
    connect(titleEdit, &QLineEdit::textChanged, &dialog, updateSave);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    updateSave();
    if (dialog.exec() != QDialog::Accepted)
        return false;
    *title = titleEdit->text();
    *artist = artistEdit->text();
    *originalKey = keyBox->currentData().toInt();
    return true;
}

bool SongMakerDialog::editSongDetails(const QString& projectPath, const QString& title, const QString& artist,
                                      std::optional<int> originalKey)
{
    KaraokeProject project;
    QString error;
    if (!loadProject(projectPath, &project, &error)) {
        setStatus(error, true);
        return false;
    }
    const QString before = songName(project);
    // Open in the editor, or with changes not saved: those go first.
    // (Left without changes, a song is not open any more: m_projectPath
    // only names the last one opened.)
    if ((page() == Page::Review && !m_projectPath.isEmpty() && QFileInfo(m_projectPath) == QFileInfo(projectPath))
        || QFileInfo::exists(autosavePath(projectPath))) {
        setStatus(QStringLiteral("\"%1\" has changes that are not saved yet. Open it (Change Words and Timing), save "
                                 "or leave them, then edit its details.")
                      .arg(before),
                  true);
        return false;
    }
    int key = project.originalKey;  // (kept unless given)
    if (originalKey)
        key = music::MusicalKey::fromIndex(*originalKey) ? *originalKey : -1;
    const bool keyChanged = key != project.originalKey;
    if (title.simplified() == project.lyrics.title && artist.simplified() == project.lyrics.artist && !keyChanged
        && songFileBase(project.lyrics.artist, project.lyrics.title) == QFileInfo(projectPath).dir().dirName()) {
        setStatus(QStringLiteral("Nothing was changed."));
        return true;
    }
    // The main window lets go of the song's MP3 (it is moved).
    const QDir song = QFileInfo(projectPath).dir();
    if (m_context.releasePreview)
        m_context.releasePreview(song.filePath(playedMp3File(project)));
    setStatus(QStringLiteral("Changing the song's details…"));
    QApplication::setOverrideCursor(Qt::WaitCursor);
    SavedSong saved;
    const bool done = editSavedSongDetails(projectPath, SongDetails{title, artist, key}, &saved, &error);
    QApplication::restoreOverrideCursor();
    if (!done) {
        qCWarning(lcUi).noquote() << "Song Maker: details of" << projectPath << "not changed:" << error;
        setStatus(QStringLiteral("The details of \"%1\" could not be changed: %2.").arg(before, error), true);
        return false;
    }
    KaraokeProject now;
    loadProject(saved.projectPath, &now, nullptr);
    qCInfo(lcUi).noquote() << "Song Maker: details changed:" << projectPath << "->" << saved.projectPath;
    refreshSongs();
    for (int i = 0; i < m_songs->count(); ++i) {
        if (QFileInfo(m_songs->item(i)->data(Qt::UserRole).toString()) == QFileInfo(saved.projectPath)) {
            m_songs->setCurrentRow(i);
            break;
        }
    }
    const QString keyNow = now.originalKey >= 0 ? QStringLiteral("now %1").arg(originalKeyLabel(now.originalKey))
                                                : QStringLiteral("no longer set");
    QString status = songName(now) == before
        ? QStringLiteral("The original key of \"%1\" is %2.").arg(before, keyNow)
        : QStringLiteral("\"%1\" is now \"%2\".").arg(before, songName(now));
    if (songName(now) != before && keyChanged)
        status += QStringLiteral(" Its original key is %1.").arg(keyNow);
    if (!saved.note.isEmpty())
        status += QStringLiteral(" (It was %1.)").arg(saved.note);
    status += QStringLiteral(" If it was exported before, export it again to update Frankie's laptop.");
    setStatus(status);
    return true;
}

bool SongMakerDialog::editSong(const QString& projectPath)
{
    QString error;
    KaraokeProject project;
    if (!loadProject(projectPath, &project, &error)) {
        setStatus(error, true);
        return false;
    }
    m_project = project;
    m_dirty = false;
    m_recovered = false;
    m_baseMethod = project.instrumentalMethod;
    m_baseLevel = project.level;
    if (QFileInfo(projectPath).fileName() == QLatin1String("draft.fksproj")) {
        // An unfinished song: carried on where it was left.
        m_jobFolder = QFileInfo(projectPath).absolutePath();
        m_projectPath.clear();
        m_hintNote = QStringLiteral("An unfinished song: check the words and times, then save.");
        openEditor();
        fillLines();
        setStatus({});
        showPage(Page::Review);
        offerWordsHeardLater();
        return true;
    }
    m_projectPath = projectPath;
    m_jobFolder.clear();
    // Changes not saved when the program last closed (it stopped before
    // they could be) are offered back.
    const QString autosave = autosavePath(projectPath);
    if (QFileInfo::exists(autosave)) {
        KaraokeProject recovered;
        const bool newer = QFileInfo(autosave).lastModified() >= QFileInfo(projectPath).lastModified();
        if (newer && loadProject(autosave, &recovered, nullptr)
            && ask(QStringLiteral("This song has changes that were not saved (the program closed before they "
                                  "could be). Get them back?"),
                   QMessageBox::Yes | QMessageBox::No)
                   == QMessageBox::Yes) {
            m_project = recovered;
            m_recovered = true;
            m_dirty = true;
        } else {
            QFile::remove(autosave);
        }
    }
    showReview();
    return true;
}

void SongMakerDialog::exportSelected()
{
    exportSelectedSongs();
}

QString SongMakerDialog::exportSelectedSongs()
{
    const QStringList paths = selectedProjects();
    if (paths.isEmpty())
        return {};
    const QString folder = exportFolder();
    // The usual folder is made when first needed; a chosen one (perhaps on a
    // drive that is not plugged in) is never made here.
    if (folder == defaultExportFolder())
        QDir().mkpath(folder);
    QString summary;
    if (!QFileInfo(folder).isDir()) {
        summary = QStringLiteral("The export folder %1 cannot be found. If it is on a drive, plug the drive in; "
                                 "or choose another folder with Change Folder.")
                      .arg(QDir::toNativeSeparators(folder));
        setStatus(summary, true);
    } else {
        summary = exportTo(paths, folder);
    }
    tell(summary);
    return summary;
}

void SongMakerDialog::tell(const QString& text)
{
    if (m_context.ask)
        m_context.ask(text, QMessageBox::Ok);
    else
        QMessageBox::information(this, QStringLiteral("Export for Frankie's Laptop"), text);
}

QString SongMakerDialog::defaultExportFolder()
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::MusicLocation))
        .filePath(QStringLiteral("Frankies Karaoke Songs"));
}

namespace {
QString exportSettingsFile(const QString& dataFolder)
{
    return QDir(dataFolder).filePath(QStringLiteral("maker/export.json"));
}
} // namespace

namespace {
QByteArray readFile(const QString& path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// A folder as it really is (symbolic links followed), even when it is not
// there yet: its nearest existing parent's real path, and the rest.
QString realPath(const QString& path)
{
    QString rest;
    QFileInfo info(QDir::cleanPath(QFileInfo(path).absoluteFilePath()));
    while (!info.exists() && !info.isRoot()) {
        rest = rest.isEmpty() ? info.fileName() : info.fileName() + QLatin1Char('/') + rest;
        info = QFileInfo(info.path());
    }
    const QString real = info.canonicalFilePath().isEmpty() ? info.absoluteFilePath() : info.canonicalFilePath();
    return QDir::cleanPath(rest.isEmpty() ? real : real + QLatin1Char('/') + rest);
}
} // namespace

bool SongMakerDialog::isInsideProgramData(const QString& folder) const
{
    const QString programData = realPath(m_context.dataFolder);
    const QString chosen = realPath(folder);
    const Qt::CaseSensitivity cs = Qt::CaseInsensitive;  // (macOS and Windows)
    return chosen.compare(programData, cs) == 0 || chosen.startsWith(programData + QLatin1Char('/'), cs);
}

QString SongMakerDialog::exportFolder() const
{
    QFile file(exportSettingsFile(m_context.dataFolder));
    if (file.open(QIODevice::ReadOnly)) {
        const QString folder = QJsonDocument::fromJson(file.readAll()).object().value(QStringLiteral("folder")).toString();
        if (!folder.isEmpty() && QDir::isAbsolutePath(folder))
            return QDir::cleanPath(folder);
    }
    return defaultExportFolder();
}

bool SongMakerDialog::setExportFolder(const QString& folder)
{
    if (folder.isEmpty() || !QDir::isAbsolutePath(folder))
        return false;
    // Never into the program's own data (its songs, drafts and kept music).
    if (isInsideProgramData(folder))
        return false;
    const QString chosen = QDir::cleanPath(QFileInfo(folder).absoluteFilePath());
    QDir().mkpath(QFileInfo(exportSettingsFile(m_context.dataFolder)).path());
    QSaveFile file(exportSettingsFile(m_context.dataFolder));
    if (!file.open(QIODevice::WriteOnly))
        return false;
    file.write(QJsonDocument(QJsonObject{{QStringLiteral("folder"), chosen}}).toJson());
    if (!file.commit())
        return false;
    updateExportFolderLabel();
    return true;
}

void SongMakerDialog::updateExportFolderLabel()
{
    if (!m_exportFolderLabel)
        return;
    const QString folder = QDir::toNativeSeparators(exportFolder());
    m_exportFolderLabel->setText(QStringLiteral("Exported songs go to: %1").arg(folder));
    m_exportFolderLabel->setToolTip(folder);
}

void SongMakerDialog::changeExportFolder()
{
    const QString current = exportFolder();
    const QString start = QFileInfo(current).isDir() ? current
                                                     : QStandardPaths::writableLocation(QStandardPaths::MusicLocation);
    const QString chosen = QFileDialog::getExistingDirectory(this, QStringLiteral("Where should exported songs go?"), start);
    if (chosen.isEmpty())
        return;
    if (setExportFolder(chosen))
        setStatus(QStringLiteral("Exported songs will go to %1.").arg(QDir::toNativeSeparators(exportFolder())));
    else
        setStatus(QStringLiteral("That folder cannot be used for exported songs (it is part of the program's own "
                                 "storage, or it could not be remembered). Choose another."),
                  true);
}

void SongMakerDialog::showExportFolder()
{
    const QString folder = exportFolder();
    if (folder == defaultExportFolder())
        QDir().mkpath(folder);
    if (!QFileInfo(folder).isDir()) {
        setStatus(QStringLiteral("The export folder %1 cannot be found. If it is on a drive, plug the drive in.")
                      .arg(QDir::toNativeSeparators(folder)),
                  true);
        return;
    }
    QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
}

QString SongMakerDialog::exportTo(const QStringList& projectPaths, const QString& folder)
{
    if (isInsideProgramData(folder)) {
        const QString refused = QStringLiteral("Songs cannot be exported into the program's own storage. Choose "
                                               "another folder with Change Folder.");
        setStatus(refused, true);
        return refused;
    }
    QList<ExportSong> songs;
    QStringList names;
    QStringList problems;
    QStringList notes;
    for (const QString& path : projectPaths) {
        KaraokeProject project;
        QString error;
        if (!loadProject(path, &project, &error)) {
            problems << QStringLiteral("%1: %2").arg(QFileInfo(path).completeBaseName(), error);
            continue;
        }
        const QDir dir = QFileInfo(path).dir();
        // Exactly what Play plays: the chosen backing, after today's FKS
        // opening made from it (a song saved before has to be saved again).
        if (project.fksIntro && introMp3Needed(project, path, dir.filePath(project.instrumentalFile))) {
            problems << QStringLiteral("%1: its saved copy does not have the 5-second FKS opening yet. Open it "
                                       "(Change Words and Timing), click Save, then export it again.")
                            .arg(songName(project));
            continue;
        }
        const QString played = playedMp3File(project);
        const QString modern = dir.filePath(QFileInfo(played).completeBaseName() + QStringLiteral(".fkslyrics"));
        // ...and its length the chosen backing's plus the opening's (it is
        // made from that backing, and saved with its modern lyrics).
        const qint64 playedMs = mp3DurationMs(mp3Audio(readFile(dir.filePath(played))));
        const qint64 musicMs = mp3DurationMs(mp3Audio(readFile(dir.filePath(project.instrumentalFile))));
        const qint64 openingMs = project.fksIntro ? project.introMadeMs : 0;
        if (playedMs <= 0 || musicMs <= 0 || qAbs(playedMs - musicMs - openingMs) > 150
            || !QFileInfo::exists(modern)) {
            problems << QStringLiteral("%1: its saved files do not match each other. Open it (Change Words and "
                                       "Timing), click Save, then export it again.")
                            .arg(songName(project));
            continue;
        }
        if (!project.fksIntro)
            notes << QStringLiteral("%1: exported without the FKS opening (it is turned off for this song).")
                         .arg(songName(project));
        songs.append(ExportSong{dir.filePath(played), dir.filePath(project.lyricsFile), project.lyrics.title,
                                project.lyrics.artist, modern, QString::fromLatin1(project.sourceSha256.toHex()),
                                project.formerNames, songIdentity(project), originalKeyName(project)});
        names << songName(project);
    }

    // Songs exported here before and changed since: replaced only if wanted.
    ExportOptions options;
    const QList<int> changed = changedSinceExported(songs, folder);
    if (!changed.isEmpty()) {
        QStringList list;
        for (const int i : changed)
            list << QStringLiteral("  •  ") + names[i];
        const QMessageBox::StandardButton answer = ask(
            QStringLiteral("%1 exported to this folder before, and changed since:\n\n%2\n\n"
                           "Replace the exported copies with the new versions? The earlier copies are kept first, "
                           "in case they are wanted again.\n\n"
                           "No: those are left as they are (any other songs are still exported).")
                .arg(changed.size() == 1 ? QStringLiteral("This song was") : QStringLiteral("These songs were"),
                     list.join(QLatin1Char('\n'))),
            QMessageBox::Yes | QMessageBox::No);
        if (answer == QMessageBox::Yes) {
            options.replaceChanged = true;
            options.keepEarlierIn = QDir(m_context.dataFolder)
                                        .filePath(QStringLiteral("maker/replaced-exports/")
                                                  + QDateTime::currentDateTime().toString(
                                                      QStringLiteral("yyyy-MM-dd HH.mm.ss.zzz")));
        }
    }

    int written = 0;
    int updated = 0;
    int already = 0;
    int notReplaced = 0;
    const QList<ExportOutcome> outcomes = exportSongs(songs, folder, options);
    for (int i = 0; i < outcomes.size(); ++i) {
        const ExportOutcome& out = outcomes[i];
        switch (out.status) {
        case ExportOutcome::Status::Written: ++written; break;
        case ExportOutcome::Status::Updated: ++updated; break;
        case ExportOutcome::Status::AlreadyThere: ++already; break;
        case ExportOutcome::Status::NotReplaced: ++notReplaced; break;
        case ExportOutcome::Status::Failed: problems << QStringLiteral("%1: %2").arg(names[i], out.detail); break;
        }
        if ((out.status == ExportOutcome::Status::Written || out.status == ExportOutcome::Status::Updated)
            && !out.detail.isEmpty())
            notes << QStringLiteral("%1: %2").arg(names[i], out.detail);
    }
    // Copies exported here before under another name (a song given another
    // title or artist since): taken out only if wanted, a copy kept first.
    QStringList inUse;  // (where the songs are now: never old copies)
    for (const ExportOutcome& out : outcomes) {
        if (!out.mp3Path.isEmpty())
            inUse << QFileInfo(out.mp3Path).completeBaseName();
    }
    QList<QPair<int, QString>> oldNames;
    QStringList oldList;
    for (int i = 0; i < outcomes.size(); ++i) {
        const auto status = outcomes[i].status;
        if (status != ExportOutcome::Status::Written && status != ExportOutcome::Status::Updated
            && status != ExportOutcome::Status::AlreadyThere)
            continue;
        for (const QString& old : exportedUnderOtherNames(songs[i], folder, inUse)) {
            oldNames.append({i, old});
            oldList << QStringLiteral("  •  %1 (exported before as \"%2\")").arg(names[i], old);
        }
    }
    int takenOut = 0;
    QString oldKeptIn;
    if (!oldNames.isEmpty()) {
        const QMessageBox::StandardButton answer = ask(
            QStringLiteral("%1 exported to this folder before under another name:\n\n%2\n\n"
                           "Take the old copies out of the folder, so that each song is there once? They are kept "
                           "first, in case they are wanted again.\n\n"
                           "No: they are left as they are.")
                .arg(oldNames.size() == 1 ? QStringLiteral("This song was") : QStringLiteral("These songs were"),
                     oldList.join(QLatin1Char('\n'))),
            QMessageBox::Yes | QMessageBox::No);
        if (answer == QMessageBox::Yes) {
            oldKeptIn = !options.keepEarlierIn.isEmpty()
                            ? options.keepEarlierIn
                            : QDir(m_context.dataFolder)
                                  .filePath(QStringLiteral("maker/replaced-exports/")
                                            + QDateTime::currentDateTime().toString(
                                                QStringLiteral("yyyy-MM-dd HH.mm.ss.zzz")));
            for (const auto& [i, old] : std::as_const(oldNames)) {
                const QString problem = takeOutOldExport(songs[i], folder, old, oldKeptIn);
                if (problem.isEmpty())
                    ++takenOut;
                else
                    notes << problem;
            }
        } else {
            for (const auto& [i, old] : std::as_const(oldNames))
                notes << QStringLiteral("An earlier copy under the old name \"%1\" is still in the folder.").arg(old);
        }
    }
    QString summary = QStringLiteral("%1 song(s) exported to %2.")
                          .arg(written + updated)
                          .arg(QDir::toNativeSeparators(folder));
    if (updated)
        summary += QStringLiteral(" %1 of them replaced an earlier export (the earlier files are kept in %2).")
                       .arg(updated)
                       .arg(QDir::toNativeSeparators(options.keepEarlierIn));
    if (already)
        summary += QStringLiteral(" %1 were already there and were left as they are.").arg(already);
    if (notReplaced)
        summary += QStringLiteral(" %1 exported before and changed since were left as they are.").arg(notReplaced);
    if (takenOut)
        summary += QStringLiteral(" %1 old cop%2 under another name taken out of the folder (kept in %3).")
                       .arg(takenOut)
                       .arg(takenOut == 1 ? QStringLiteral("y") : QStringLiteral("ies"))
                       .arg(QDir::toNativeSeparators(oldKeptIn));
    if (written + updated)
        summary += QStringLiteral(" Every file was checked after copying.");
    if (!problems.isEmpty())
        summary += QStringLiteral("\n\nNot exported:\n") + problems.join(QLatin1Char('\n'));
    if (!notes.isEmpty())
        summary += QStringLiteral("\n\n") + notes.join(QLatin1Char('\n'));
    summary += QStringLiteral("\n\nEach song is three files: its MP3, its CD+G and its modern lyrics (.fkslyrics). "
                              "Copy them to Frankie's laptop, then refresh the library there.");
    setStatus(summary.section(QLatin1Char('\n'), 0, 0), !problems.isEmpty());
    qCInfo(lcUi).noquote() << "Song Maker export:" << summary;
    return summary;
}

// ---- A new song ----------------------------------------------------------------

QWidget* SongMakerDialog::buildNewPage()
{
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->addWidget(label(QStringLiteral("Make a New Song"), page, QStringLiteral("settingsSection")));
    auto* fileRow = new QHBoxLayout;
    m_fileLabel = label(QStringLiteral("No music chosen yet"), page);
    auto* choose = button(QStringLiteral("Choose Music…"), page);
    fileRow->addWidget(m_fileLabel, 1);
    fileRow->addWidget(choose);
    layout->addLayout(fileRow);
    layout->addWidget(label(QStringLiteral("The music file is only read; it is never changed."), page,
                            QStringLiteral("settingsHint")));
    auto* names = new QHBoxLayout;
    m_title = new QLineEdit(page);
    m_title->setPlaceholderText(QStringLiteral("Song title"));
    m_artist = new QLineEdit(page);
    m_artist->setPlaceholderText(QStringLiteral("Artist"));
    names->addWidget(m_title, 1);
    names->addWidget(m_artist, 1);
    // (On the same row: the page fits a laptop screen at 150 %.)
    m_newKey = originalKeyBox(page, -1);
    names->addWidget(label(QStringLiteral("Original key:"), page));
    names->addWidget(m_newKey);
    layout->addLayout(names);
    // The words: given by the user, kept exactly as given (spelling, order,
    // every repeat); the computer only finds when each one is sung.
    layout->addWidget(label(QStringLiteral("The Words"), page, QStringLiteral("settingsSection")));
    auto* wordsHint = label(QStringLiteral("Paste or type the words exactly as they are sung, one line of the song per "
                                       "line, with every repeat of a verse or chorus. They are kept exactly as you "
                                       "give them: the computer only finds when each word is sung, and asks you "
                                       "to check anything it is not sure of."),
                        page, QStringLiteral("settingsHint"));
    wordsHint->setWordWrap(true);
    layout->addWidget(wordsHint);
    m_lyricsText = new QPlainTextEdit(page);
    m_lyricsText->setPlaceholderText(QStringLiteral("One line of the song per line.\n[Chorus] on a line of its own "
                                                    "names the part that starts on the next line."));
    m_lyricsText->setAccessibleName(QStringLiteral("The words"));
    layout->addWidget(m_lyricsText, 1);
    auto* wordsRow = new QHBoxLayout;
    m_wordsFile = button(QStringLiteral("Words from a File…"), page);
    m_advancedButton = button(QStringLiteral("Advanced…"), page);
    m_advancedButton->setCheckable(true);
    wordsRow->addWidget(m_wordsFile);
    wordsRow->addStretch();
    wordsRow->addWidget(m_advancedButton);
    layout->addLayout(wordsRow);
    // Advanced (not needed when the words are given): the computer writes
    // them from what it hears. It can mishear or invent words.
    m_advanced = new QWidget(page);
    auto* advanced = new QVBoxLayout(m_advanced);
    advanced->setContentsMargins(0, 0, 0, 0);
    m_typed = new QRadioButton(QStringLiteral("Use the words I give (recommended)"), m_advanced);
    m_listen = new QRadioButton(QStringLiteral("Let the computer listen and write the words instead (it can mishear "
                                               "or invent words: check every line)"),
                                m_advanced);
    m_typed->setChecked(true);
    auto* group = new QButtonGroup(page);
    group->addButton(m_typed);
    group->addButton(m_listen);
    advanced->addWidget(m_typed);
    advanced->addWidget(m_listen);
    m_advanced->setVisible(false);
    layout->addWidget(m_advanced);
    // How the voice is taken out of the music: chosen by ear, and tried again
    // another way at any time after (Again > Make the Music Again).
    auto* methodRow = new QHBoxLayout;
    methodRow->addWidget(label(QStringLiteral("Remove the voice with:"), page));
    m_newMethod = new QComboBox(page);
    m_newMethod->setObjectName(QStringLiteral("newMusicMethod"));
    m_newMethod->setAccessibleName(QStringLiteral("How the voice is removed"));
    bool more = false;
    for (const MusicMethod& m : musicMethods()) {
        if (m.more && !more) {
            m_newMethod->insertSeparator(m_newMethod->count());
            more = true;
        }
        m_newMethod->addItem(m.more ? QStringLiteral("More Methods: ") + m.label : m.label, m.engineName);
    }
    m_newMethod->setToolTip(QStringLiteral("Combined suits most songs; Older Recordings (RoFormer) can suit older "
                                           "ones. These are only suggestions: once the song is made, Again > Make "
                                           "the Music Again tries another way, and you keep whichever sounds best."));
    methodRow->addWidget(m_newMethod);
    auto* methodHint = label(QStringLiteral("Only a suggestion: you can try another way later."), page,
                             QStringLiteral("settingsHint"));
    methodHint->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    methodRow->addWidget(methodHint, 1);
    layout->addLayout(methodRow);
    auto* row = new QHBoxLayout;
    auto* back = button(QStringLiteral("Back"), page);
    m_start = button(QStringLiteral("Make the Song"), page);
    row->addWidget(back);
    row->addStretch();
    row->addWidget(m_start);
    layout->addLayout(row);

    connect(choose, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(
            this, QStringLiteral("Choose the music"), QDir::homePath(),
            offeredMusicFormats() + QStringLiteral(";;All files (*)"));
        if (!path.isEmpty())
            setMusicFile(path);
    });
    connect(m_typed, &QRadioButton::toggled, m_lyricsText, &QWidget::setEnabled);
    connect(m_typed, &QRadioButton::toggled, m_wordsFile, &QWidget::setEnabled);
    connect(m_advancedButton, &QPushButton::toggled, this, [this](bool on) {
        m_advanced->setVisible(on);
        if (!on)
            m_typed->setChecked(true);  // hidden again: back to the words given
    });
    connect(m_wordsFile, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, QStringLiteral("Choose the words"), QDir::homePath(),
                                                          QStringLiteral("Text files (*.txt *.text);;All files (*)"));
        if (!path.isEmpty())
            loadWordsFile(path);
    });
    connect(back, &QPushButton::clicked, this, [this] { showPage(Page::Songs); });
    connect(m_start, &QPushButton::clicked, this, &SongMakerDialog::startMaking);
    return page;
}

bool SongMakerDialog::loadWordsFile(const QString& path)
{
    QFile file(path);
    constexpr qint64 kMaxWordsFile = 512 * 1024;  // far more than any song's words
    if (!file.open(QIODevice::ReadOnly) || file.size() > kMaxWordsFile) {
        setStatus(QStringLiteral("The words could not be read from %1.").arg(QFileInfo(path).fileName()), true);
        return false;
    }
    const QByteArray bytes = file.readAll();
    auto toUtf16 = QStringDecoder(QStringDecoder::Utf8);
    QString text = toUtf16(bytes);
    if (toUtf16.hasError())
        text = QString::fromLatin1(bytes);  // an older text file
    m_lyricsText->setPlainText(text);
    setStatus(QStringLiteral("The words from %1: check they are all there.").arg(QFileInfo(path).fileName()));
    return true;
}

void SongMakerDialog::setMusicFile(const QString& path)
{
    m_musicFile = path;
    m_fileLabel->setText(QFileInfo(path).fileName());
    if (m_title->text().isEmpty() && m_artist->text().isEmpty()) {
        QString title;
        QString artist;
        guessNames(path, &title, &artist);
        m_title->setText(title);
        m_artist->setText(artist);
    }
}

void SongMakerDialog::startMaking()
{
    if (m_musicFile.isEmpty() || !QFileInfo(m_musicFile).isFile()) {
        setStatus(QStringLiteral("Please choose the music first."), true);
        return;
    }
    if (m_title->text().trimmed().isEmpty()) {
        setStatus(QStringLiteral("Please give the song a title."), true);
        return;
    }
    if (m_typed->isChecked() && linesFromText(m_lyricsText->toPlainText()).isEmpty()) {
        setStatus(QStringLiteral("Please paste or type the words first."), true);
        return;
    }
    // Every audio part the conversions need, before anything starts (not
    // half-way through a song).
    if (const QStringList missing = missingAudioComponents(); !missing.isEmpty()) {
        qCWarning(lcUi).noquote() << "Song Maker: missing audio components:" << missing.join(QStringLiteral(", "));
        setStatus(QStringLiteral("This copy of the program is missing audio parts the Song Maker needs (%1). "
                                 "Please reinstall the program.")
                      .arg(missing.join(QStringLiteral(", "))),
                  true);
        return;
    }
    QString why;
    const auto setup = EngineSetup::load(EngineSetup::defaultFolder(m_context.dataFolder), &why);
    if (!setup) {
        setStatus(why, true);
        return;
    }
    // The way chosen. Combined, the usual choice, is made the first way by an
    // engine without the RoFormer weights (as always); any other way it
    // cannot make is said, not swapped for another.
    QString way = m_newMethod->currentData().toString();
    if (way == QLatin1String("ensemble") && setup->roformerModel.isEmpty())
        way = QStringLiteral("difference");
    if (!setup->canMake(way)) {
        setStatus(QStringLiteral("The Song Maker engine needs setting up again to make the music with %1 "
                                 "(packaging/maker/setup-maker-engine.sh). Choose another way, or set it up again.")
                      .arg(musicMethodLabel(way)),
                  true);
        return;
    }
    // The words as given now (nothing typed later reaches this song).
    m_computerWrites = m_listen->isChecked();
    m_suppliedWords = m_computerWrites ? QString() : m_lyricsText->toPlainText();
    m_jobFolder = QDir(workFolder()).filePath(QUuid::createUuid().toString(QUuid::WithoutBraces));
    m_job = new MakeJob(*setup, m_musicFile, m_jobFolder, this);
    m_job->setInstrumentalMethod(way);
    if (QDir().mkpath(m_jobFolder)) {
        QFile method(jobMethodFile(m_jobFolder));
        if (method.open(QIODevice::WriteOnly))
            method.write(projectMethod(m_job->instrumentalMethod()).toUtf8());
    }
    // The words given, so that where they were not heard can be listened to
    // again (only their times are ever taken).
    if (!m_computerWrites)
        m_job->setWordsToTime(linesFromText(m_suppliedWords));
    connect(m_job, &MakeJob::changed, this, &SongMakerDialog::onJobChanged);
    connect(m_job, &MakeJob::finished, this, &SongMakerDialog::onJobFinished);
    setStatus({});
    showPage(Page::Working);
    qCInfo(lcUi).noquote() << "Song Maker: making" << QFileInfo(m_musicFile).fileName();
    m_job->start();
}

// ---- Working -------------------------------------------------------------------

QWidget* SongMakerDialog::buildWorkingPage()
{
    auto* page = new QWidget(this);
    auto* layout = new QVBoxLayout(page);
    layout->addStretch();
    m_stage = label(QString(), page, QStringLiteral("settingsSection"));
    m_stage->setAlignment(Qt::AlignCenter);
    layout->addWidget(m_stage);
    m_progress = new QProgressBar(page);
    m_progress->setRange(0, 1000);
    m_progress->setTextVisible(false);
    layout->addWidget(m_progress);
    m_timeLeft = label(QString(), page, QStringLiteral("settingsHint"));
    m_timeLeft->setAlignment(Qt::AlignCenter);
    layout->addWidget(m_timeLeft);
    layout->addStretch();
    auto* row = new QHBoxLayout;
    m_cancel = button(QStringLiteral("Cancel"), page);
    row->addStretch();
    row->addWidget(m_cancel);
    layout->addLayout(row);
    connect(m_cancel, &QPushButton::clicked, this, [this] {
        if (m_job) {
            m_cancel->setEnabled(false);
            m_stage->setText(QStringLiteral("Stopping…"));
            m_job->cancel();
        }
    });
    return page;
}

void SongMakerDialog::onJobChanged()
{
    if (!m_job)
        return;
    m_cancel->setEnabled(true);
    m_stage->setText(m_job->stageText());
    m_progress->setValue(int(m_job->progress() * 1000));
    const int left = m_job->secondsLeft();
    m_timeLeft->setText(left < 0 ? QString()
                        : left < 60 ? QStringLiteral("Less than a minute left")
                                    : QStringLiteral("About %1 minutes left").arg((left + 59) / 60));
}

void SongMakerDialog::onJobFinished()
{
    MakeJob* job = m_job;
    if (!job)
        return;
    const MakeJob::Stage stage = job->stage();
    if (stage == MakeJob::Stage::Cancelled) {
        job->deleteLater();
        discardWork();
        setStatus(QStringLiteral("Cancelled. Nothing was kept."));
        showPage(Page::New);
        if (m_closeAfterCancel) {
            m_closeAfterCancel = false;
            QDialog::reject();
        }
        return;
    }
    if (stage == MakeJob::Stage::Failed) {
        const QString why = job->message();
        job->deleteLater();
        discardWork();
        setStatus(QStringLiteral("The song could not be made: %1").arg(why), true);
        showPage(Page::New);
        return;
    }
    // What was heard becomes the timing (or the words themselves).
    QFile heardFile(job->heardJson());
    QString error;
    QList<HeardWord> heard;
    if (heardFile.open(QIODevice::ReadOnly))
        heard = heardWordsFromWhisperJson(heardFile.readAll(), &error);
    if (!error.isEmpty())
        qCWarning(lcUi).noquote() << "Song Maker:" << error;
    // Parts where singing was missed the first time, listened to again.
    if (!m_computerWrites && error.isEmpty()) {
        int againParts = 0;
        QString againError;
        heard = withHeardAgain(heard, job->heardAgainJson(), &againParts, &againError);
        if (!againError.isEmpty())
            qCWarning(lcUi).noquote() << "Song Maker:" << againError;
        if (againParts > 0)
            qCInfo(lcUi).noquote() << "Song Maker: listened again to" << againParts << "part(s)";
    }
    m_project = KaraokeProject{};
    m_project.lyrics.title = m_title->text().trimmed();
    m_project.lyrics.artist = m_artist->text().trimmed();
    m_project.originalKey = m_newKey->currentData().toInt();
    m_project.lyrics.durationMs = job->durationMs();
    m_project.sourcePath = m_musicFile;
    m_project.sourceSize = QFileInfo(m_musicFile).size();
    m_project.sourceSha256 = fileSha256(m_musicFile);
    m_project.instrumentalMethod = projectMethod(job->instrumentalMethod());
    m_project.separationModel = separationModelFor(m_project.instrumentalMethod);
    m_project.created = QDateTime::currentDateTimeUtc();
    m_project.heard = heard.mid(0, kMaxProjectHeardWords);
    if (m_computerWrites) {
        m_project.lyrics.lines = draftLinesFromHeard(heard);
        tidyTimes(m_project.lyrics.lines, m_project.lyrics.durationMs);
        m_project.transcriptionModel = QStringLiteral("written by the computer (draft)");
        m_hintNote = QStringLiteral("The computer wrote these words: please check every line.");
    } else {
        const QList<LyricLine> supplied = linesFromText(m_suppliedWords);
        m_project.lyrics.lines = supplied;
        AlignmentReport report = alignLyrics(m_project.lyrics.lines, heard);
        tidyTimes(m_project.lyrics.lines, m_project.lyrics.durationMs);
        // Then timed to the singing itself, where that can be trusted.
        VoiceTimingReport voice;
        QString voiceError;
        const bool toVoice =
            timeFromVoiceFile(m_project.lyrics.lines, job->voiceTimingJson(), m_project.lyrics.durationMs, &voice, &voiceError);
        if (!voiceError.isEmpty())
            qCWarning(lcUi).noquote() << "Song Maker:" << voiceError;
        if (toVoice)
            qCInfo(lcUi).noquote() << "Song Maker: timed to the singing:" << voice.timed.size() << "line(s);"
                                   << voice.notSure.size() << "not sure;" << voice.agreed << "of" << voice.words
                                   << "word(s) heard at the same place;" << voice.wordsToCheck << "to check";
        // The words given are the song's words: only their times may have
        // been found. (Never expected; if it happened, nothing heard is used.)
        if (wordsOf(m_project.lyrics.lines) != wordsOf(supplied)) {
            qCWarning(lcUi) << "Song Maker: timing changed the words given; they are kept untimed";
            m_project.lyrics.lines = supplied;
        }
        report.uncertainLines.clear();
        for (int i = 0; i < m_project.lyrics.lines.size(); ++i) {
            if (m_project.lyrics.lines[i].startMs < 0)
                report.uncertainLines.append(i);
        }
        qCInfo(lcUi).noquote() << "Song Maker: timed" << m_project.lyrics.lines.size() - report.uncertainLines.size()
                               << "of" << m_project.lyrics.lines.size() << "line(s)";
        m_project.transcriptionModel =
            toVoice ? QStringLiteral("typed; timed to the singing") : QStringLiteral("typed; timed by listening");
        for (const int line : report.uncertainLines)
            m_project.uncertainLines << m_project.lyrics.lines[line].text();
        // What is still to do follows from the lines (updateTimingSummary).
        m_hintNote.clear();
        if (report.tooLong)
            m_hintNote = QStringLiteral("There are too many words to time by listening.");
        else if (report.coverage() < 0.5)
            m_hintNote = QStringLiteral("Only %1 % of the words could be heard, so the timing may be wrong: play "
                                        "the song and check every line.")
                             .arg(qRound(report.coverage() * 100));
    }
    // The beat (and where the voice is), found after the music was saved:
    // count-ins and instrumental breaks follow from it and the lyrics.
    readAnalysisFile(job->analysisJson(), &m_project.timing, &m_project.voiceHeard);
    m_project.level = readLevelFile(job->levelJson());
    updateAutomaticTiming(m_project);
    job->deleteLater();
    m_projectPath.clear();
    showReview();
    if (!error.isEmpty())
        setStatus(QStringLiteral("The words could not be timed automatically: %1. Type each line's time, "
                                 "or set the engine up again.").arg(error),
                  true);
    checkpoint();
}

void SongMakerDialog::offerWordsHeardLater()
{
    // Only an unfinished song made from typed words whose words heard could
    // not be read when it was made (before 11 Dec 2026 one early word could
    // make the whole transcription be refused).
    if (m_jobFolder.isEmpty() || !m_project.heard.isEmpty() || !m_editor->isOpen()
        || m_project.transcriptionModel.contains(QStringLiteral("written by the computer")))
        return;
    const QDir job(m_jobFolder);
    QFile file(job.filePath(QStringLiteral("heard.json")));
    if (!file.open(QIODevice::ReadOnly))
        return;
    QString error;
    QList<HeardWord> heard = heardWordsFromWhisperJson(file.readAll(), &error);
    if (!error.isEmpty() || heard.isEmpty())
        return;
    int againParts = 0;
    QString againError;
    heard = withHeardAgain(heard, job.filePath(QStringLiteral("heard-again.json")), &againParts, &againError);
    if (!againError.isEmpty())
        qCWarning(lcUi).noquote() << "Song Maker:" << againError;
    if (ask(QStringLiteral("When this song was made, the words heard in the singing could not be read, so its "
                           "timing was not checked against them. They can be read now.\n\n"
                           "Time the words again with them? Lines you changed or checked by hand are kept, and the "
                           "music is not made again. (Undo puts the timing back as it is now.)"),
            QMessageBox::Yes | QMessageBox::No)
        != QMessageBox::Yes)
        return;
    AlignmentReport report;
    VoiceTimingReport voice;
    bool toVoice = false;
    const QString voiceFile = job.filePath(QStringLiteral("voice-timing.json"));
    m_editor->edit(QStringLiteral("Time the words again (with the words heard)"), [&](KaraokeProject& p) {
        p.heard = heard.mid(0, kMaxProjectHeardWords);
        // As when the song was made: timed from what was heard, then to the
        // singing itself where that can be trusted; only the lines not set by
        // hand take the result, and only their times (never their words).
        QList<LyricLine> found = p.lyrics.lines;
        report = alignLyrics(found, heard);
        if (report.tooLong)
            return true;  // (what was heard is kept for later)
        tidyTimes(found, p.lyrics.durationMs);
        QString voiceError;
        toVoice = QFileInfo::exists(voiceFile) && timeFromVoiceFile(found, voiceFile, p.lyrics.durationMs, &voice, &voiceError);
        const QList<LyricLine> before = p.lyrics.lines;
        QList<bool> taken(before.size(), false);
        for (int l = 0; l < p.lyrics.lines.size(); ++l) {
            LyricLine& line = p.lyrics.lines[l];
            if (line.manual || found[l].startMs < 0 || found[l].endMs <= found[l].startMs
                || found[l].words.size() != line.words.size() || wordsOf({found[l]}) != wordsOf({line}))
                continue;
            line = found[l];
            taken[l] = true;
        }
        // A new timing that runs into a line's neighbour gives way (the line
        // keeps its timing as it is now), until every line fits.
        for (bool reverted = true; reverted;) {
            reverted = false;
            int previous = -1;
            for (int l = 0; l < p.lyrics.lines.size(); ++l) {
                if (p.lyrics.lines[l].startMs < 0)
                    continue;
                if (previous >= 0 && p.lyrics.lines[previous].endMs > p.lyrics.lines[l].startMs) {
                    const int giveWay = taken[l] ? l : taken[previous] ? previous : -1;
                    if (giveWay >= 0) {
                        p.lyrics.lines[giveWay] = before[giveWay];
                        taken[giveWay] = false;
                        reverted = true;
                        break;
                    }
                }
                previous = l;
            }
        }
        p.transcriptionModel = toVoice ? QStringLiteral("typed; timed to the singing")
                                       : QStringLiteral("typed; timed by listening");
        return true;
    });
    const int heardPercent = qRound(report.coverage() * 100);
    m_hintNote = report.tooLong ? QStringLiteral("There are too many words to time by listening.")
                 : report.coverage() < 0.5
                     ? QStringLiteral("Only %1 % of the words could be heard, so the timing may be wrong: play the "
                                      "song and check every line.")
                           .arg(heardPercent)
                     : QStringLiteral("An unfinished song: check the words and times, then save.");
    QString summary = QStringLiteral("The words were timed again with what was heard: %1 % of the words heard")
                          .arg(heardPercent);
    if (toVoice)
        summary += QStringLiteral("; %1 of %2 words heard where the singing puts them; %3 to check")
                       .arg(voice.agreed)
                       .arg(voice.words)
                       .arg(voice.wordsToCheck);
    summary += QStringLiteral(".");
    if (!againError.isEmpty())
        summary += QStringLiteral(" (The parts listened to again could not be read: %1.)").arg(againError);
    qCInfo(lcUi).noquote() << "Song Maker:" << summary;
    fillLines();
    // Kept on disk (as every change to an unfinished song is): if it could
    // not be, that is what the user is told.
    if (!checkpoint())
        return;
    setStatus(summary, !againError.isEmpty());
}

void SongMakerDialog::discardWork()
{
    stopRemaking();  // first: it may be writing inside the job folder
    stopTimingWords();
    releasePreview();
    removeWorkFolder(m_jobFolder);  // its own folder: a late retry touches nothing else
    m_jobFolder.clear();
}

void SongMakerDialog::releasePreview()
{
    if (!m_previewMp3.isEmpty() && m_context.releasePreview)
        m_context.releasePreview(m_previewMp3);
    m_previewMp3.clear();
    playbackChanged();
}

SongMakerDialog::PlayItState SongMakerDialog::previewState() const
{
    if (m_previewMp3.isEmpty() || !m_context.previewState)
        return PlayItState::NotPlaying;
    return m_context.previewState(m_previewMp3);
}

void SongMakerDialog::controlPreview(PlayItAction action)
{
    // Only the song Play It started: the main window checks it still has it.
    if (!m_previewMp3.isEmpty() && m_context.controlPreview)
        m_context.controlPreview(m_previewMp3, action);
    playbackChanged();
}

void SongMakerDialog::playbackChanged()
{
    if (!m_pausePreview)
        return;
    const PlayItState state = previewState();
    const bool active = state != PlayItState::NotPlaying;
    m_pausePreview->setText(state == PlayItState::Paused ? QStringLiteral("Resume") : QStringLiteral("Pause"));
    m_pausePreview->setEnabled(active);
    m_stopPreview->setEnabled(active);
    const QString again = QStringLiteral(" in the main window: Play It starts it again as it is now");
    m_previewButton->setToolTip(
        state == PlayItState::Playing  ? QStringLiteral("Playing") + again
        : state == PlayItState::Paused ? QStringLiteral("Paused") + again
                                       : QStringLiteral("Plays the song as it is now in the main window, as Frankie will see it"));
}

// Saving or leaving while the editor is still finding the beat would lose
// what it finds: saving waits; leaving asks first.
bool SongMakerDialog::stillFindingTheBeat(const QString& wanted)
{
    if (!m_editor || !m_editor->isOpen() || !m_editor->findingTheBeat())
        return false;
    if (wanted.isEmpty()) {
        setStatus(QStringLiteral("Still finding the beat: save again in a moment."), true);
        return true;
    }
    return ask(wanted, QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes;
}

// The same for timing words by listening.
bool SongMakerDialog::stillTimingWords(const QString& wanted)
{
    if (!timingWords())
        return false;
    if (wanted.isEmpty()) {
        setStatus(QStringLiteral("Still timing the words: save again when it has finished."), true);
        return true;
    }
    return ask(wanted, QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes;
}

// Again > Time the Words of ...: the separated singing is listened to around
// each line, from the start it has (kept exactly), and its words are timed to
// what is heard. Only the times of the words given change.
void SongMakerDialog::timeWords(const QList<int>& lines)
{
    if (timingWords() || lines.isEmpty() || !m_editor->isOpen())
        return;
    QString why;
    const auto setup = EngineSetup::load(EngineSetup::defaultFolder(m_context.dataFolder), &why);
    if (!setup) {
        setStatus(QStringLiteral("The words cannot be timed by listening: %1").arg(why), true);
        return;
    }
    if (m_voicePath.isEmpty() || !QFileInfo(m_voicePath).isFile()) {
        setStatus(QStringLiteral("This song does not keep its singing on its own, so its words cannot be timed by "
                                 "listening. Make the song again to time them."),
                  true);
        return;
    }
    const WordTimingPlan plan = wordTimingParts(m_project.lyrics, lines);
    if (plan.parts.isEmpty()) {
        setStatus(QStringLiteral("Those lines have no time yet: place each one first (Starts Here)."), true);
        return;
    }
    m_wordTimingPlan = plan;
    m_wordTimingBefore = m_project.lyrics.lines;
    // A folder of its own (never one waiting to be removed).
    m_wordTimingFolder = QDir(workFolder()).filePath(QStringLiteral("listening-")
                                                     + QUuid::createUuid().toString(QUuid::WithoutBraces));
    // The singing is the MP3 the song keeps: it plays a little late.
    const qint64 late = m_voicePath.endsWith(QLatin1String(".mp3"), Qt::CaseInsensitive) ? kMp3LyricsOffsetMs : 0;
    m_wordTimer = new PartListener(*setup, m_voicePath, plan.parts, m_wordTimingFolder, late, this);
    connect(m_wordTimer, &PartListener::changed, this, [this] {
        if (m_wordTimer && m_wordTimer->isRunning())
            setStatus(QStringLiteral("Listening to the singing to time the words… %1 %")
                          .arg(qRound(m_wordTimer->progress() * 100)));
    });
    connect(m_wordTimer, &PartListener::finished, this, &SongMakerDialog::onWordsTimed);
    m_editor->setTimingWords(true);
    qCInfo(lcUi).noquote() << "Song Maker: timing the words of" << plan.partsOfLine.size() << "line(s) in"
                           << plan.parts.size() << "part(s)";
    setStatus(QStringLiteral("Listening to the singing to time the words…"));
    m_wordTimer->start();
}

namespace {

// Everything about a line that is kept (a line checked, or changed in any
// way, while its words were being listened to is the user's: left alone).
bool sameLine(const LyricLine& a, const LyricLine& b)
{
    if (a.startMs != b.startMs || a.endMs != b.endMs || a.manual != b.manual
        || a.wordsTimedByListening != b.wordsTimedByListening || a.wordsSpread != b.wordsSpread
        || a.section != b.section
        || a.words.size() != b.words.size())
        return false;
    for (int w = 0; w < a.words.size(); ++w) {
        const TimedWord& x = a.words[w];
        const TimedWord& y = b.words[w];
        if (x.text != y.text || x.startMs != y.startMs || x.endMs != y.endMs || x.confidence != y.confidence)
            return false;
    }
    return true;
}

} // namespace

void SongMakerDialog::onWordsTimed()
{
    PartListener* listener = m_wordTimer;
    if (!listener)
        return;
    m_wordTimer = nullptr;
    listener->disconnect(this);
    listener->deleteLater();
    removeWorkFolder(m_wordTimingFolder);
    if (m_editor->isOpen())
        m_editor->setTimingWords(false);
    if (listener->wasCancelled() || !m_editor->isOpen()) {
        setStatus(QStringLiteral("Stopped timing the words: nothing was changed."));
        return;
    }
    if (!listener->error().isEmpty()) {
        setStatus(QStringLiteral("The words could not be timed: %1.").arg(listener->error()), true);
        return;
    }
    // Only lines left as they were while listening (anything changed since
    // is the user's, and kept).
    WordTimingPlan plan = m_wordTimingPlan;
    const auto& now = m_project.lyrics.lines;
    // Lines added, removed, split, joined or retyped meanwhile: the lines
    // asked for may no longer be where they were, so none is timed.
    if (now.size() != m_wordTimingBefore.size() || wordsOf(now) != wordsOf(m_wordTimingBefore)) {
        qCInfo(lcUi) << "Song Maker: the lines changed while their words were being timed; nothing applied";
        setStatus(QStringLiteral("The lines were changed while their words were being timed, so nothing was changed. "
                                 "Choose Again > Time the Words again if you want."),
                  true);
        return;
    }
    int changedMeanwhile = 0;
    for (auto it = plan.partsOfLine.begin(); it != plan.partsOfLine.end();) {
        const int l = it.key();
        if (l >= now.size() || !sameLine(now[l], m_wordTimingBefore[l])) {
            ++changedMeanwhile;
            it = plan.partsOfLine.erase(it);
        } else {
            ++it;
        }
    }
    WordTimingReport report;
    const bool done = !plan.partsOfLine.isEmpty() && m_editor->applyWordTiming(plan, listener->heardByPart(), &report);
    qCInfo(lcUi).noquote() << "Song Maker: words timed in" << report.timed.size() << "line(s);"
                           << report.notHeard.size() << "not heard;" << report.wordsToCheck << "of" << report.words
                           << "word(s) to check;" << changedMeanwhile << "changed meanwhile";
    QStringList parts;
    if (done)
        parts << QStringLiteral("The words of %1 line(s) were timed to the singing; every line kept the start you "
                                "gave it.")
                     .arg(report.timed.size());
    else
        parts << QStringLiteral("No words could be timed: nothing was changed.");
    if (!report.notHeard.isEmpty())
        parts << QStringLiteral("%1 line(s) could not be heard and were left as they were (line %2 first).")
                     .arg(report.notHeard.size())
                     .arg(report.notHeard.first() + 1);
    if (report.wordsToCheck > 0)
        parts << QStringLiteral("%1 word(s) may be a little off: they are marked to check.").arg(report.wordsToCheck);
    if (report.startsOff > 0)
        parts << QStringLiteral("%1 line(s) may start at a different time from the one given: play them to check.")
                     .arg(report.startsOff);
    if (changedMeanwhile > 0)
        parts << QStringLiteral("%1 line(s) changed while listening were left as you made them.").arg(changedMeanwhile);
    setStatus(parts.join(QLatin1Char(' ')), !done);
}

void SongMakerDialog::stopTimingWords()
{
    if (m_refiner) {
        VoiceTimer* refiner = m_refiner;
        m_refiner = nullptr;
        refiner->disconnect(this);
        delete refiner;  // stops the engine at once
        removeWorkFolder(m_refineFolder);
    }
    if (m_wordTimer) {
        PartListener* listener = m_wordTimer;
        m_wordTimer = nullptr;
        listener->disconnect(this);
        delete listener;  // stops the engine at once
        removeWorkFolder(m_wordTimingFolder);
    }
    if (m_editor && m_editor->isOpen())
        m_editor->setTimingWords(false);
}

// Again > Refine Timing Automatically: the engine's word timer times every
// typed word to the song's separated singing again (as when a song is made,
// see maker/VoiceTiming.h); what that would change is shown line by line
// next to the timing now, and only the lines ticked there change (one
// change: Undo puts everything back). Lines set by hand are not ticked
// unless asked; lines that could not be timed with confidence stay as they
// are. Nothing is saved: the song is saved only when Save is chosen.
void SongMakerDialog::refineTiming(const QList<int>& chosenLines)
{
    if (timingWords() || !m_editor->isOpen())
        return;
    QString why;
    const auto setup = EngineSetup::load(EngineSetup::defaultFolder(m_context.dataFolder), &why);
    if (!setup) {
        setStatus(QStringLiteral("The timing cannot be refined: %1").arg(why), true);
        return;
    }
    if (setup->alignScript.isEmpty()) {
        setStatus(QStringLiteral("The Song Maker engine on this computer cannot time words to the singing yet. Set "
                                 "the engine up again (with setup-maker-engine.sh) to refine the timing."),
                  true);
        return;
    }
    if (m_voicePath.isEmpty() || !QFileInfo(m_voicePath).isFile()) {
        setStatus(QStringLiteral("This song does not keep its singing on its own, so its timing cannot be refined. "
                                 "Make the song again to refine it."),
                  true);
        return;
    }
    if (m_project.lyrics.lines.isEmpty() || m_project.lyrics.durationMs <= 0) {
        setStatus(QStringLiteral("This song has no words to time."), true);
        return;
    }
    m_refineChosen = chosenLines;
    m_refineWords = wordsOf(m_project.lyrics.lines);
    m_refineFolder = QDir(workFolder()).filePath(QStringLiteral("refining-")
                                                 + QUuid::createUuid().toString(QUuid::WithoutBraces));
    // The singing is the MP3 the song keeps: it plays a little late.
    const qint64 late = m_voicePath.endsWith(QLatin1String(".mp3"), Qt::CaseInsensitive) ? kMp3LyricsOffsetMs : 0;
    m_refiner = new VoiceTimer(*setup, m_voicePath, m_project.lyrics.lines, m_project.lyrics.durationMs,
                               m_refineFolder, late, this);
    connect(m_refiner, &VoiceTimer::changed, this, [this] {
        if (m_refiner && m_refiner->isRunning())
            setStatus(QStringLiteral("Timing the words to the singing again… %1 %")
                          .arg(qRound(m_refiner->progress() * 100)));
    });
    connect(m_refiner, &VoiceTimer::finished, this, &SongMakerDialog::onTimingRefined);
    m_editor->setTimingWords(true);
    qCInfo(lcUi).noquote() << "Song Maker: refining the timing of" << m_project.lyrics.lines.size() << "line(s);"
                           << chosenLines.size() << "chosen";
    setStatus(QStringLiteral("Timing the words to the singing again…"));
    m_refiner->start();
}

void SongMakerDialog::onTimingRefined()
{
    VoiceTimer* refiner = m_refiner;
    if (!refiner)
        return;
    m_refiner = nullptr;
    refiner->disconnect(this);
    refiner->deleteLater();
    removeWorkFolder(m_refineFolder);
    if (m_editor->isOpen())
        m_editor->setTimingWords(false);
    if (refiner->wasCancelled() || !m_editor->isOpen()) {
        setStatus(QStringLiteral("Stopped refining the timing: nothing was changed."));
        return;
    }
    if (!refiner->error().isEmpty()) {
        setStatus(QStringLiteral("The timing could not be refined: %1. Nothing was changed.").arg(refiner->error()),
                  true);
        return;
    }
    // The voice timing belongs to the words as they were when asked: lines
    // added, removed or retyped meanwhile and it no longer fits.
    if (wordsOf(m_project.lyrics.lines) != m_refineWords) {
        qCInfo(lcUi) << "Song Maker: the words changed while the timing was being refined; nothing applied";
        setStatus(QStringLiteral("The words were changed while the timing was being refined, so nothing was changed. "
                                 "Choose Again > Refine Timing Automatically again if you want."),
                  true);
        return;
    }
    // Worked out from the timing as it is now (anything changed meanwhile
    // is compared too).
    const QList<RefinedLine> proposal = refinedTiming(m_project.lyrics, m_project.heard, refiner->timing());
    int better = 0;
    int handSet = 0;
    int notSure = 0;
    for (const RefinedLine& r : proposal) {
        better += r.kind == RefinedLine::Kind::Better;
        handSet += r.kind == RefinedLine::Kind::HandSet;
        notSure += r.kind == RefinedLine::Kind::NotSure;
    }
    qCInfo(lcUi).noquote() << "Song Maker: refined timing:" << better << "better," << handSet << "set by hand,"
                           << notSure << "not sure, of" << proposal.size();
    if (better == 0 && handSet == 0) {
        setStatus(notSure > 0 ? QStringLiteral("No better timing was found (%1 line(s) could not be timed with "
                                               "confidence and were left as they are): nothing was changed.")
                                    .arg(notSure)
                              : QStringLiteral("The timing is already right: nothing was changed."));
        return;
    }
    RefineTimingDialog review(proposal, m_refineChosen, this);
    m_asking = true;  // no other question while it is open
    const bool use = m_context.reviewRefinement ? m_context.reviewRefinement(review)
                                                : review.exec() == QDialog::Accepted;
    m_asking = false;
    if (!use || review.tickedCount() == 0 || !m_editor->isOpen()) {
        setStatus(QStringLiteral("The timing was kept as it is: nothing was changed."));
        return;
    }
    if (wordsOf(m_project.lyrics.lines) != m_refineWords) {
        setStatus(QStringLiteral("The words were changed meanwhile, so nothing was changed."), true);
        return;
    }
    int changed = 0;
    int givenWay = 0;
    const bool done = m_editor->applyRefinedTiming(review.proposal(), &changed, &givenWay);
    qCInfo(lcUi).noquote() << "Song Maker: refined timing applied to" << changed << "line(s);" << givenWay
                           << "gave way";
    QStringList parts;
    parts << (done ? QStringLiteral("The timing of %1 line(s) was refined (Undo puts it back; nothing is saved until "
                                    "you choose Save).")
                         .arg(changed)
                   : QStringLiteral("Nothing was changed."));
    if (givenWay > 0)
        parts << QStringLiteral("%1 line(s) kept their timing so as not to run into a line kept as it is.")
                     .arg(givenWay);
    if (notSure > 0)
        parts << QStringLiteral("%1 line(s) could not be timed with confidence: play them to check.").arg(notSure);
    setStatus(parts.join(QLatin1Char(' ')), !done);
}

void SongMakerDialog::updateTimingSummary()
{
    if (!m_reviewHint)
        return;
    const TimingSummary s = timingSummary(m_project);
    QStringList parts;
    if (!m_hintNote.isEmpty())
        parts << m_hintNote;
    if (s.lines > 0) {
        if (s.untimed > 0)
            parts << QStringLiteral("%1 of %2 lines have a time; %3 still need one: press Starts Here as each is "
                                    "sung (or type its time), then choose Again > Time the Words of the Lines Placed "
                                    "by Hand.")
                         .arg(s.timed)
                         .arg(s.lines)
                         .arg(s.untimed);
        else if (s.spreadOnly > 0)
            parts << QStringLiteral("All %1 lines have a time. The words of %2 line(s) placed by hand are only "
                                    "spread out evenly: choose Again > Time the Words of the Lines Placed by Hand.")
                         .arg(s.lines)
                         .arg(s.spreadOnly);
        else if (s.wordsToCheck > 0)
            parts << QStringLiteral("All %1 lines have a time; %2 word(s) timed by listening are marked to check.")
                         .arg(s.lines)
                         .arg(s.wordsToCheck);
        else
            parts << QStringLiteral("All %1 lines have a time. Play the song to check it.").arg(s.lines);
        if (s.placedByHand > 0)
            parts << QStringLiteral("The %1 line(s) you placed or changed keep the times you gave them.")
                         .arg(s.placedByHand);
    }
    m_reviewHint->setText(parts.join(QLatin1Char(' ')));
    const int line = s.firstUntimed >= 0 ? s.firstUntimed : s.firstToCheck;
    m_goToCheck->setVisible(line >= 0);
    m_goToCheck->setText(s.firstUntimed >= 0 ? QStringLiteral("First Line Without a Time")
                                             : QStringLiteral("First Line to Check"));
    m_goToCheck->setToolTip(s.firstUntimed >= 0 ? QStringLiteral("Go to the first line that has no time yet")
                                                : QStringLiteral("Go to the first line whose word times are to check"));
}

void SongMakerDialog::goToLineToCheck()
{
    const TimingSummary s = timingSummary(m_project);
    const int line = s.firstUntimed >= 0 ? s.firstUntimed : s.firstToCheck;
    if (line < 0 || !m_editor->isOpen())
        return;
    m_lines->clearSelection();
    m_editor->setCurrentLine(line);
    if (QTableWidgetItem* item = m_lines->item(line, 0))
        m_lines->scrollToItem(item, QAbstractItemView::PositionAtCenter);
}

// ---- Review --------------------------------------------------------------------

QWidget* SongMakerDialog::buildReviewPage()
{
    // Scrolls when the screen is too small for all of it.
    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* page = new QWidget(scroll);
    scroll->setWidget(page);
    auto* layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    // The heading's line also holds the FKS opening choice (the row of
    // buttons below has no width to spare on a laptop at 150 %).
    auto* heading = new QHBoxLayout;
    heading->addWidget(label(QStringLiteral("Words and Timing"), page, QStringLiteral("settingsSection")));
    heading->addStretch();
    layout->addLayout(heading);
    m_reviewHint = label(QString(), page, QStringLiteral("settingsHint"));
    layout->addWidget(m_reviewHint);
    m_editor = new SongEditor(page);
    theme::setMinimumHeight(m_editor, 330);
    m_lines = m_editor->lineTable();
    layout->addWidget(m_editor, 1);
    m_autosave = new QTimer(this);
    m_autosave->setSingleShot(true);
    m_autosave->setInterval(2000);
    connect(m_autosave, &QTimer::timeout, this, &SongMakerDialog::autosaveNow);
    connect(m_editor, &SongEditor::edited, this, [this] {
        // The music follows the project (made again, or undone back).
        m_editor->setInstrumental(currentInstrumental());
        fillLines();
        changed();
    });
    connect(m_editor, &SongEditor::remakeMusicRequested, this, &SongMakerDialog::remakeMusic);
    m_editor->setMusicReady([this](const QString& method) {
        return !instrumentalFor(projectMethod(method)).isEmpty();
    });
    connect(m_editor, &SongEditor::timeWordsRequested, this, &SongMakerDialog::timeWords);
    connect(m_editor, &SongEditor::refineTimingRequested, this, &SongMakerDialog::refineTiming);
    // After the undo history has moved (an edit, undo or redo).
    connect(m_editor->undoStack(), &QUndoStack::indexChanged, this, &SongMakerDialog::savedSongChanged);
    connect(m_editor, &SongEditor::message, this, [this](const QString& text, bool problem) { setStatus(text, problem); });
    auto* row = new QHBoxLayout;
    m_reviewBack = button(QStringLiteral("Back"), page);
    auto* back = m_reviewBack;
    m_goToCheck = button(QStringLiteral("Go to the First Line to Check"), page);
    m_goToCheck->setObjectName(QStringLiteral("goToCheck"));
    connect(m_goToCheck, &QPushButton::clicked, this, &SongMakerDialog::goToLineToCheck);
    // Short names: with Finish & Push the row has little width to spare on a
    // 1366-wide laptop at 150 % (Windows CI); the step is in the tooltip.
    m_earlier = button(QStringLiteral("Earlier"), page);
    m_earlier->setToolTip(QStringLiteral("Move the selected line(s) 0.2 seconds earlier"));
    m_later = button(QStringLiteral("Later"), page);
    m_later->setToolTip(QStringLiteral("Move the selected line(s) 0.2 seconds later"));
    m_previewButton = button(QStringLiteral("Play It"), page);
    m_pausePreview = button(QStringLiteral("Pause"), page);
    m_pausePreview->setObjectName(QStringLiteral("pausePreview"));
    m_stopPreview = button(QStringLiteral("Stop Playing"), page);
    m_stopPreview->setObjectName(QStringLiteral("stopPreview"));
    m_save = button(QStringLiteral("Finish"), page);
    m_save->setToolTip(QStringLiteral("Save the song in My Karaoke Songs"));
    m_finishPush = button(QStringLiteral("Finish & Push"), page);
    m_finishPush->setToolTip(QStringLiteral("Save the song, then send it to Frankie's laptop"));
    m_finishPush->setVisible(m_context.sharing != nullptr);
    m_opening = new QCheckBox(QStringLiteral("Start with the FKS opening"), page);
    m_opening->setObjectName(QStringLiteral("fksOpening"));
    heading->addWidget(m_opening);
    m_opening->setToolTip(QStringLiteral(
        "The song starts with %1 seconds of the Frankie's Karaoke Studio opening (the logo, then the music). "
        "The lyrics are moved to match when the song is saved; the times here stay those of the music.")
                              .arg(lyrics::kFksIntroMs / 1000.0));
    row->addWidget(back);
    row->addWidget(m_goToCheck);
    row->addStretch();
    row->addWidget(m_earlier);
    row->addWidget(m_later);
    // Playing the song in the main window, and its own controls here.
    row->addSpacing(theme::px(12));
    row->addWidget(m_previewButton);
    row->addWidget(m_pausePreview);
    row->addWidget(m_stopPreview);
    row->addSpacing(theme::px(12));
    row->addWidget(m_save);
    row->addWidget(m_finishPush);
    layout->addLayout(row);
    connect(m_opening, &QCheckBox::toggled, this, [this](bool on) {
        if (m_filling || !m_editor->isOpen() || m_project.fksIntro == on)
            return;
        m_editor->edit(on ? QStringLiteral("Start with the FKS opening") : QStringLiteral("No FKS opening"),
                       [on](KaraokeProject& p) {
                           p.fksIntro = on;
                           return true;
                       });
    });
    connect(m_editor->undoStack(), &QUndoStack::indexChanged, this, &SongMakerDialog::syncOpeningChoice);

    connect(m_lines, &QTableWidget::cellChanged, this, &SongMakerDialog::onLineEdited);
    connect(m_earlier, &QPushButton::clicked, this, [this] { shiftSelected(-200); });
    connect(m_later, &QPushButton::clicked, this, [this] { shiftSelected(200); });
    connect(m_previewButton, &QPushButton::clicked, this, &SongMakerDialog::previewCurrent);
    connect(m_pausePreview, &QPushButton::clicked, this, [this] {
        controlPreview(previewState() == PlayItState::Paused ? PlayItAction::Resume : PlayItAction::Pause);
    });
    connect(m_stopPreview, &QPushButton::clicked, this, [this] { controlPreview(PlayItAction::Stop); });
    playbackChanged();
    connect(m_save, &QPushButton::clicked, this, [this] {
        m_pushAfterSave = false;
        saveCurrent();
    });
    connect(m_finishPush, &QPushButton::clicked, this, [this] {
        m_pushAfterSave = true;
        saveCurrent();
    });
    connect(back, &QPushButton::clicked, this, [this] {
        if (leaveReview())
            showPage(Page::Songs);
    });
    return scroll;
}

void SongMakerDialog::openEditor()
{
    stopRemaking();
    m_keptChecked.clear();
    if (m_jobFolder.isEmpty()) {
        const QDir song = QFileInfo(m_projectPath).dir();
        m_baseInstrumental = song.filePath(m_project.instrumentalFile);
        m_voicePath = m_project.voiceFile.isEmpty() ? QString() : song.filePath(m_project.voiceFile);
    } else {
        // A new (or unfinished) song: the music as the engine first made it.
        QFile method(jobMethodFile(m_jobFolder));
        m_baseMethod = method.open(QIODevice::ReadOnly) ? projectMethod(QString::fromUtf8(method.readAll().trimmed()))
                                                        : QString();
        m_baseInstrumental = QDir(m_jobFolder).filePath(QStringLiteral("instrumental.mp3"));
        m_baseLevel = readLevelFile(QDir(m_jobFolder).filePath(QStringLiteral("level.json")));
        m_voicePath = QDir(m_jobFolder).filePath(QStringLiteral("voice.mp3"));
    }
    // Music made again and not kept (the program stopped, and its work was
    // tidied away): the song's own music again.
    if (instrumentalFor(m_project.instrumentalMethod).isEmpty()) {
        m_project.instrumentalMethod = m_baseMethod;
        m_project.level = m_baseLevel;
    }
    m_editor->open(&m_project, currentInstrumental(), m_project.sourcePath, m_voicePath);
    syncOpeningChoice();
}

QString SongMakerDialog::remakeRoot() const
{
    // Beside a new song's work (kept with it); for a saved song, in the
    // work area under a name of its own (gone when the song is left).
    return !m_jobFolder.isEmpty()
                             ? m_jobFolder
                             : QDir(workFolder()).filePath(
                                   QStringLiteral("remake-")
                                   + QString::fromLatin1(QCryptographicHash::hash(
                                                             QFileInfo(m_projectPath).absoluteFilePath().toUtf8(),
                                                             QCryptographicHash::Sha1)
                                                             .toHex()));
}

QString SongMakerDialog::remakeFolder(const QString& method) const
{
    return QDir(remakeRoot()).filePath(QStringLiteral("music-") + (method.isEmpty() ? QStringLiteral("difference") : method));
}

QString SongMakerDialog::instrumentalFor(const QString& method) const
{
    if (method == m_baseMethod)
        return m_baseInstrumental;
    const QString path = QDir(remakeFolder(method)).filePath(QStringLiteral("instrumental.mp3"));
    if (QFileInfo::exists(path))
        return path;
    // Made before, in another session, and kept: checked in full when first
    // found (and again before it is chosen or saved: keptNow), looked for
    // again whenever it is not there.
    const QString known = m_keptChecked.value(method);
    if (!known.isEmpty() && QFileInfo::exists(known))
        return known;
    const QString found = keptMusic(m_context.dataFolder, m_project.sourceSha256, method);
    if (found.isEmpty())
        m_keptChecked.remove(method);
    else
        m_keptChecked.insert(method, found);
    return found;
}

QString SongMakerDialog::keptNow(const QString& method) const
{
    m_keptChecked.remove(method);
    return instrumentalFor(method);
}

QString SongMakerDialog::currentInstrumental() const
{
    const QString path = instrumentalFor(m_project.instrumentalMethod);
    return path.isEmpty() ? m_baseInstrumental : path;
}

void SongMakerDialog::stopRemaking()
{
    if (!m_remakeJob)
        return;
    MakeJob* job = m_remakeJob;
    m_remakeJob = nullptr;
    job->disconnect(this);
    // Ended now, not later: the job waits for its conversion and ends its
    // process, so nothing writes into its folder after this, and what it
    // left half made (an MP3 cut short) is not taken for finished music.
    // That takes a moment at most (the process is killed): a busy pointer
    // meanwhile, rather than a window that seems stuck.
    QApplication::setOverrideCursor(Qt::WaitCursor);
    delete job;
    QApplication::restoreOverrideCursor();
    QDir(m_remakingFolder).removeRecursively();
    m_remakingFolder.clear();
}

void SongMakerDialog::useMethod(const QString& method, const SoundLevel& level)
{
    m_editor->edit(QStringLiteral("Use the music made ") + methodWords(method),
                   [&](KaraokeProject& p) {
                       p.instrumentalMethod = method;
                       p.level = level;
                       // Other music: what was said of the sound is asked again.
                       p.checked.removeAll(QStringLiteral("sound"));
                       p.separationModel = separationModelFor(method);
                       return true;
                   });
}

void SongMakerDialog::remakeMusic(const QString& wanted)
{
    if (!m_editor->isOpen())
        return;
    if (m_remakeJob) {
        setStatus(QStringLiteral("The music is already being made again."));
        return;
    }
    const QString other = projectMethod(wanted);
    if (other == m_project.instrumentalMethod) {
        setStatus(QStringLiteral("This music is already made %1.").arg(methodWords(other)));
        return;
    }
    // Made already: just listened to (and undoable like any change).
    if (const QString made = keptNow(other); !made.isEmpty()) {
        useMethod(other, other == m_baseMethod
                             ? m_baseLevel
                             : readLevelFile(QFileInfo(made).dir().filePath(QStringLiteral("level.json"))));
        setStatus(QStringLiteral("Now the music made %1.").arg(methodWords(other)));
        return;
    }
    const QString source = m_project.sourcePath;
    if (source.isEmpty() || !QFileInfo::exists(source)) {
        setStatus(QStringLiteral("The original recording is not where it was (%1), so the music cannot be made again.")
                      .arg(source),
                  true);
        return;
    }
    if (!m_project.sourceSha256.isEmpty() && fileSha256(source) != m_project.sourceSha256) {
        setStatus(QStringLiteral("The original recording has changed since the song was made, so the music cannot "
                                 "be made again from it."),
                  true);
        return;
    }
    if (const QStringList missing = missingAudioComponents(); !missing.isEmpty()) {
        setStatus(QStringLiteral("This copy of the program is missing audio parts the Song Maker needs (%1).")
                      .arg(missing.join(QStringLiteral(", "))),
                  true);
        return;
    }
    QString why;
    const auto setup = EngineSetup::load(EngineSetup::defaultFolder(m_context.dataFolder), &why);
    if (!setup) {
        setStatus(why, true);
        return;
    }
    if (!setup->canMake(other)) {
        setStatus(QStringLiteral("The Song Maker engine needs setting up again to make the music with %1 "
                                 "(packaging/maker/setup-maker-engine.sh).")
                      .arg(musicMethodLabel(other)),
                  true);
        return;
    }
    const QString folder = remakeFolder(other);
    QDir(folder).removeRecursively();
    if (!QDir().mkpath(folder)) {
        setStatus(QStringLiteral("There is no room to make the music again."), true);
        return;
    }
    auto* job = new MakeJob(*setup, source, folder, this);
    job->setInstrumentalMethod(other.isEmpty() ? QStringLiteral("difference") : other, true);
    m_remakeJob = job;
    m_remakingFolder = folder;
    connect(job, &MakeJob::changed, this, [this, job] {
        if (job == m_remakeJob && job->stage() != MakeJob::Stage::Done)
            setStatus(QStringLiteral("Making the music again (%1 %): you can carry on checking.")
                          .arg(qRound(job->progress() * 100)));
    });
    connect(job, &MakeJob::finished, this, [this, job, folder, other] {
        if (job != m_remakeJob)
            return;
        m_remakeJob = nullptr;
        m_remakingFolder.clear();
        job->deleteLater();
        if (job->stage() != MakeJob::Stage::Done) {
            QDir(folder).removeRecursively();
            if (job->stage() == MakeJob::Stage::Failed)
                setStatus(QStringLiteral("The music could not be made again: %1").arg(job->message()), true);
            return;
        }
        // Only the music is kept: here while the song is open, and in the
        // program's kept music, to be chosen again at once another time.
        QDir(QDir(folder).filePath(QStringLiteral("sep"))).removeRecursively();
        QFile::remove(QDir(folder).filePath(QStringLiteral("mix.wav")));
        QString why;
        if (!keepMusic(m_context.dataFolder, m_project.sourceSha256, other,
                       QDir(folder).filePath(QStringLiteral("instrumental.mp3")), readLevelFile(job->levelJson()), &why))
            qCWarning(lcUi).noquote() << "Song Maker: the music made again could not be kept:" << why;
        m_keptChecked.remove(other);
        if (!m_editor->isOpen())
            return;
        useMethod(other, readLevelFile(job->levelJson()));
        setStatus(QStringLiteral("The music was made again %1: listen to it. Undo goes back to the music "
                                 "before.")
                      .arg(methodWords(other)));
    });
    qCInfo(lcUi).noquote() << "Song Maker: making the music again"
                           << (other.isEmpty() ? QStringLiteral("difference") : other);
    job->start();
}

QString SongMakerDialog::autosavePath(const QString& projectPath) const
{
    const QByteArray key = QCryptographicHash::hash(QFileInfo(projectPath).absoluteFilePath().toUtf8(),
                                                    QCryptographicHash::Sha1)
                               .toHex();
    return QDir(workFolder()).filePath(QStringLiteral("autosave/%1.fksproj").arg(QString::fromLatin1(key)));
}

void SongMakerDialog::autosaveNow()
{
    m_autosave->stop();
    if (m_projectPath.isEmpty() || !m_dirty)
        return;
    const QString path = autosavePath(m_projectPath);
    QString error;
    if (!QDir().mkpath(QFileInfo(path).absolutePath()) || !saveProject(m_project, path, &error))
        qCWarning(lcUi).noquote() << "Song Maker: unsaved changes could not be kept:" << error;
}

void SongMakerDialog::removeAutosave()
{
    m_autosave->stop();
    if (!m_projectPath.isEmpty())
        QFile::remove(autosavePath(m_projectPath));
}

void SongMakerDialog::showReview()
{
    if (!m_projectPath.isEmpty())
        m_hintNote.clear();  // a saved song: only where its timing stands
    openEditor();
    fillLines();
    setStatus({});
    showPage(Page::Review);
}

void SongMakerDialog::fillLines()
{
    m_filling = true;
    const auto& lines = m_project.lyrics.lines;
    m_lines->setRowCount(int(lines.size()));
    for (int i = 0; i < lines.size(); ++i) {
        auto* time = new QTableWidgetItem(clock(lines[i].startMs));
        auto* words = new QTableWidgetItem(lines[i].text());
        m_lines->setItem(i, 0, time);
        m_lines->setItem(i, 1, words);
    }
    m_editor->markLines();  // what to check
    m_filling = false;
    updateTimingSummary();
    if (m_editor->currentLine() >= 0)
        m_editor->setCurrentLine(m_editor->currentLine());
}

void SongMakerDialog::onLineEdited(int row, int column)
{
    if (m_filling || row < 0 || row >= m_project.lyrics.lines.size())
        return;
    const QString text = m_lines->item(row, column)->text();
    if (column == 1) {
        if (!m_editor->edit(QStringLiteral("Change the words"),
                            [&](KaraokeProject& p) { return setLineText(p.lyrics, row, text); }))
            fillLines();
        return;
    }
    const qint64 start = parseClock(text);
    if (start < 0 || start >= m_project.lyrics.durationMs) {
        setStatus(QStringLiteral("Please type a time like 1:23.4"), true);
        fillLines();
        return;
    }
    const bool changed = m_editor->edit(QStringLiteral("Change when a line starts"), [&](KaraokeProject& p) {
        const QString words = p.lyrics.lines[row].text();
        const bool timed = p.lyrics.lines[row].startMs >= 0;
        if (!(timed ? moveLine(p.lyrics, row, start) : placeLine(p.lyrics, row, start)))
            return false;
        p.uncertainLines.removeAll(words);
        return true;
    });
    if (!changed) {
        setStatus(QStringLiteral("There is no room for the line there: move the lines around it first."), true);
        fillLines();
        return;
    }
    setStatus({});
}

void SongMakerDialog::shiftSelected(qint64 deltaMs)
{
    QList<int> rows;
    for (const QModelIndex& index : m_lines->selectionModel()->selectedRows())
        rows.append(index.row());
    std::sort(rows.begin(), rows.end());
    if (deltaMs > 0)
        std::reverse(rows.begin(), rows.end());  // the last first, so they do not block each other
    m_editor->edit(deltaMs < 0 ? QStringLiteral("Lines earlier") : QStringLiteral("Lines later"),
                   [&](KaraokeProject& p) {
                       bool moved = false;
                       for (const int row : rows) {
                           const qint64 start = p.lyrics.lines[row].startMs;
                           if (start >= 0)
                               moved = moveLine(p.lyrics, row, std::max<qint64>(0, start + deltaMs)) || moved;
                       }
                       return moved;
                   },
                   900);
    for (const int row : rows)
        m_lines->selectionModel()->select(m_lines->model()->index(row, 0),
                                          QItemSelectionModel::Select | QItemSelectionModel::Rows);
}

void SongMakerDialog::previewCurrent()
{
    SongLyrics lyrics = m_project.lyrics;
    QString error;
    if (!completeTimes(lyrics, &error)) {
        setStatus(QStringLiteral("Not ready to play: %1.").arg(error), true);
        return;
    }
    // A temporary pair beside the work (or in the work area for a saved song).
    const QString folder = m_jobFolder.isEmpty() ? QDir(workFolder()).filePath(QStringLiteral("preview")) : m_jobFolder;
    QDir().mkpath(folder);
    const QString mp3 = QDir(folder).filePath(QStringLiteral("preview.mp3"));
    QString source = currentInstrumental();
    // With the FKS opening it plays as the saved song will: the MP3 with the
    // opening (made first, in the background, when it is not ready yet).
    PlaybackIntro intro;
    if (m_project.fksIntro) {
        if (makingOpening()) {
            setStatus(m_openingThen == OpeningThen::Save
                          ? QStringLiteral("Adding the FKS opening: the song is saved in a moment.")
                          : QStringLiteral("Adding the FKS opening: the song plays in a moment."));
            return;
        }
        const QByteArray madeFrom = musicSha256(source);
        if (madeFrom.isEmpty()) {
            setStatus(QStringLiteral("The song could not be prepared for playing."), true);
            return;
        }
        const QString ready = openingReadyFor(source, madeFrom);
        if (ready.isEmpty()) {
            makeOpening(source, madeFrom, OpeningThen::Play);
            return;
        }
        source = ready;
        intro.introMs = lyrics::kFksIntroMs;
    }
    // The last one may still be playing (and so open) in the main window.
    m_previewMp3 = mp3;
    releasePreview();
    QFile::remove(mp3);
    // Exactly what will be saved and exported: the CD+G and the modern
    // lyrics, with the MP3's start-up delay and the opening allowed for.
    KaraokeProject preview = m_project;
    preview.lyrics = lyrics;
    updateAutomaticTiming(preview);
    const QByteArray cdg = cdgFor(preview, intro);
    const auto write = [](const QString& path, const QByteArray& bytes) {
        QSaveFile file(path);
        return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
    };
    if (!QFile::copy(source, mp3) || !write(QDir(folder).filePath(QStringLiteral("preview.cdg")), cdg)
        || !write(QDir(folder).filePath(QStringLiteral("preview.fkslyrics")),
                  lyrics::serialize(modernLyricsFor(preview, lyrics::mp3AudioSha256(mp3), QStringLiteral("preview.mp3"),
                                                    intro)))) {
        setStatus(QStringLiteral("The song could not be prepared for playing."), true);
        return;
    }
    if (!m_context.preview || !m_context.preview(mp3)) {
        setStatus(QStringLiteral("The song could not be played."), true);
        playbackChanged();
        return;
    }
    m_previewMp3 = mp3;
    playbackChanged();
}

void SongMakerDialog::saveCurrent()
{
    if (sendingSong()) {
        setStatus(QStringLiteral("Please wait a moment: a song is being sent to Frankie's laptop."));
        return;
    }
    if (stillFindingTheBeat({}) || stillTimingWords({}))
        return;
    QString error;
    SongLyrics check = m_project.lyrics;
    if (!completeTimes(check, &error)) {
        setStatus(QStringLiteral("Not ready to save: %1.").arg(error), true);
        return;
    }
    if (makingOpening()) {
        // (Also when it was being made to play it: saving comes first.)
        m_openingThen = OpeningThen::Save;
        m_save->setEnabled(false);
        if (m_finishPush)
            m_finishPush->setEnabled(false);
        setStatus(QStringLiteral("Adding the FKS opening: the song is saved in a moment."));
        return;
    }
    // Other music than the song's own: still there and whole (checked again).
    if (m_project.instrumentalMethod != m_baseMethod && keptNow(m_project.instrumentalMethod).isEmpty()) {
        setStatus(QStringLiteral("The song could not be saved: the music made %1 is no longer there. Choose it "
                                 "again with Make the Music Again.")
                      .arg(methodWords(m_project.instrumentalMethod)),
                  true);
        return;
    }
    // The music with the FKS opening, made first in the background (saving
    // starts again by itself when it is ready).
    const bool newMusic = !m_projectPath.isEmpty() && m_project.instrumentalMethod != m_baseMethod;
    const QString music = m_projectPath.isEmpty() || newMusic
                              ? currentInstrumental()
                              : QFileInfo(m_projectPath).dir().filePath(m_project.instrumentalFile);
    IntroMp3 opening;
    if (introMp3Needed(m_project, m_projectPath, music)) {
        const QByteArray madeFrom = musicSha256(music);
        if (madeFrom.isEmpty()) {
            setStatus(QStringLiteral("The song could not be saved: its music cannot be read."), true);
            return;
        }
        if (m_openingFrom != madeFrom || !QFileInfo::exists(m_openingMp3)) {
            makeOpening(music, madeFrom);
            return;
        }
        opening = IntroMp3{m_openingMp3, m_openingFrom};
    }
    // Nothing may hold the song's files open while they are written or the
    // work folder is removed (on Windows an open file cannot be).
    stopRemaking();
    releasePreview();
    if (m_editor->isOpen())
        m_editor->releaseRecordings();
    const auto failed = [this](const QString& why) {
        setStatus(QStringLiteral("The song could not be saved: %1").arg(why), true);
        if (m_editor->isOpen())
            m_editor->reloadRecording();
    };
    // Other music chosen: the music the song had (or was first made with) is
    // kept first, so it can be chosen again at once; the music chosen is the
    // song's own once saved, and is then no longer kept beside it.
    const QString chosenMethod = m_project.instrumentalMethod;
    const QByteArray recording = m_project.sourceSha256;
    // If it cannot be kept, nothing is saved (a song made before recordings
    // were known by their SHA-256 cannot keep it, and is saved as before).
    if (chosenMethod != m_baseMethod && QFileInfo::exists(m_baseInstrumental) && recording.size() == 32) {
        QString why;
        if (!keepMusic(m_context.dataFolder, recording, m_baseMethod, m_baseInstrumental, m_baseLevel, &why)) {
            qCWarning(lcUi).noquote() << "Song Maker: the music before could not be kept:" << why;
            failed(QStringLiteral("the music it had could not be kept to choose again (%1); nothing was changed")
                       .arg(why));
            return;
        }
    }
    const auto savedWith = [this, chosenMethod, recording] {
        if (chosenMethod != m_baseMethod)
            forgetKeptMusic(m_context.dataFolder, recording, chosenMethod);
        m_keptChecked.clear();
    };
    if (m_projectPath.isEmpty()) {
        SavedSong saved;
        const QString voice = QDir(m_jobFolder).filePath(QStringLiteral("voice.mp3"));
        if (!saveNewSong(m_project, currentInstrumental(), songsFolder(), &saved, &error,
                         QFileInfo::exists(voice) ? voice : QString(), opening)) {
            failed(error);
            return;
        }
        qCInfo(lcUi).noquote() << "Song Maker: saved" << saved.mp3Path;
        savedWith();
        stopMakingOpening();
        discardWork();
        m_dirty = false;
        showPage(Page::Songs);
        setStatus(saved.note.isEmpty() ? QStringLiteral("Saved in My Karaoke Songs.")
                                       : QStringLiteral("Saved in My Karaoke Songs (%1).").arg(saved.note));
        pushAfterSaving(saved.projectPath);
    } else {
        if (!updateSavedSong(m_project, m_projectPath, &error, newMusic ? currentInstrumental() : QString(), opening)) {
            failed(error);
            return;
        }
        savedWith();
        stopMakingOpening();
        removeAutosave();
        m_dirty = false;
        m_recovered = false;
        const QString savedPath = m_projectPath;
        showPage(Page::Songs);
        setStatus(QStringLiteral("Saved."));
        pushAfterSaving(savedPath);
    }
}

void SongMakerDialog::pushAfterSaving(const QString& projectPath)
{
    if (!m_pushAfterSave)
        return;
    m_pushAfterSave = false;
    if (!m_context.sharing || !m_context.sharing->canSend()) {
        setStatus(QStringLiteral("Saved in My Karaoke Songs. Sending songs is not set up yet "
                                 "(Settings > Song Sharing)."));
        return;
    }
    // Select it, so the Songs page shows how sending it goes.
    for (int i = 0; i < m_songs->count(); ++i) {
        if (QFileInfo(m_songs->item(i)->data(Qt::UserRole).toString()) == QFileInfo(projectPath))
            m_songs->setCurrentRow(i);
    }
    pushSong(projectPath);
}

void SongMakerDialog::pushSong(const QString& projectPath)
{
    if (!m_context.sharing)
        return;
    if (sendingSong()) {
        setStatus(QStringLiteral("Please wait: a song is being sent."));
        return;
    }
    if (!m_context.sharing->canSend()) {
        setStatus(QStringLiteral("Sending songs is not set up yet (Settings > Song Sharing)."), true);
        return;
    }
    KaraokeProject project;
    const QString name = loadProject(projectPath, &project, nullptr) ? project.lyrics.title
                                                                     : QFileInfo(projectPath).dir().dirName();
    m_pushing = true;
    refreshPushControls();
    setStatus(QStringLiteral("Sending “%1” to Frankie's laptop…").arg(name));
    const QPointer<SongMakerDialog> self(this);
    m_context.sharing->push(projectPath, [self, name](const songs::PushResult& result) {
        if (!self)
            return;
        self->m_pushing = false;
        if (result.confirmed) {
            self->setStatus(result.alreadyUpToDate
                                ? QStringLiteral("Frankie's laptop already has “%1” (version %2).")
                                      .arg(name).arg(result.revision)
                                : QStringLiteral("Sent to Frankie: “%1” (version %2).").arg(name).arg(result.revision));
        } else if (result.mayHaveArrived) {
            self->setStatus(QStringLiteral("Sending “%1” was not confirmed: %2. It may have arrived; "
                                           "pressing Push again is safe.")
                                .arg(name, result.message),
                            true);
        } else {
            self->setStatus(QStringLiteral("“%1” was not sent: %2. Nothing was changed for Frankie. "
                                           "You can try again.")
                                .arg(name, result.message),
                            true);
        }
        self->refreshPushControls();
    });
}

bool SongMakerDialog::sendingSong() const
{
    // A push started from another Song Maker window (this one was closed
    // and opened again) counts too: the song files are still being read.
    return m_pushing || (m_context.sharing && m_context.sharing->sending());
}

void SongMakerDialog::refreshPushControls()
{
    if (!m_push)
        return;
    const bool available = m_context.sharing != nullptr;
    m_push->setVisible(available);
    m_pushStatus->setVisible(available);
    if (!available)
        return;
    const QList<QListWidgetItem*> selected = m_songs->selectedItems();
    m_push->setText(QStringLiteral("Push to Frankie's Laptop"));
    m_push->setToolTip(QStringLiteral("Send the selected song to Frankie's laptop"));
    if (selected.size() != 1 || selected.first()->data(Qt::UserRole + 1).toBool()) {
        m_push->setEnabled(false);
        m_pushStatus->setText(selected.size() > 1 ? QStringLiteral("Select one song to send it.") : QString());
        return;
    }
    const songs::PushedRecord record =
        m_context.sharing->pushedRecord(selected.first()->data(Qt::UserRole).toString());
    if (record.revision == 0) {
        m_pushStatus->setText(QStringLiteral("Not sent"));
        m_push->setEnabled(!sendingSong());
    } else if (record.changedSince) {
        m_pushStatus->setText(QStringLiteral("Changed since sent (version %1 was sent)").arg(record.revision));
        m_push->setText(QStringLiteral("Push Update"));
        m_push->setToolTip(QStringLiteral("Send the changed song to Frankie's laptop"));
        m_push->setEnabled(!sendingSong());
    } else {
        m_pushStatus->setText(QStringLiteral("Sent (version %1)").arg(record.revision));
        m_push->setToolTip(QStringLiteral("Already sent"));
        m_push->setEnabled(false);
    }
}

void SongMakerDialog::syncOpeningChoice()
{
    if (!m_opening)
        return;
    const QSignalBlocker block(m_opening);
    m_opening->setChecked(m_project.fksIntro);
}

QString SongMakerDialog::openingReadyFor(const QString& music, const QByteArray& madeFrom) const
{
    if (!m_openingMp3.isEmpty() && m_openingFrom == madeFrom && QFileInfo::exists(m_openingMp3))
        return m_openingMp3;
    // A saved song's own MP3, when it has today's opening made from this music.
    if (!m_projectPath.isEmpty() && !introMp3Needed(m_project, m_projectPath, music)
        && m_project.introMadeFrom == madeFrom)
        return QFileInfo(m_projectPath).dir().filePath(playedMp3File(m_project));
    return {};
}

void SongMakerDialog::makeOpening(const QString& music, const QByteArray& madeFrom, OpeningThen then)
{
    stopMakingOpening();
    m_openingThen = then;
    QDir().mkpath(workFolder());
    const QString out = QDir(workFolder()).filePath(
        QStringLiteral("opening-%1.mp3").arg(QUuid::createUuid().toString(QUuid::WithoutBraces)));
    auto stop = std::make_shared<std::atomic_bool>(false);
    auto result = std::make_shared<QString>();
    auto ok = std::make_shared<bool>(false);
    QThread* thread = QThread::create([music, out, stop, result, ok] {
        ConvertControl control;
        control.stop = [stop] { return stop->load(); };
        *ok = makeIntroMp3(music, out, result.get(), control);
    });
    m_openingThread = thread;
    m_openingStop = stop;
    const QPointer<SongMakerDialog> self(this);
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    connect(thread, &QThread::finished, this, [self, thread, out, madeFrom, stop, result, ok] {
        if (!self || self->m_openingThread != thread) {
            QFile::remove(out);
            return;
        }
        self->m_openingThread = nullptr;
        self->m_save->setEnabled(true);
        if (self->m_finishPush)
            self->m_finishPush->setEnabled(true);
        const bool save = self->m_openingThen == OpeningThen::Save;
        if (stop->load() || !*ok) {
            QFile::remove(out);
            if (!stop->load())
                self->setStatus(QStringLiteral("The song could not be %1: the FKS opening could not be added (%2).")
                                    .arg(save ? QStringLiteral("saved") : QStringLiteral("played"), *result),
                                true);
            return;
        }
        self->m_openingMp3 = out;
        self->m_openingFrom = madeFrom;
        if (save) {
            self->saveCurrent();  // the opening is ready: save now
        } else {
            self->setStatus({});
            self->previewCurrent();  // or play it, as it will be saved
        }
    });
    if (then == OpeningThen::Save) {
        m_save->setEnabled(false);  // (playing it: Save stays, and takes over)
        if (m_finishPush)
            m_finishPush->setEnabled(false);
    }
    setStatus(then == OpeningThen::Save ? QStringLiteral("Adding the FKS opening: the song is saved in a moment.")
                                        : QStringLiteral("Adding the FKS opening: the song plays in a moment."));
    thread->start(QThread::LowPriority);
}

void SongMakerDialog::stopMakingOpening()
{
    if (m_openingThread) {
        m_openingStop->store(true);
        QThread* thread = m_openingThread;
        m_openingThread = nullptr;
        thread->wait();  // stops within a moment (the conversion checks the flag)
        if (m_save)
            m_save->setEnabled(true);
        if (m_finishPush)
            m_finishPush->setEnabled(true);
    }
    if (!m_openingMp3.isEmpty())
        QFile::remove(m_openingMp3);
    m_openingMp3.clear();
    m_openingFrom.clear();
}

QString SongMakerDialog::draftPath() const
{
    return m_jobFolder.isEmpty() ? QString() : QDir(m_jobFolder).filePath(QStringLiteral("draft.fksproj"));
}

void SongMakerDialog::changed()
{
    if (m_projectPath.isEmpty())
        checkpoint();
    // A saved song: see the undo history (savedSongChanged).
}

void SongMakerDialog::savedSongChanged()
{
    if (m_projectPath.isEmpty() || !m_editor->isOpen())
        return;
    // Undone back to what was saved: nothing to save.
    m_dirty = m_recovered || !m_editor->undoStack()->isClean();
    if (m_dirty)
        m_autosave->start();
    else
        removeAutosave();
}

bool SongMakerDialog::checkpoint()
{
    if (!m_projectPath.isEmpty() || m_jobFolder.isEmpty())
        return true;
    KaraokeProject draft = m_project;
    draft.instrumentalFile = QStringLiteral("instrumental.mp3");
    draft.modified = QDateTime::currentDateTimeUtc();
    QString error;
    if (!saveProject(draft, draftPath(), &error)) {
        setStatus(QStringLiteral("Your changes could not be kept on disk: %1").arg(error), true);
        return false;
    }
    return true;
}

bool SongMakerDialog::leaveReview()
{
    if (page() != Page::Review)
        return true;
    if (stillFindingTheBeat(QStringLiteral("The beat is still being found. Stop finding it and leave?")))
        return false;
    if (stillTimingWords(QStringLiteral("The words are still being timed. Stop timing them and leave?")))
        return false;
    stopTimingWords();
    if (m_projectPath.isEmpty()) {
        // A new song is kept as it is, to finish later.
        const bool kept = checkpoint();
        if (!kept
            && ask(QStringLiteral("This unfinished song could not be kept on disk. Leave it anyway (it will be lost)?"),
                   QMessageBox::Yes | QMessageBox::No)
                   != QMessageBox::Yes)
            return false;
        m_jobFolder.clear();
        setStatus(kept ? QStringLiteral("Not saved yet: it is kept under Unfinished, to finish later.")
                       : QStringLiteral("The unfinished song was not kept."),
                  !kept);
        return true;
    }
    if (!m_dirty)
        return true;
    const QMessageBox::StandardButton choice =
        ask(QStringLiteral("Save the changes to this song?"), QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel);
    if (choice == QMessageBox::Cancel)
        return false;
    if (choice == QMessageBox::Save) {
        saveCurrent();
        // Saving first makes the FKS opening (a few seconds): waited for
        // here, and the song is saved when it is ready.
        if (QThread* opening = m_openingThread) {
            QApplication::setOverrideCursor(Qt::WaitCursor);
            while (m_openingThread == opening) {  // until its result is taken (and the song saved)
                QEventLoop wait;
                QTimer::singleShot(50, &wait, &QEventLoop::quit);
                wait.exec(QEventLoop::ExcludeUserInputEvents);
            }
            QApplication::restoreOverrideCursor();
        }
        return !m_dirty;  // stays if saving failed
    }
    removeAutosave();
    m_dirty = false;
    m_recovered = false;
    return true;
}

void SongMakerDialog::closeEvent(QCloseEvent* event)
{
    // The window's close button goes the same way as Escape.
    event->ignore();
    reject();
}

void SongMakerDialog::reject()
{
    if (m_job && page() == Page::Working) {
        // Closing while a song is being made: stop it (if wanted), then close.
        if (ask(QStringLiteral("Stop making this song?"), QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes)
            return;
        // While the question was open the song may have finished, failed or
        // been cancelled: only a song still being made is waited for.
        if (m_job && page() == Page::Working) {
            m_closeAfterCancel = true;
            m_cancel->setEnabled(false);
            m_job->cancel();
            return;
        }
    }
    if (!leaveReview())
        return;
    showPage(Page::Songs);
    releasePreview();  // what Play It started stops with the Song Maker
    QDialog::reject();
}
