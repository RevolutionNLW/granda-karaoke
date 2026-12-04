#include "maker/MusicalTiming.h"

#include <QRegularExpression>

#include <algorithm>
#include <optional>
#include <limits>
#include <cmath>

namespace maker {

// ---- Meter ------------------------------------------------------------------

QString Meter::text() const
{
    return QStringLiteral("%1/%2").arg(beatsPerBar).arg(noteValue);
}

std::optional<Meter> Meter::fromText(const QString& text)
{
    static const QRegularExpression pattern(QStringLiteral("^\\s*(\\d{1,2})\\s*/\\s*(\\d{1,2})\\s*$"));
    const QRegularExpressionMatch match = pattern.match(text);
    if (!match.hasMatch())
        return std::nullopt;
    const int upper = match.captured(1).toInt();
    const int lower = match.captured(2).toInt();
    if (upper < 1 || upper > 16 || (lower != 2 && lower != 4 && lower != 8 && lower != 16))
        return std::nullopt;
    return Meter{upper, lower};
}

QList<Meter> Meter::offered()
{
    return {{4, 4}, {3, 4}, {2, 4}, {6, 8}, {9, 8}, {12, 8}, {5, 4}, {2, 2}};
}

// ---- Timing map -------------------------------------------------------------

namespace {

// The segment (index of its first anchor) used for a time or a beat.
int segmentForMs(const QList<BeatAnchor>& a, qint64 ms)
{
    const auto it = std::upper_bound(a.begin(), a.end(), ms, [](qint64 t, const BeatAnchor& x) { return t < x.ms; });
    return std::clamp(int(it - a.begin()) - 1, 0, int(a.size()) - 2);
}

int segmentForBeat(const QList<BeatAnchor>& a, double beat)
{
    const auto it =
        std::upper_bound(a.begin(), a.end(), beat, [](double b, const BeatAnchor& x) { return b < double(x.beat); });
    return std::clamp(int(it - a.begin()) - 1, 0, int(a.size()) - 2);
}

double bpmOf(const BeatAnchor& a, const BeatAnchor& b)
{
    return 60000.0 * double(b.beat - a.beat) / double(b.ms - a.ms);
}

// Every segment goes forward at a possible tempo.
bool plausible(const QList<BeatAnchor>& a, QString* why)
{
    for (int i = 1; i < a.size(); ++i) {
        if (a[i].beat <= a[i - 1].beat || a[i].ms <= a[i - 1].ms) {
            if (why)
                *why = QStringLiteral("the beats would go out of order");
            return false;
        }
        const double bpm = bpmOf(a[i - 1], a[i]);
        if (bpm < kMinBpm || bpm > kMaxBpm) {
            if (why)
                *why = QStringLiteral("that would make the tempo %1 beats a minute").arg(qRound(bpm));
            return false;
        }
    }
    return true;
}

// A (fractional) beat number as a whole one, if it is one a song can have.
std::optional<int> beatNumber(double beat)
{
    if (!std::isfinite(beat) || std::abs(beat) > double(kMaxBeatNumber))
        return std::nullopt;
    return int(beat);
}

// No beat before the start of the song, no negative beat numbers.
void normalise(TimingMap& m)
{
    if (!m.hasGrid())
        return;
    while (m.anchors.size() > 2 && m.anchors[1].ms <= 0)
        m.anchors.removeFirst();
    if (m.anchors[0].ms < 0) {
        const std::optional<int> first = beatNumber(std::ceil(m.beatAt(0) - 1e-9));
        const qint64 at = first ? m.msAt(*first) : 0;
        if (first && *first < m.anchors[1].beat && at < m.anchors[1].ms)
            m.anchors[0] = BeatAnchor{*first, std::max<qint64>(0, at), m.anchors[0].manual};
    }
    if (m.anchors[0].beat < 0) {
        const int shift = -m.anchors[0].beat;
        for (BeatAnchor& a : m.anchors)
            a.beat += shift;
        m.downbeat += shift;
    }
}

double median(QList<double> values)
{
    std::sort(values.begin(), values.end());
    const qsizetype n = values.size();
    return n % 2 ? values[n / 2] : (values[n / 2 - 1] + values[n / 2]) / 2;
}

} // namespace

double TimingMap::beatAt(qint64 ms) const
{
    if (!hasGrid())
        return 0;
    const int i = segmentForMs(anchors, ms);
    const BeatAnchor& a = anchors[i];
    const BeatAnchor& b = anchors[i + 1];
    return double(a.beat) + double(ms - a.ms) * double(b.beat - a.beat) / double(b.ms - a.ms);
}

qint64 TimingMap::msAt(double beat) const
{
    if (!hasGrid())
        return 0;
    const int i = segmentForBeat(anchors, beat);
    const BeatAnchor& a = anchors[i];
    const BeatAnchor& b = anchors[i + 1];
    return a.ms + std::llround((beat - double(a.beat)) * double(b.ms - a.ms) / double(b.beat - a.beat));
}

double TimingMap::bpmAt(qint64 ms) const
{
    if (!hasGrid())
        return 0;
    const int i = segmentForMs(anchors, ms);
    return bpmOf(anchors[i], anchors[i + 1]);
}

double TimingMap::averageBpm() const
{
    return hasGrid() ? bpmOf(anchors.first(), anchors.last()) : 0;
}

bool TimingMap::isDownbeat(int beat) const
{
    const int p = std::max(1, meter.pulsesPerBar());
    return ((beat - downbeat) % p + p) % p == 0;
}

TimingMap steadyGrid(double bpm, qint64 gridMs, qint64 durationMs, const Meter& meter)
{
    TimingMap m;
    m.meter = meter;
    bpm = std::clamp(bpm, kMinBpm, kMaxBpm);
    const double period = 60000.0 / bpm;
    const double k = std::floor(double(std::max<qint64>(0, gridMs)) / period);
    const double first = double(std::max<qint64>(0, gridMs)) - k * period;
    const int last = std::max(1, int(std::ceil((double(std::max(durationMs, gridMs)) - first) / period)));
    m.anchors = {BeatAnchor{0, std::llround(first), false}, BeatAnchor{last, std::llround(first + last * period), false}};
    m.downbeat = int(k);
    m.confidence = 1.0;
    m.tempoManual = true;
    return m;
}

std::optional<TapTempo> tempoFromTaps(const QList<qint64>& tapsMs, QString* why)
{
    const auto fail = [why](const QString& text) -> std::optional<TapTempo> {
        if (why)
            *why = text;
        return std::nullopt;
    };
    QList<qint64> taps = tapsMs;
    std::sort(taps.begin(), taps.end());
    taps.erase(std::unique(taps.begin(), taps.end()), taps.end());
    if (taps.size() < 4)
        return fail(QStringLiteral("tap at least four beats"));
    QList<double> gaps;
    for (int i = 1; i < taps.size(); ++i)
        gaps.append(double(taps[i] - taps[i - 1]));
    const double typical = median(gaps);
    if (typical < 60000.0 / kMaxBpm || typical > 60000.0 / kMinBpm)
        return fail(QStringLiteral("the taps were too fast or too slow"));
    // Beat numbers: a gap of about two beats is a missed tap.
    QList<double> index{0};
    for (const double g : gaps) {
        const double beats = std::max(1.0, std::round(g / typical));
        if (beats > 2)
            return fail(QStringLiteral("there was a pause in the tapping: tap again"));
        index.append(index.last() + beats);
    }
    // Least squares: time = a + b * index.
    const double n = double(taps.size());
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    for (int i = 0; i < taps.size(); ++i) {
        sx += index[i];
        sy += double(taps[i]);
        sxx += index[i] * index[i];
        sxy += index[i] * double(taps[i]);
    }
    const double b = (n * sxy - sx * sy) / (n * sxx - sx * sx);
    const double a = (sy - b * sx) / n;
    double squares = 0;
    for (int i = 0; i < taps.size(); ++i) {
        const double r = double(taps[i]) - (a + b * index[i]);
        squares += r * r;
    }
    const double rms = std::sqrt(squares / n);
    if (!(b > 0) || rms > 0.12 * b)
        return fail(QStringLiteral("the taps were uneven: tap again, steadily"));
    const double bpm = 60000.0 / b;
    if (bpm < kMinBpm || bpm > kMaxBpm)
        return fail(QStringLiteral("the taps were too fast or too slow"));
    return TapTempo{bpm, std::llround(a + b * index.last()), rms};
}

std::optional<TimingMap> alignedToTaps(const TimingMap& map, const QList<qint64>& tapsMs, QString* why)
{
    if (!map.hasGrid()) {
        if (why)
            *why = QStringLiteral("there is no beat to align yet: use Tap Tempo first");
        return std::nullopt;
    }
    if (tapsMs.size() < 2) {
        if (why)
            *why = QStringLiteral("tap at least two beats");
        return std::nullopt;
    }
    QList<double> offsets;
    for (const qint64 t : tapsMs)
        offsets.append(double(t - map.msAt(std::round(map.beatAt(t)))));
    const qint64 shift = std::llround(median(offsets));
    TimingMap m = map;
    for (BeatAnchor& a : m.anchors)
        a.ms += shift;
    m.tempoManual = true;
    normalise(m);
    if (!plausible(m.anchors, why))
        return std::nullopt;
    return m;
}

bool setBeatTime(TimingMap& map, int beat, qint64 ms, QString* why)
{
    if (!map.hasGrid()) {
        if (why)
            *why = QStringLiteral("there is no beat grid yet");
        return false;
    }
    TimingMap m = map;
    const qint64 old = m.msAt(beat);
    auto it = std::lower_bound(m.anchors.begin(), m.anchors.end(), beat,
                               [](const BeatAnchor& a, int b) { return a.beat < b; });
    int idx = int(it - m.anchors.begin());
    if (it == m.anchors.end() || it->beat != beat)
        m.anchors.insert(idx, BeatAnchor{beat, old, false});
    const QList<BeatAnchor> original = m.anchors;
    int left = -1, right = -1;
    for (int j = idx - 1; j >= 0 && left < 0; --j)
        if (original[j].manual)
            left = j;
    for (int j = idx + 1; j < original.size() && right < 0; ++j)
        if (original[j].manual)
            right = j;
    const qint64 delta = ms - old;
    for (int j = 0; j < m.anchors.size(); ++j) {
        const BeatAnchor& o = original[j];
        if (j < idx) {
            if (left < 0)
                m.anchors[j].ms = o.ms + delta;
            else if (j > left)
                m.anchors[j].ms = original[left].ms
                                  + std::llround(double(o.ms - original[left].ms) * double(ms - original[left].ms)
                                                 / double(old - original[left].ms));
        } else if (j > idx) {
            if (right < 0)
                m.anchors[j].ms = o.ms + delta;
            else if (j < right)
                m.anchors[j].ms = original[right].ms
                                  - std::llround(double(original[right].ms - o.ms) * double(original[right].ms - ms)
                                                 / double(original[right].ms - old));
        }
    }
    m.anchors[idx] = BeatAnchor{beat, ms, true};
    if (ms < 0) {
        if (why)
            *why = QStringLiteral("a beat cannot be before the start of the song");
        return false;
    }
    if (!plausible(m.anchors, why))
        return false;
    normalise(m);
    map = m;
    return true;
}

bool releaseBeat(TimingMap& map, int beat)
{
    for (int i = 0; i < map.anchors.size(); ++i) {
        if (map.anchors[i].beat != beat || !map.anchors[i].manual)
            continue;
        if (map.anchors.size() > 2)
            map.anchors.removeAt(i);
        else
            map.anchors[i].manual = false;
        return true;
    }
    return false;
}

TimingMap mergedTiming(const TimingMap& found, const TimingMap& current)
{
    // The current grid, with the found time signature unless one was set.
    const auto keptCurrent = [&] {
        TimingMap m = current;
        if (!current.meterManual && found.hasGrid() && m.hasGrid()) {
            m.meter = found.meter;
            m.meterConfidence = found.meterConfidence;
            if (const auto d = beatNumber(std::round(m.beatAt(found.msAt(found.downbeat)))))
                m.downbeat = *d;
        }
        return m;
    };
    if ((current.tempoManual && current.hasGrid()) || !found.hasGrid())
        return keptCurrent();
    // Every beat placed by hand goes on the found grid, in order, each on
    // its own beat. If they cannot all be kept (the found tempo is far from
    // the one they show), what was set by hand wins: the grid stays as it is.
    TimingMap m = found;
    int previous = std::numeric_limits<int>::min();
    for (const BeatAnchor& a : current.anchors) {
        if (!a.manual)
            continue;
        const std::optional<int> beat = beatNumber(std::round(m.beatAt(a.ms)));
        if (!beat || *beat <= previous || !setBeatTime(m, *beat, a.ms, nullptr))
            return keptCurrent();
        previous = *beat;
    }
    for (const BeatAnchor& a : current.anchors) {
        if (a.manual && m.msAt(std::round(m.beatAt(a.ms))) != a.ms)
            return keptCurrent();
    }
    if (current.meterManual) {
        m.meter = current.meter;
        m.meterManual = true;
        m.meterConfidence = 1.0;
        if (current.hasGrid())
            if (const auto d = beatNumber(std::round(m.beatAt(current.msAt(current.downbeat)))))
                m.downbeat = *d;
    }
    return m;
}

// ---- Count-ins --------------------------------------------------------------

int defaultCountInDots(const Meter& meter)
{
    const int p = std::max(1, meter.pulsesPerBar());
    return std::clamp(p < 3 ? 2 * p : p, 2, 8);
}

QList<qint64> countInDotTimes(const CountIn& countIn, const TimingMap& map)
{
    QList<qint64> dots;
    if (!countIn.enabled || !map.hasGrid())
        return dots;
    const int n = std::clamp(countIn.dots > 0 ? countIn.dots : defaultCountInDots(map.meter), 1, kMaxCountInDots);
    // Words a little before the beat (a fifth of one) still come in on it.
    const std::optional<int> go = beatNumber(std::floor(map.beatAt(countIn.entranceMs) + 0.2));
    if (!go)
        return dots;
    for (int k = n - 1; k >= 0; --k) {
        const qint64 t = std::min(map.msAt(*go - k), countIn.entranceMs);
        if (t >= 0 && (dots.isEmpty() || t > dots.last()))
            dots.append(t);
    }
    return dots;
}

qint64 countInShownFromMs(const QList<qint64>& dotTimes)
{
    if (dotTimes.isEmpty())
        return -1;
    const qint64 beat = dotTimes.size() > 1 ? dotTimes[1] - dotTimes[0] : 600;
    return dotTimes.first() - beat;
}

QList<CountIn> automaticCountIns(const SongLyrics& lyrics, const TimingMap& map, const QList<CountIn>& current)
{
    QList<CountIn> out;
    for (const CountIn& c : current) {
        if (c.manual || !c.enabled)
            out.append(c);
    }
    if (map.hasGrid()) {
        const QList<CountIn> kept = out;
        qint64 previousEnd = -1;  // no words yet
        for (const LyricLine& line : lyrics.lines) {
            if (line.startMs < 0 || line.endMs < 0)
                continue;
            const bool first = previousEnd < 0;
            const qint64 floor = first ? 0 : previousEnd + kCountInClearMs;
            const bool due = first || line.startMs - previousEnd >= kCountInGapMs;
            previousEnd = std::max(previousEnd, line.endMs);
            if (!due)
                continue;
            const double beatMs = 60000.0 / std::max(kMinBpm, map.bpmAt(line.startMs));
            const qint64 near = std::max<qint64>(600, std::llround(beatMs));
            const bool chosen = std::any_of(kept.begin(), kept.end(), [&](const CountIn& c) {
                return std::llabs(c.entranceMs - line.startMs) <= near;
            });
            if (chosen)
                continue;
            for (int n = defaultCountInDots(map.meter); n >= 2; --n) {
                const CountIn candidate{line.startMs, n, false, true};
                const QList<qint64> dots = countInDotTimes(candidate, map);
                if (dots.size() == n && countInShownFromMs(dots) >= floor) {
                    out.append(candidate);
                    break;
                }
            }
        }
    }
    std::stable_sort(out.begin(), out.end(),
                     [](const CountIn& a, const CountIn& b) { return a.entranceMs < b.entranceMs; });
    return out;
}

QList<qint64> clearCountInDotTimes(const CountIn& countIn, const TimingMap& map, const SongLyrics& lyrics)
{
    QList<qint64> dots = countInDotTimes(countIn, map);
    if (dots.isEmpty())
        return dots;
    // The singing before this entrance (the line it leads into excluded).
    qint64 floor = 0;
    bool before = false;
    for (const LyricLine& line : lyrics.lines) {
        if (line.startMs >= 0 && line.endMs >= 0 && line.startMs < countIn.entranceMs - kCountInEntranceSlackMs) {
            floor = std::max(floor, line.endMs + kCountInClearMs);
            before = true;
        }
    }
    if (!before)
        floor = 0;
    while (dots.size() >= 2 && countInShownFromMs(dots) < floor)
        dots.removeFirst();
    if (dots.size() < 2)
        dots.clear();
    return dots;
}

bool countInOverlapsSinging(const CountIn& countIn, const TimingMap& map, const SongLyrics& lyrics, qint64 toleranceMs)
{
    const QList<qint64> dots = countInDotTimes(countIn, map);
    if (dots.isEmpty())
        return false;
    const qint64 shown = countInShownFromMs(dots);
    return std::any_of(lyrics.lines.begin(), lyrics.lines.end(), [&](const LyricLine& line) {
        return line.startMs >= 0 && line.endMs >= 0 && line.startMs < countIn.entranceMs - toleranceMs
               && line.endMs > shown + toleranceMs;
    });
}

// ---- Sections ---------------------------------------------------------------

QList<SongSection> automaticSections(const SongLyrics& lyrics, const QList<SongSection>& current)
{
    QList<SongSection> out;
    for (const SongSection& s : current) {
        if (s.manual)
            out.append(s);
    }
    const QList<SongSection> kept = out;
    qint64 previousEnd = -1;
    for (const LyricLine& line : lyrics.lines) {
        if (line.startMs < 0 || line.endMs < 0)
            continue;
        if (previousEnd >= 0 && line.startMs - previousEnd >= kInstrumentalGapMs) {
            const SongSection gap{QStringLiteral("instrumental"), QStringLiteral("Instrumental"), previousEnd,
                                  line.startMs, false};
            const bool clash = std::any_of(kept.begin(), kept.end(), [&gap](const SongSection& s) {
                return gap.startMs < s.endMs && s.startMs < gap.endMs;
            });
            if (!clash)
                out.append(gap);
        }
        previousEnd = std::max(previousEnd, line.endMs);
    }
    std::stable_sort(out.begin(), out.end(),
                     [](const SongSection& a, const SongSection& b) { return a.startMs < b.startMs; });
    return out;
}

} // namespace maker
