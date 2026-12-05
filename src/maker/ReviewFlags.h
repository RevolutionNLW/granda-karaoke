#pragma once

#include "maker/KaraokeProject.h"

#include <QList>
#include <QString>
#include <QtGlobal>

// What the Song Maker asks the user to check (see
// docs/design/v0.2.0-modern-karaoke.md, stage E): worked out from the
// project as it is now, never stored. A line changed or checked by hand
// (LyricLine::manual) is not flagged again (except for having no time);
// anything else the user says is right is remembered in
// KaraokeProject::checked by its key.
namespace maker {

enum class FlagKind {
    NoTime,        // a line with no time yet
    NotSure,       // words that may be misheard, or were not heard (times guessed)
    Repeated,      // the same words over and over (the computer may have got stuck)
    OddTiming,     // too quick to sing, or a word or line lasting very long
    NoVoice,       // a line shown where no singing is heard
    MissingWords,  // singing heard where there are no words
    LongLine,      // too long to read comfortably
    ShortLine,     // a scrap that may belong to the line before
    Beat,          // no beat found, or not heard clearly
    CountIn,       // count-in dots that would show over singing
    Sound,         // the music clipped (distorted) in places, or very quiet
};

struct ReviewFlag {
    FlagKind kind = FlagKind::NoTime;
    int line = -1;     // the line it is about (-1: the song, or between lines)
    int word = -1;     // the first word concerned (-1: the whole line)
    int countIn = -1;  // index into KaraokeProject::countIns
    qint64 fromMs = -1;  // where in the song (song time), if known
    qint64 toMs = -1;
    QString text;      // what to check, in plain words
    QString key;       // remembered when "it is right" (empty: a line flag, or cannot be dismissed)

    // "It is right" can be said (a line with no time must be given one).
    bool canBeChecked() const { return kind != FlagKind::NoTime; }
};

// Thresholds (also used by tests).
inline constexpr double kNotSureConfidence = 0.5;
inline constexpr int kLongLineLetters = 34;      // two rows of a CD+G screen
inline constexpr qint64 kMissingWordsMs = 2000;  // singing at least this long without words
inline constexpr double kUnclearBeat = 0.35;

// In song order (the song's own flags first). Bounded: at most one flag of
// a kind per line.
QList<ReviewFlag> reviewFlags(const KaraokeProject& project);

// "It is right": a line flag marks its line as checked by hand (so it is
// also kept when the words are timed again); others are remembered by key.
// False if it cannot be (or already was).
bool markChecked(KaraokeProject& project, const ReviewFlag& flag);

} // namespace maker
