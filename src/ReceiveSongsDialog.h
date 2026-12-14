#pragma once

#include "songs/SongDelivery.h"

#include <QDialog>

#include <functional>

class QLabel;
class QPushButton;
class QTreeWidget;
class SongSharing;

// Check for New Songs (Song Sharing, on the computer that receives songs):
// the songs sent from the Song Maker computer that are new or updated here,
// each with a tick, then Download. Nothing is downloaded while a song is
// being sung, nothing here is ever removed, and a song changed on this
// computer is replaced only when it is ticked and the question is answered.
class ReceiveSongsDialog : public QDialog {
    Q_OBJECT

public:
    struct Context {
        SongSharing* sharing = nullptr;
        // A song is playing or paused for singing.
        std::function<bool()> songActive;
        // Asks before replacing songs changed on this computer (tests
        // answer); default: a question.
        std::function<bool(const QString& text)> confirm;
    };

    explicit ReceiveSongsDialog(Context context, QWidget* parent = nullptr);

    // Looks at the server again (done when the dialog opens).
    void refresh();
    // Downloads the ticked songs (unless a song is being sung).
    void downloadTicked();

    // For tests.
    QTreeWidget* songList() const { return m_list; }
    QLabel* messageLabel() const { return m_message; }
    QPushButton* downloadButton() const { return m_download; }
    QPushButton* tryAgainButton() const { return m_tryAgain; }
    bool working() const { return m_working; }

signals:
    // Songs were installed (count), after the library was told.
    void songsReceived(int count);

private:
    void showSongs(const songs::CheckResult& result);
    void setWorking(bool working);

    Context m_context;
    QTreeWidget* m_list = nullptr;
    QLabel* m_message = nullptr;
    QPushButton* m_download = nullptr;
    QPushButton* m_tryAgain = nullptr;
    QPushButton* m_close = nullptr;
    bool m_working = false;
};
