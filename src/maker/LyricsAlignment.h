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
    double probability = -1;  // how sure whisper was of it (its tokens' mean), 0..1; -1: not known
};

// The words (with times) of a whisper.cpp full JSON result (-ojf), using the
// DTW time of each word's first token when present. Empty, with *error, if
// the JSON cannot be read.
QList<HeardWord> heardWordsFromWhisperJson(const QByteArray& json, QString* error = nullptr);

// Lyric lines from the same result, for when the user lets the computer
// write the words: one line per recognised phrase, split where the singer
// pauses (gapMs) or the line grows long (maxWords, or more letters than
// maxLetters, which is what two rows of a CD+G screen hold).
inline constexpr int kDraftLineLetters = 34;
QList<LyricLine> draftLinesFromHeard(const QList<HeardWord>& heard, qint64 gapMs = 700, int maxWords = 8,
                                     int maxLetters = kDraftLineLetters);

// Lower case letters, digits and apostrophes only ("Don't!" -> "don't").
QString normaliseWord(const QString& word);

struct AlignmentReport {
    int words = 0;            // typed words
    int matched = 0;          // typed words matched to heard words
    QList<int> uncertainLines;  // 0-based lines left untimed (too few matches)
    bool tooLong = false;     // too many words to match (nothing was changed)
    double coverage() const { return words ? double(matched) / words : 0.0; }
    // Enough was heard to trust the timing (the user still reviews it).
    bool confident() const { return coverage() >= 0.5 && uncertainLines.isEmpty(); }
};

// Times `lines` from `heard`. The words are never added to, removed,
// reordered or changed: a heard word that was not typed (misheard, or
// invented by the recogniser) only helps find the times and is never used. Lines that could be
// timed get start/end and word times; uncertain ones keep -1. Lines never
// overlap and always keep their order.
// Each word's confidence: the heard word's probability (less for a word only
// like the one heard), 0 for a word that was not heard.
// At most this many typed words times heard words are matched (memory and
// time stay bounded: a long song is about a million); past it, tooLong and
// the lines are left as they were.
inline constexpr qint64 kMaxAlignmentPairs = 6'000'000;
AlignmentReport alignLyrics(QList<LyricLine>& lines, const QList<HeardWord>& heard);

// "Time the words again": the lines not changed or checked by hand
// (LyricLine::manual) are timed again from what was heard, as alignLyrics
// would; the hand-set lines stay exactly as they are and nothing is moved
// over them. A line keeps its old timing if the new one could not be found
// or would not fit. Returns how many lines changed (-1: too many words to
// match; nothing changed).
int retimeUnmarkedLines(QList<LyricLine>& lines, const QList<HeardWord>& heard, qint64 durationMs);

} // namespace maker
