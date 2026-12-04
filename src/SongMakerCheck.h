#pragma once

#include <QString>

// A check of the whole Karaoke Song Maker in this copy of the program (for
// testing a packaged app without its window), run as
//
//   FrankiesKaraokeStudio --song-maker-check <music file> <export folder> [<lyrics file>]
//
// It makes a song from the music file with the installed engine (words
// written by listening, or, given a lyrics file, those words timed by
// listening, as when they are typed or pasted in the window), saves it in the program's own "My Karaoke Songs",
// reads it back, exports it into the export folder as an MP3 + CD+G pair,
// plays the exported pair silently with Key and Tempo changed, and checks
// the music file was only read. It prints one line per check and returns 0
// when all pass. It never touches the library, playlists or settings.
namespace songmakercheck {

int run(const QString& dataFolder, const QString& musicFile, const QString& exportFolder,
        const QString& lyricsFile = {});

} // namespace songmakercheck
