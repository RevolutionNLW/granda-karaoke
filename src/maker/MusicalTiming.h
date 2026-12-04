#pragma once

#include "maker/SongLyrics.h"

#include <QList>
#include <QString>
#include <QtGlobal>

#include <optional>

// The musical timing of a song made by the Karaoke Song Maker (see
// docs/design/v0.2.0-modern-karaoke.md, stage C): where the beats are, the
// time signature, the count-in dots before vocal entrances and the
// instrumental sections. Found automatically; every part can be set by hand,
// and what was set by hand is kept when the automatic part is done again.
// All times are milliseconds of the original recording (as the project's
// lyrics); the MP3's start-up delay is added only when the song is written.
namespace maker {

struct Meter {
    int beatsPerBar = 4;  // the time signature's upper number
    int noteValue = 4;    // its lower number

    QString text() const;  // "4/4"
    // 6/8, 9/8, 12/8: beats grouped in threes, counted in dotted quarters.
    bool compound() const { return noteValue == 8 && beatsPerBar >= 6 && beatsPerBar % 3 == 0; }
    // The beats one counts (and taps) in a bar: 4/4 4, 3/4 3, 6/8 2, 9/8 3, 12/8 4.
    int pulsesPerBar() const { return compound() ? beatsPerBar / 3 : beatsPerBar; }

    static std::optional<Meter> fromText(const QString& text);
    // The time signatures offered in the editor.
    static QList<Meter> offered();
    bool operator==(const Meter&) const = default;
};

// One counted beat ("pulse": the dotted quarter in 6/8) at a time.
struct BeatAnchor {
    int beat = 0;
    qint64 ms = 0;
    bool manual = false;  // placed by hand (kept when the beats are found again)
};

// Beat number -> time, straight between anchors (a steady tempo is two
// anchors; a drifting one has more), carried on at the nearest tempo before
// the first and after the last.
struct TimingMap {
    Meter meter;
    int downbeat = 0;            // the number of a beat that begins a bar
    QList<BeatAnchor> anchors;   // increasing in beat and in time; fewer than 2: no beat grid
    double confidence = 0;       // how clearly a steady beat was heard, 0..1
    double meterConfidence = 0;  // how sure the time signature is, 0..1
    bool tempoManual = false;    // tempo and grid set by hand: kept when the beats are found again
    bool meterManual = false;    // time signature (and bar start) set by hand

