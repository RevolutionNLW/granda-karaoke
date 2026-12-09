#pragma once

#include <QImage>
#include <QRectF>
#include <QtGlobal>

class QPainter;

// The Frankie's Karaoke Studio opening: every song made by the Song Maker
// (unless the maker turned it off) starts with exactly kFksIntroMs of silence
// inside its MP3, and during it the screen shows the program's approved
// microphone logo with "FKS" and "FRANKIE'S KARAOKE STUDIO" in black and
// gold. The music starts at exactly kFksIntroMs.
namespace lyrics {

inline constexpr qint64 kFksIntroMs = 3000;
inline constexpr int kFksIntroSampleRate = 44100;
inline constexpr qint64 kFksIntroSamples = kFksIntroMs * kFksIntroSampleRate / 1000;  // 132300
// The style name in a modern lyrics file (ModernLyrics::intro).
inline constexpr char kFksIntroStyle[] = "fks";

// The approved logo (packaging/icon/app-icon-master.png at 512 x 512), from
// the program's own resources.
QImage fksLogo();

// Paints the opening card at positionMs (0 to lengthMs): the logo glows in,
// the name follows, one slow highlight crosses "FKS", and everything fades
// to black just before the music starts.
void paintFksIntro(QPainter& painter, const QRectF& area, qint64 positionMs, qint64 lengthMs = kFksIntroMs);

// For tests: how visible (0..1) the logo and the name are at positionMs.
struct FksIntroState {
    double logo = 0;
    double name = 0;
    double fade = 1;  // 1 until the closing fade, then down to 0 at lengthMs
};
FksIntroState fksIntroStateAt(qint64 positionMs, qint64 lengthMs = kFksIntroMs);

} // namespace lyrics
