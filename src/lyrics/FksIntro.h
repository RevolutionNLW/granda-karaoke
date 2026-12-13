#pragma once

#include <QImage>
#include <QList>
#include <QRectF>
#include <QtGlobal>

class QPainter;

// The Frankie's Karaoke Studio opening: every song made by the Song Maker
// (unless the maker turned it off) starts with exactly kFksIntroMs of silence
// inside its MP3, and during it the screen shows the program's approved
// microphone logo with "FKS" and "FRANKIE'S KARAOKE STUDIO" in black and
// gold. The music starts at exactly kFksIntroMs.
//
// The length is set here, once: the MP3's silence, the CD+G and modern
// lyrics' opening and the move of every lyric time all follow it. Each saved
// song records the length its MP3 was made with (KaraokeProject::introMadeMs),
// so a song saved with another length gets a new opening when it is next
// saved, and its lyrics are never moved by a length its MP3 does not have.
// (It was 3000 until 9 Dec 2026: see kFksIntroMsBeforeRecorded.)
namespace lyrics {

inline constexpr qint64 kFksIntroMs = 5000;
inline constexpr int kFksIntroSampleRate = 44100;
// Exactly whole samples for a whole number of milliseconds (44.1 per ms).
constexpr qint64 fksIntroSamplesFor(qint64 ms) { return ms * kFksIntroSampleRate / 1000; }
inline constexpr qint64 kFksIntroSamples = fksIntroSamplesFor(kFksIntroMs);  // 220500
static_assert(kFksIntroMs % 10 == 0, "the opening must be a whole number of samples long");
// The opening's length in a song saved before its project recorded it.
inline constexpr qint64 kFksIntroMsBeforeRecorded = 3000;
// The style name in a modern lyrics file (ModernLyrics::intro).
inline constexpr char kFksIntroStyle[] = "fks";

// The approved logo (packaging/icon/app-icon-master.png at 512 x 512), from
// the program's own resources.
QImage fksLogo();

// Paints the opening card at positionMs (0 to lengthMs): the logo glows in,
// the name follows, one slow highlight crosses "FKS", and everything fades
// to black just before the music starts. withLogo false: all but the logo
// (which, at the end of the opening, has left the card for its corner).
void paintFksIntro(QPainter& painter, const QRectF& area, qint64 positionMs, qint64 lengthMs = kFksIntroMs,
                   bool withLogo = true);

// For tests: how visible (0..1) the logo and the name are at positionMs.
struct FksIntroState {
    double logo = 0;
    double name = 0;
    double fade = 1;  // 1 until the closing fade, then down to 0 at lengthMs
};
FksIntroState fksIntroStateAt(qint64 positionMs, qint64 lengthMs = kFksIntroMs);

// The logo does not go away with the opening: in its last kFksCornerMoveMs,
// while the rest of the card fades to black, it moves from where the card
// shows it to a small logo in a corner, settled there before the first
// lyrics show (so it never crosses a word), and stays there for the rest of
// the song. It never disappears on the way. Like everything on the lyrics
// screen it follows the song's position alone (pausing, seeking and
// restarting need nothing of their own) and is worked out for the screen's
// size at every paint. It is drawn under the lyrics, in the first corner
// (top right, top left, bottom right, bottom left) clear of everything the
// screen shows; with no clear corner it is not shown at all.
inline constexpr qint64 kFksCornerMoveMs = 650;
inline constexpr double kFksCornerOpacity = 0.85;

// The logo's square in the opening card once it has come up, on this screen.
QRectF fksIntroLogoRect(const QRectF& area);
// The small logo's square in a corner: 0 top right, 1 top left, 2 bottom
// right, 3 bottom left.
QRectF fksCornerRect(const QRectF& area, int corner);

struct FksCornerLogo {
    QRectF rect;
    double opacity = 0;  // 0: not shown
    int corner = -1;     // the corner it is in (or moving to), -1: none
    bool settled = false;  // in its corner (the move is over)
};
// Where the logo is at positionMs for a song whose opening is introMs long
// (not shown before the move begins); avoid: what the screen shows at
// positionMs, or at introMs during the move (lyrics, title, dots, labels).
FksCornerLogo fksCornerLogoAt(const QRectF& area, qint64 positionMs, qint64 introMs, const QList<QRectF>& avoid);
void paintFksCornerLogo(QPainter& painter, const FksCornerLogo& logo);

} // namespace lyrics
