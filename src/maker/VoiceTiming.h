#pragma once

#include "maker/LyricsAlignment.h"
#include "maker/SongLyrics.h"

#include <QList>
#include <QSet>
#include <QString>

// Timing the typed words to the singing itself (see
// docs/design/v0.2.0-modern-karaoke.md, "Acceptance fix 3"): the engine's
// word timer (packaging/maker/engine/fks_align.py) lays the words, exactly
// as typed and in their order, over the separated voice with an acoustic
// model (forced alignment) and gives every word a start, an end and a score.
// What the recogniser heard (LyricsAlignment.h) is a second, independent
// opinion: where both agree a word is sure; where they disagree it is
// marked to check; a line the voice timing cannot place with any
// confidence is never given its times (it keeps what listening found,
// marked to check, or stays without a time for the user).
namespace maker {

struct VoiceWord {
    qint64 startMs = -1;
    qint64 endMs = -1;
    double score = 0;  // the acoustic model's mean likelihood of the word's letters there, 0..1
};

// The word timer's result, one entry per word of every line (in order).
struct VoiceTiming {
    QList<QList<VoiceWord>> lines;
};

// What the word timer is given: every line's words, exactly as typed.
QByteArray wordsForVoiceTiming(const QList<LyricLine>& lines);

// Reads the word timer's result for exactly these lines (the same number
// of lines and of words in each, or nothing is used). lateMs: how much
// later than the song the voice that was timed plays (an MP3's start-up
// delay): taken off every time. Times must be in order and inside the song.
bool readVoiceTiming(const QByteArray& json, const QList<LyricLine>& lines, qint64 durationMs, qint64 lateMs,
                     VoiceTiming* timing, QString* error);

// A heard word and the voice timing of the same word agree when they start
// this close; they disagree beyond kDisagreeMs (in between: neither).
inline constexpr qint64 kAgreeMs = 500;
inline constexpr qint64 kDisagreeMs = 1000;
// A line whose words' mean score is at least this is placed by the voice
// timing even where nothing was heard to agree with it.
inline constexpr double kSureLineScore = 0.1;
// The confidence given to words: sure (agreed, or timed by the voice alone
// in a line placed with confidence), and to check.
inline constexpr double kAgreedConfidence = 0.95;
inline constexpr double kVoiceOnlyConfidence = 0.75;
inline constexpr double kToCheckConfidence = 0.3;

struct VoiceTimingReport {
    QList<int> timed;    // lines given the voice timing
    QList<int> notSure;  // lines the voice timing could not place (kept as they were, words marked to check)
    int words = 0;       // words in the timed lines
    int agreed = 0;      // of those, heard at the same place by the recogniser
    int wordsToCheck = 0;
};

// Gives `lines` (already timed from what was heard: alignLyrics) the voice
// timing where it can be trusted (see the top of this file). Lines set by
// hand (LyricLine::manual) are never touched. The words are never changed.
// Afterwards, timed lines keep their order and never overlap (a line the
// voice timing could not place loses its time rather than overlap one it
// did place).
VoiceTimingReport timeFromVoice(QList<LyricLine>& lines, const VoiceTiming& voice);

// timeFromVoice with the word timer's result file of a song being made (in
// song time), then tidyTimes. No file (the engine could not time the words
// to the singing): false, *error empty, `lines` as they were. A file that
// cannot be used: false with *error, `lines` as they were.
bool timeFromVoiceFile(QList<LyricLine>& lines, const QString& path, qint64 durationMs, VoiceTimingReport* report,
                       QString* error);

// ---- "Refine Timing Automatically" on a song already made ------------------

struct RefinedLine {
    enum class Kind {
        Better,   // new timing found, different from now: offered, chosen
        Same,     // new timing found, (almost) as now: nothing to change
        HandSet,  // a line set by hand: offered, not chosen unless asked
        NotSure,  // no timing could be trusted: left as it is
    };
    int line = -1;
    Kind kind = Kind::NotSure;
    LyricLine before;
    LyricLine after;     // the proposal (before, for NotSure)
    qint64 moveMs = 0;   // the most any word (or the line) would move
    bool chosen = false;
};

// Differences smaller than this are "the same" (a frame or two).
inline constexpr qint64 kSameTimingMs = 40;

// The timing the whole song would get now (from what was heard and the
// voice timing, as when it is made), line by line, next to its timing now.
// `lyrics` is not changed.
QList<RefinedLine> refinedTiming(const SongLyrics& lyrics, const QList<HeardWord>& heard, const VoiceTiming& voice);

// Puts the chosen proposals in place (only times; every word stays). A
// chosen line that would then overlap or come out of order with a line kept
// as it is keeps its old timing (*givenWay counts them). Returns how many
// lines changed.
int applyRefinedTiming(QList<LyricLine>& lines, const QList<RefinedLine>& proposal, int* givenWay = nullptr);

} // namespace maker
