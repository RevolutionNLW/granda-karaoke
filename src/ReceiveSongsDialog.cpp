#include "ReceiveSongsDialog.h"

#include "SongSharing.h"

#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace {

enum Column { TitleColumn, StatusColumn };
constexpr int kSongIdRole = Qt::UserRole;
constexpr int kStatusRole = Qt::UserRole + 1;

QString songName(const songs::IndexSong& song)
{
    return song.artist.isEmpty() ? song.title : QStringLiteral("%1 – %2").arg(song.artist, song.title);
}

QString plural(int n, const QString& one, const QString& many)
{
    return QStringLiteral("%1 %2").arg(n).arg(n == 1 ? one : many);
}

} // namespace

ReceiveSongsDialog::ReceiveSongsDialog(Context context, QWidget* parent)
    : QDialog(parent)
    , m_context(std::move(context))
{
    setWindowTitle(QStringLiteral("New Songs"));
    setObjectName(QStringLiteral("receiveSongsDialog"));
    auto* layout = new QVBoxLayout(this);
    auto* heading = new QLabel(QStringLiteral("Songs sent to this computer"), this);
    heading->setObjectName(QStringLiteral("settingsSection"));
    layout->addWidget(heading);
    m_list = new QTreeWidget(this);
    m_list->setObjectName(QStringLiteral("receivedSongs"));
    m_list->setColumnCount(2);
    m_list->setHeaderLabels({QStringLiteral("Song"), QStringLiteral("")});
    m_list->setRootIsDecorated(false);
    m_list->setSelectionMode(QAbstractItemView::NoSelection);
    m_list->header()->setStretchLastSection(false);
    m_list->header()->setSectionResizeMode(TitleColumn, QHeaderView::Stretch);
    m_list->header()->setSectionResizeMode(StatusColumn, QHeaderView::ResizeToContents);
    layout->addWidget(m_list, 1);
    m_message = new QLabel(this);
    m_message->setObjectName(QStringLiteral("receiveMessage"));
    m_message->setWordWrap(true);
    m_message->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(m_message);
    auto* row = new QHBoxLayout;
    m_tryAgain = new QPushButton(QStringLiteral("Try Again"), this);
    m_tryAgain->setAutoDefault(false);
    m_tryAgain->hide();
    m_download = new QPushButton(QStringLiteral("Download"), this);
    m_download->setAutoDefault(false);
    m_close = new QPushButton(QStringLiteral("Close"), this);
    m_close->setAutoDefault(false);
    row->addWidget(m_tryAgain);
    row->addStretch();
    row->addWidget(m_download);
    row->addWidget(m_close);
    layout->addLayout(row);
    resize(560, 420);

    connect(m_download, &QPushButton::clicked, this, &ReceiveSongsDialog::downloadTicked);
    connect(m_tryAgain, &QPushButton::clicked, this, &ReceiveSongsDialog::refresh);
    connect(m_close, &QPushButton::clicked, this, &QDialog::reject);
    connect(m_list, &QTreeWidget::itemChanged, this, [this] {
        if (m_working)
            return;
        bool any = false;
        for (int i = 0; i < m_list->topLevelItemCount(); ++i)
            any = any || m_list->topLevelItem(i)->checkState(TitleColumn) == Qt::Checked;
        m_download->setEnabled(any);
    });
    refresh();
}

void ReceiveSongsDialog::setWorking(bool working)
{
    m_working = working;
    m_download->setEnabled(!working && m_list->topLevelItemCount() > 0);
    m_list->setEnabled(!working);
    if (working)
        m_tryAgain->hide();
}

void ReceiveSongsDialog::refresh()
{
    if (m_working || !m_context.sharing)
        return;
    m_list->clear();
    m_message->setText(QStringLiteral("Looking for new songs…"));
    setWorking(true);
    const QPointer<ReceiveSongsDialog> self(this);
    m_context.sharing->check([self](const songs::CheckResult& result) {
        if (self)
            self->showSongs(result);
    });
}

void ReceiveSongsDialog::showSongs(const songs::CheckResult& result)
{
    setWorking(false);
    m_list->clear();
    if (!result.ok) {
        m_message->setText(QStringLiteral("The songs could not be checked: %1. Nothing was changed.")
                               .arg(result.message));
        m_tryAgain->show();
        m_download->setEnabled(false);
        return;
    }
    const QSignalBlocker block(m_list);
    for (const songs::AvailableSong& song : result.songs) {
        QString status;
        bool ticked = true;
        switch (song.status) {
        case songs::LocalStatus::New:
            status = QStringLiteral("New");
            break;
        case songs::LocalStatus::Updated:
            status = QStringLiteral("Updated");
            break;
        case songs::LocalStatus::ChangedHere:
            status = QStringLiteral("Changed on this computer");
            ticked = false;
            break;
        case songs::LocalStatus::Missing:
            // (Its files were moved or removed here: offered again.)
            status = QStringLiteral("Missing here");
            break;
        case songs::LocalStatus::UpToDate:
            continue;  // already here: not listed
        }
        auto* item = new QTreeWidgetItem(m_list, {songName(song.remote), status});
        item->setData(TitleColumn, kSongIdRole, song.remote.songId);
        item->setData(TitleColumn, kStatusRole, int(song.status));
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
        item->setCheckState(TitleColumn, ticked ? Qt::Checked : Qt::Unchecked);
        if (song.status == songs::LocalStatus::ChangedHere) {
            item->setToolTip(TitleColumn, QStringLiteral(
                "This song was changed on this computer. It is replaced only if you tick it and say yes; "
                "the changed copy is kept safe."));
            item->setToolTip(StatusColumn, item->toolTip(TitleColumn));
        }
    }
    const int count = m_list->topLevelItemCount();
    m_message->setText(count == 0 ? QStringLiteral("There are no new songs. Every song sent is already here.")
                                  : QStringLiteral("Tick the songs you want, then press Download."));
    bool any = false;
    for (int i = 0; i < count; ++i)
        any = any || m_list->topLevelItem(i)->checkState(TitleColumn) == Qt::Checked;
    m_download->setEnabled(any);
}

