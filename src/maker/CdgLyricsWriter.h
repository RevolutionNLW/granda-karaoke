#pragma once

#include "maker/SongLyrics.h"

#include <QStringList>

#include <cstdint>
#include <vector>

// Writes the CD+G lyrics (.cdg) of a song made by the Karaoke Song Maker.
//
// Screen: a title page (title and artist) while the introduction plays, then
// four lyric lines at a time in large white letters on dark blue. Each word
// turns yellow as it is sung, never before (the colour changes when the
// sweep has passed the whole of each 6-pixel column). When a line has been
// sung, its place is filled with the line four further on, so the next three
// lines can always be read ahead. Needs a QGuiApplication (fonts).
namespace maker {

struct CdgLyricsStyle {
    QStringList fontFamilies = {QStringLiteral("Arial"), QStringLiteral("Helvetica")};
    int pixelSize = 28;     // lyric letters (~16 per screen line); shrunk only for a word too wide
    int minimumPixelSize = 18;
    std::uint32_t background = 0x102060;  // 0xRRGGBB
    std::uint32_t unsung = 0xF0F0F0;
    std::uint32_t sung = 0xF0D020;
    std::uint32_t titleColour = 0x80D0F0;
    qint64 leadMs = 4000;   // first lyrics shown this long before they start
    qint64 holdMs = 250;    // a sung line stays this long before being replaced
    // The FKS opening (maker/CdgIntro.h) in the first fksIntroMs (0: none).
    // Everything else starts at fksIntroMs; the lyrics' times already
    // include it.
    qint64 fksIntroMs = 0;
};

struct CdgLyricsReport {
    int displayLines = 0;            // lines on screen (long lines are wrapped)
    qint64 worstLateMs = 0;          // worst delay of a colour change
    qint64 shortestLeadMs = 0;       // least time a line was readable before it started
    QStringList warnings;            // plain words, for the review page
};

// Count-in dots before the line sung at (or just after) entranceMs: shown in
// a row at the top of that line's place one beat before the first one goes,
// each gone at its time (never earlier).
struct CdgCountIn {
    QList<qint64> dotsMs;  // ascending, the last at or before entranceMs
    qint64 entranceMs = 0;
};

// Lines must have complete times (see completeTimes()).
std::vector<std::uint8_t> writeCdgLyrics(const SongLyrics& lyrics, const CdgLyricsStyle& style = {},
                                         CdgLyricsReport* report = nullptr, const QList<CdgCountIn>& countIns = {});

} // namespace maker
