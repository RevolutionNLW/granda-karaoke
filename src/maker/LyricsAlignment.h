#pragma once

#include "maker/SongLyrics.h"

#include <QByteArray>
#include <QList>
#include <QMap>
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

// Two lists of words (normalised) lined up with the fewest changes (a word
// changed, left out or added): for each word of `a`, the index of the word
// of `b` standing in its place (the same word or another), or -1. Lists
// longer than kMaxLineUpPairs pairs together are not lined up (all -1).
inline constexpr qint64 kMaxLineUpPairs = 1000000;
QList<int> lineUpWords(const QStringList& a, const QStringList& b);

// Lines the computer wrote, checked against a second listening (whisper with
// other settings, heard-check.json): a word the second listening heard as
// another word, or not at all, while it heard other words of that line, is
// marked as not sure (confidence below kNotSureConfidence, so the review
// asks for it to be checked). The words themselves are never changed. Lines
// where the second listening heard nothing are left as they are. Returns how
// many words were marked.
int markWordsHeardDifferently(QList<LyricLine>& lines, const QList<HeardWord>& check);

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

// ---- Listening again, part by part ----------------------------------------
//
// The first listening goes over the whole voice with speech detection on
// (so nothing is "heard" in the music between the singing). Speech detection
// is made for talking: long sung notes ("Oh...") can be taken for no voice
// at all, and everything sung in them is then never heard. The parts where
// that happened are listened to again on their own, without it.

// [from, to) in song time (ms), as BeatTracker's TimeSpan.
using TimeSpan = std::pair<qint64, qint64>;

// Parts to listen to again: around each run of lines the first timing left
// untimed (from the timed line before to the timed line after), where the
// voice sings; and anywhere the voice sings at least kMissedVoiceMs with no
// word heard. `voice`: where the separated voice is heard (voiceActivity).
// Padded, joined when close, in order; at most kMaxPartsAgain.
inline constexpr qint64 kMissedVoiceMs = 2000;
inline constexpr int kMaxPartsAgain = 24;
QList<TimeSpan> partsToListenAgain(const QList<LyricLine>& timed, const QList<TimeSpan>& voice,
                                   const QList<HeardWord>& heard, qint64 durationMs);

// What was heard listening to `parts` again (song time) in place of what the
// first listening heard in them; outside the parts, the first listening's
// words. A part heard again with nothing in it keeps the first words.
QList<HeardWord> mergeHeard(const QList<HeardWord>& first, const QList<HeardWord>& again,
                            const QList<TimeSpan>& parts);

// What listening again heard, kept between the job and the window: the
// parts listened to and the words heard in them (song time).
bool writeHeardAgain(const QString& path, const QList<TimeSpan>& parts, const QList<HeardWord>& heard);
bool readHeardAgain(const QString& path, QList<TimeSpan>* parts, QList<HeardWord>* heard);

// What one part heard (its whisper.cpp JSON, without speech detection, in
// the part's own time) in song time: shifted by `offsetMs`, only the words
// that start inside [fromMs, toMs). Nothing when the recogniser heard more
// words than can be sung in the part (it got stuck repeating itself).
QList<HeardWord> heardInPart(const QByteArray& json, qint64 offsetMs, qint64 fromMs, qint64 toMs,
                             QString* error = nullptr);

// What the first listening heard with what listening again heard (the
// job's heard-again file, when there is one) put in its parts; *partsAgain:
// how many parts were listened to again. No file: nothing was listened to
// again. A file that cannot be read: *error, and the first words alone.
// Used wherever a song is made (the window, fks-make-song, the packaged
// check), so all time the same words.
QList<HeardWord> withHeardAgain(const QList<HeardWord>& first, const QString& heardAgainPath,
                                int* partsAgain = nullptr, QString* error = nullptr);

// ---- Timing the words of lines placed by hand ------------------------------
//
// The user puts a line's start where it is sung; the words are then timed
// from the voice: each line is listened to on its own (from a little before
// its start to the next line's start), its words matched to what was heard
// as alignLyrics does, and fitted after the start, which stays exactly where
// it is (and so does every other line). The words are never changed; a
// word not heard is timed between its neighbours and marked not heard
// (confidence 0); a line too little of which was heard is left as it was.

// A line placed by hand whose words have never been timed to the singing:
// none heard or set one by one, and spread out by the program when it was
// placed (LyricLine::wordsSpread; for older projects, see the .cpp).
bool wordsNeedTiming(const LyricLine& line);

// What to listen to for timing the words of `lines` (timed ones only).
// Each line's part runs from kListenBeforeMs before its start to the next
// timed line's start (at most what its words could take). Each line is
// listened to on its own (in a long stretch the recogniser can pass over
// what it hears in a short one: "Oh, oh, oh...") and with the lines next
// to it (a whole phrase is heard better than a piece of it); each line then
// takes whichever fits its words better.
inline constexpr qint64 kListenBeforeMs = 600;
struct WordTimingPlan {
    QList<TimeSpan> parts;              // to listen to, in order
    QMap<int, QList<int>> partsOfLine;  // line -> the parts that hold it
};
WordTimingPlan wordTimingParts(const SongLyrics& lyrics, const QList<int>& lines);

struct WordTimingReport {
    QList<int> timed;        // lines whose words were timed
    QList<int> notHeard;     // lines too little of which was heard (left as they were)
    int words = 0;           // words in the timed lines
    int wordsToCheck = 0;    // of those, not heard or not sure
    int startsOff = 0;       // timed lines whose singing seems to start well after the line's start
};
// heardByPart: what was heard in each of plan.parts (song time).
WordTimingReport timeWordsFromStarts(SongLyrics& lyrics, const WordTimingPlan& plan,
                                     const QList<QList<HeardWord>>& heardByPart);

// A word heard for less than this is not sure (the recogniser's times
// bunch up on a sound sung over and over).
inline constexpr qint64 kShortestHeardWordMs = 60;

} // namespace maker