    bool hasGrid() const { return anchors.size() >= 2; }
    double beatAt(qint64 ms) const;   // fractional beat number at a time
    qint64 msAt(double beat) const;   // time of a (fractional) beat number
    double bpmAt(qint64 ms) const;    // local tempo in counted beats a minute
    double averageBpm() const;
    bool isDownbeat(int beat) const;
};

// Local tempo limits for anything set by hand or found (counted beats a minute).
inline constexpr double kMinBpm = 20;
inline constexpr double kMaxBpm = 400;

// A steady tempo through `gridMs` (which begins a bar), covering the song.
TimingMap steadyGrid(double bpm, qint64 gridMs, qint64 durationMs, const Meter& meter);

// Tap Tempo: the tempo and a beat time from taps on the beat (times of the
// song). Needs at least four steady taps; a missed tap is allowed for.
struct TapTempo {
    double bpm = 0;
    qint64 beatMs = 0;     // the last tap's place on the fitted grid
    double unevenMs = 0;   // how far taps were from a steady beat (RMS)
};
std::optional<TapTempo> tempoFromTaps(const QList<qint64>& tapsMs, QString* why);

// Tap to Align: the whole grid moved so its beats fall where the taps are
// (tempo kept). Needs at least two taps.
std::optional<TimingMap> alignedToTaps(const TimingMap& map, const QList<qint64>& tapsMs, QString* why);

// "This beat is here": beat `beat` is moved to `ms` and kept there (a
// manual anchor). The beats between it and the nearest other manual anchors
// are spread evenly; beyond the outermost manual anchors they move with it.
// False (map unchanged) if that would make the tempo impossible.
bool setBeatTime(TimingMap& map, int beat, qint64 ms, QString* why);
// A manual anchor given back to the automatic grid (a steady grid's anchor
// is removed if two others remain).
bool releaseBeat(TimingMap& map, int beat);

// The beats found again (`found`) with what was set by hand in `current`
// kept: a hand-set tempo stays as it is; manual anchors are placed on the
// new grid; a hand-set time signature and bar start stay.
TimingMap mergedTiming(const TimingMap& found, const TimingMap& current);

// Count-in dots before a vocal entrance. A dot goes on each counted beat;
// the last goes on the beat of the entrance (or just before it, for words
// that come in before the beat), so the singer comes in as the dots run out.
struct CountIn {
    qint64 entranceMs = 0;  // the singing it leads into
    int dots = 0;           // 0: one bar's worth (defaultCountInDots)
    bool manual = false;    // made, moved or resized by hand: kept when redone automatically
    bool enabled = true;    // false: switched off by hand (kept, so it is not made again)
};

// One bar of counted beats, at least three: 4/4 4, 3/4 3, 5/4 5, 6/8 and
// 2/4 and 2/2 4 (two bars), 9/8 3, 12/8 4.
int defaultCountInDots(const Meter& meter);
inline constexpr int kMaxCountInDots = 16;

// When each dot goes (ascending; the last at or before the entrance). Empty
// without a beat grid or for a switched-off count-in.
QList<qint64> countInDotTimes(const CountIn& countIn, const TimingMap& map);
// When the dots appear: one beat before the first one goes.
qint64 countInShownFromMs(const QList<qint64>& dotTimes);

// A gap in the singing at least this long gets a count-in (as does the
// first line).
inline constexpr qint64 kCountInGapMs = 4000;
// Dots never appear until this long after the last words before them.
inline constexpr qint64 kCountInClearMs = 150;
// Words this much before an entrance still belong to it (not to the singing
// before the count-in).
inline constexpr qint64 kCountInEntranceSlackMs = 100;
// The highest beat number a song can have (two hours at 400 a minute, and
// room to spare).
inline constexpr int kMaxBeatNumber = 100000;

// The count-ins for the lyrics on the beat grid: the hand-made and switched-
// off ones in `current` are kept; the others are made again (the first line,
// and lines after a gap of kCountInGapMs; fewer dots when there is less
// room, none below two). Sorted by entrance.
QList<CountIn> automaticCountIns(const SongLyrics& lyrics, const TimingMap& map, const QList<CountIn>& current);

// The dots as written into the song: those that would show while the
// words before are still being sung (or within kCountInClearMs of them) are
// left out, and none if fewer than two remain. The count-in itself is not
// changed: one set by hand stays as it was (and is flagged for review).
QList<qint64> clearCountInDotTimes(const CountIn& countIn, const TimingMap& map, const SongLyrics& lyrics);

// True if the dots show while words are still being sung.
bool countInOverlapsSinging(const CountIn& countIn, const TimingMap& map, const SongLyrics& lyrics,
                            qint64 toleranceMs = 100);

// A part of the song: an instrumental break, or a structure label from typed
// lyrics ("Verse", "Chorus", ...).
struct SongSection {
    QString kind;   // "instrumental", "verse", "chorus", "bridge", "intro", "outro", ...
    QString label;  // what is shown ("Instrumental", "Chorus 2")
    qint64 startMs = 0;
    qint64 endMs = 0;
    bool manual = false;
};

// A gap in the singing at least this long is an instrumental section.
inline constexpr qint64 kInstrumentalGapMs = 8000;

// Instrumental sections for the gaps in the lyrics, with the hand-made
// sections in `current` kept (automatic ones that would overlap them are
// left out). Sorted by start.
QList<SongSection> automaticSections(const SongLyrics& lyrics, const QList<SongSection>& current);

} // namespace maker