void ReceiveSongsDialog::downloadTicked()
{
    if (m_working || !m_context.sharing)
        return;
    if (m_context.songActive && m_context.songActive()) {
        m_message->setText(QStringLiteral("Please stop the song first, then press Download."));
        return;
    }
    QList<SongSharing::Download> wanted;
    QList<QTreeWidgetItem*> items;
    QStringList changedHere;
    for (int i = 0; i < m_list->topLevelItemCount(); ++i) {
        QTreeWidgetItem* item = m_list->topLevelItem(i);
        if (item->checkState(TitleColumn) != Qt::Checked)
            continue;
        const auto status = songs::LocalStatus(item->data(TitleColumn, kStatusRole).toInt());
        const bool changed = status == songs::LocalStatus::ChangedHere;
        if (changed)
            changedHere << item->text(TitleColumn);
        wanted.append({item->data(TitleColumn, kSongIdRole).toString(), changed});
        items.append(item);
    }
    if (wanted.isEmpty())
        return;
    if (!changedHere.isEmpty()) {
        const QString text = QStringLiteral(
            "%1 changed on this computer:\n\n%2\n\nReplace with the version sent? The changed copy is kept safe.")
                                 .arg(changedHere.size() == 1 ? QStringLiteral("This song was")
                                                              : QStringLiteral("These songs were"),
                                      changedHere.join(QLatin1Char('\n')));
        const bool yes = m_context.confirm
            ? m_context.confirm(text)
            : QMessageBox::question(this, QStringLiteral("Replace Changed Songs?"), text,
                                    QMessageBox::Yes | QMessageBox::No, QMessageBox::No)
                == QMessageBox::Yes;
        if (!yes)
            return;
    }
    setWorking(true);
    m_message->setText(QStringLiteral("Downloading %1…").arg(plural(int(wanted.size()), QStringLiteral("song"),
                                                                     QStringLiteral("songs"))));
    struct Tally {
        int added = 0;
        int updated = 0;
        QStringList failed;
    };
    auto tally = std::make_shared<Tally>();
    const QPointer<ReceiveSongsDialog> self(this);
    const int total = int(wanted.size());
    m_context.sharing->download(
        wanted,
        [self, items, tally, total](int index, const songs::InstallResult& result) {
            if (!self || index < 0 || index >= items.size())
                return;
            QTreeWidgetItem* item = items.at(index);
            const auto status = songs::LocalStatus(item->data(TitleColumn, kStatusRole).toInt());
            if (result.installed) {
                (status == songs::LocalStatus::New ? tally->added : tally->updated) += 1;
                item->setText(StatusColumn, QStringLiteral("Done"));
                item->setCheckState(TitleColumn, Qt::Unchecked);
                item->setFlags(Qt::ItemIsEnabled);
            } else {
                tally->failed << QStringLiteral("%1: %2").arg(item->text(TitleColumn), result.message);
                item->setText(StatusColumn, QStringLiteral("Not downloaded"));
            }
            if (index + 1 < total)
                self->m_message->setText(QStringLiteral("Downloading %1 of %2…").arg(index + 2).arg(total));
        },
        [self, tally](const QStringList& notes) {
            if (!self)
                return;
            self->setWorking(false);
            QString text = QStringLiteral("%1 and %2 are in your library.")
                               .arg(plural(tally->added, QStringLiteral("new song"), QStringLiteral("new songs")),
                                    plural(tally->updated, QStringLiteral("updated song"),
                                           QStringLiteral("updated songs")));
            if (!tally->failed.isEmpty()) {
                text += QStringLiteral("\n\nNot downloaded (nothing of these was changed):\n%1")
                            .arg(tally->failed.join(QLatin1Char('\n')));
                self->m_tryAgain->show();
            }
            if (!notes.isEmpty())
                text += QStringLiteral("\n\n%1").arg(notes.join(QLatin1Char('\n')));
            self->m_message->setText(text);
            bool any = false;
            for (int i = 0; i < self->m_list->topLevelItemCount(); ++i)
                any = any || self->m_list->topLevelItem(i)->checkState(TitleColumn) == Qt::Checked;
            self->m_download->setEnabled(any);
            if (tally->added + tally->updated > 0)
                emit self->songsReceived(tally->added + tally->updated);
        });
}
