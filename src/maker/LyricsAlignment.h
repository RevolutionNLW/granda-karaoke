#pragma once

#include "maker/SongLyrics.h"

#include <QByteArray>
#include <QList>
#include <QString>

// Timing lyrics from what the computer heard (see
// docs/design/v0.2.0-karaoke-maker.md): the words recognised in the
// separated vocal, with their times, are matched in order to the lyrics the
// user typed, and each typed word takes the time of the word it matched.
// Words without a match are timed between their neighbours. A line is only
// timed when at least half of its words were heard (a one-word line: that
// exact word) in a plausible length of time; otherwise it is left untimed
// for the user, never guessed.
namespace maker {

struct HeardWord {
    QString text;
    qint64 startMs = 0;
    qint64 endMs = 0;
};

// The words (with times) of a whisper.cpp full JSON result (-ojf), using the
// DTW time of each word's first token when present. Empty, with *error, if
// the JSON cannot be read.
QList<HeardWord> heardWordsFromWhisperJson(const QByteArray& json, QString* error = nullptr);

// Lyric lines from the same result, for when the user lets the computer
// write the words: one line per recognised phrase, split where the singer
// pauses (gapMs) or the line grows long (maxWords).
QList<LyricLine> draftLinesFromHeard(const QList<HeardWord>& heard, qint64 gapMs = 700, int maxWords = 8);

// Lower case letters, digits and apostrophes only ("Don't!" -> "don't").
QString normaliseWord(const QString& word);

struct AlignmentReport {
    int words = 0;            // typed words
    int matched = 0;          // typed words matched to heard words
    QList<int> uncertainLines;  // 0-based lines left untimed (too few matches)
    double coverage() const { return words ? double(matched) / words : 0.0; }
    // Enough was heard to trust the timing (the user still reviews it).
    bool confident() const { return coverage() >= 0.5 && uncertainLines.isEmpty(); }
};

// Times `lines` (words are kept as typed) from `heard`. Lines that could be
// timed get start/end and word times; uncertain ones keep -1. Lines never
// overlap and always keep their order.
AlignmentReport alignLyrics(QList<LyricLine>& lines, const QList<HeardWord>& heard);

} // namespace maker
