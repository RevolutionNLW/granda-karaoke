#pragma once

#include "maker/SongLyrics.h"

#include <QString>

// Changes made by hand in the Song Maker's editor (see
// docs/design/v0.2.0-modern-karaoke.md, stage D). Each keeps the lines in
// order without overlapping (untimed lines, waiting to be placed, do not
// count), keeps words inside their line, and marks what it changes as set
// by hand (LyricLine::manual), so doing the automatic timing again leaves
// it alone. Each returns false and changes nothing when the change is not
// possible (no room, no such line).
namespace maker {

inline constexpr qint64 kMinLineMs = 200;
inline constexpr qint64 kMinWordMs = 40;

// A line's word times filled in where missing (shared out by length), if
// the line has a time.
void completeLineWords(LyricLine& line);

// The whole line, its words with it, to start at startMs (as near as the
// lines around it allow).
bool moveLine(SongLyrics& lyrics, int line, qint64 startMs);
// The line's start (its first word's too) or its end (its last word's).
// Words in the way are squeezed, never pushed out of the line.
bool setLineStart(SongLyrics& lyrics, int line, qint64 ms);
bool setLineEnd(SongLyrics& lyrics, int line, qint64 ms);
// When a word starts (word 0: the line's start); the word before ends there.
// The word's time is then sure (set by hand).
bool setWordStart(SongLyrics& lyrics, int line, int word, qint64 ms);

// An untimed (or any) line placed to start at startMs, lasting about as
// long as its words take (up to the next line).
bool placeLine(SongLyrics& lyrics, int line, qint64 startMs);

// Words from `word` on become a new line after it (each keeps its time).
bool splitLine(SongLyrics& lyrics, int line, int word);
// The line and the next become one (not when the next starts a named part:
// the part would start earlier).
bool mergeWithNext(SongLyrics& lyrics, int line);
// A copy of the line inserted after it, untimed (to be placed); its index,
// or -1.
int duplicateLine(SongLyrics& lyrics, int line);
bool deleteLine(SongLyrics& lyrics, int line);
// A new untimed line before `before` (the end when it is the number of
// lines); its index, or -1 for no words.
int insertLine(SongLyrics& lyrics, int before, const QString& text);
// New words for a line: with as many words as before each keeps its time,
// otherwise they are shared out over the line again.
bool setLineText(SongLyrics& lyrics, int line, const QString& text);

// Names the part of the song that begins with a line ("Chorus"); empty
// takes the name away. False if nothing changed.
bool setLineSection(SongLyrics& lyrics, int index, const QString& label);

} // namespace maker
