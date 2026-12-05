#include "maker/LyricsEditing.h"

#include <algorithm>
#include <limits>

namespace maker {

namespace {

bool valid(const SongLyrics& lyrics, int line)
{
    return line >= 0 && line < lyrics.lines.size();
}

bool timed(const LyricLine& line)
{
    return line.startMs >= 0 && line.endMs > line.startMs;
}

// The end of the nearest timed line before, or 0.
qint64 roomFrom(const SongLyrics& lyrics, int line)
{
    for (int i = line - 1; i >= 0; --i) {
        if (timed(lyrics.lines[i]))
            return lyrics.lines[i].endMs;
    }
    return 0;
}

// The start of the nearest timed line after, or the song's end.
qint64 roomTo(const SongLyrics& lyrics, int line)
{
    for (int i = line + 1; i < lyrics.lines.size(); ++i) {
        if (timed(lyrics.lines[i]))
            return lyrics.lines[i].startMs;
    }
    return lyrics.durationMs > 0 ? lyrics.durationMs : std::numeric_limits<qint64>::max() / 4;
}

// Words kept inside the line, in order, each at least kMinWordMs where the
// line allows it, each ending by the next one's start.
void fitWords(LyricLine& line)
{
    const int n = int(line.words.size());
    if (n == 0 || !timed(line))
        return;
    const qint64 span = line.endMs - line.startMs;
    const qint64 least = std::min<qint64>(kMinWordMs, span / n);
    for (int k = 0; k < n; ++k) {
        TimedWord& w = line.words[k];
        const qint64 floor = k == 0 ? line.startMs : line.words[k - 1].startMs + least;
        const qint64 ceiling = line.endMs - least * (n - k);
        w.startMs = std::clamp(w.startMs, floor, std::max(floor, ceiling));
    }
    line.words[0].startMs = line.startMs;
    for (int k = 0; k < n; ++k) {
        TimedWord& w = line.words[k];
        const qint64 next = k + 1 < n ? line.words[k + 1].startMs : line.endMs;
        if (w.endMs < w.startMs || w.endMs > next)
            w.endMs = next;
    }
    line.words.last().endMs = line.endMs;
}

// Changed (or checked) by hand: kept as it is from now on, and whatever the
// computer guessed in it counts as checked.
void setByHand(LyricLine& line)
{
    line.manual = true;
    line.wordsTimedByListening = false;
}

void untime(LyricLine& line)
{
    line.startMs = line.endMs = -1;
    for (TimedWord& w : line.words)
        w.startMs = w.endMs = -1;
}

} // namespace

void completeLineWords(LyricLine& line)
{
    if (!timed(line) || line.words.isEmpty())
        return;
    SongLyrics one;
    one.durationMs = line.endMs;
    one.lines = {line};
    if (completeTimes(one, nullptr))
        line = one.lines.first();
}

bool moveLine(SongLyrics& lyrics, int index, qint64 startMs)
{
    if (!valid(lyrics, index))
        return false;
    LyricLine& line = lyrics.lines[index];
    if (!timed(line))
        return placeLine(lyrics, index, startMs);
    completeLineWords(line);
    const qint64 length = line.endMs - line.startMs;
    const qint64 from = roomFrom(lyrics, index), to = roomTo(lyrics, index);
    if (to - from < length)
        return false;
    const qint64 delta = std::clamp(startMs, from, to - length) - line.startMs;
    line.startMs += delta;
    line.endMs += delta;
    for (TimedWord& w : line.words) {
        w.startMs += delta;
        w.endMs += delta;
    }
    setByHand(line);
    return true;
}

bool setLineStart(SongLyrics& lyrics, int index, qint64 ms)
{
    if (!valid(lyrics, index) || !timed(lyrics.lines[index]))
        return false;
    LyricLine& line = lyrics.lines[index];
    completeLineWords(line);
    const qint64 lo = roomFrom(lyrics, index), hi = line.endMs - kMinLineMs;
    if (hi < lo)
        return false;
    const qint64 start = std::clamp(ms, lo, hi);
    line.startMs = start;
    line.words.first().startMs = start;
    fitWords(line);
    setByHand(line);
    return true;
}

bool setLineEnd(SongLyrics& lyrics, int index, qint64 ms)
{
    if (!valid(lyrics, index) || !timed(lyrics.lines[index]))
        return false;
    LyricLine& line = lyrics.lines[index];
    completeLineWords(line);
    const qint64 lo = line.startMs + kMinLineMs, hi = roomTo(lyrics, index);
    if (hi < lo)
        return false;
    const qint64 end = std::clamp(ms, lo, hi);
    line.endMs = end;
    fitWords(line);
    setByHand(line);
    return true;
}

bool setWordStart(SongLyrics& lyrics, int index, int word, qint64 ms)
{
    if (!valid(lyrics, index) || !timed(lyrics.lines[index]))
        return false;
    if (word == 0)
        return setLineStart(lyrics, index, ms);
    LyricLine& line = lyrics.lines[index];
    if (word < 0 || word >= line.words.size())
        return false;
    completeLineWords(line);
    const qint64 floor = line.words[word - 1].startMs + kMinWordMs;
    const qint64 ceiling = (word + 1 < line.words.size() ? line.words[word + 1].startMs : line.endMs) - kMinWordMs;
    if (ceiling < floor)
        return false;
    const qint64 at = std::clamp(ms, floor, ceiling);
    // The word before ends here: always if it ran on into this one (no gap
    // opens), and if it would now overlap.
    TimedWord& before = line.words[word - 1];
    if (before.endMs >= line.words[word].startMs || before.endMs > at)
        before.endMs = at;
    line.words[word].startMs = at;
    line.words[word].confidence = 1.0;  // set by hand: sure
    line.wordsSpread = false;
    fitWords(line);
    setByHand(line);
    return true;
}

bool placeLine(SongLyrics& lyrics, int index, qint64 startMs)
{
    if (!valid(lyrics, index))
        return false;
    LyricLine& line = lyrics.lines[index];
    const qint64 from = roomFrom(lyrics, index), to = roomTo(lyrics, index);
    const qint64 start = std::max(from, startMs);
    const qint64 wanted = std::max<qint64>(kMinLineMs, 400 * qint64(line.words.size()));
    const qint64 end = std::min(to - (to < lyrics.durationMs ? 50 : 0), start + wanted);
    if (end - start < kMinLineMs)
        return false;
    untime(line);
    line.startMs = start;
    line.endMs = end;
    completeLineWords(line);
    line.wordsSpread = true;  // to be timed to the singing
    setByHand(line);
    return true;
}

bool splitLine(SongLyrics& lyrics, int index, int word)
{
    if (!valid(lyrics, index))
        return false;
    LyricLine& line = lyrics.lines[index];
    if (word <= 0 || word >= line.words.size())
        return false;
    LyricLine first = line;
    completeLineWords(first);
    LyricLine second;
    second.wordsSpread = first.wordsSpread;
    second.words = first.words.mid(word);
    first.words = first.words.mid(0, word);
    if (timed(first)) {
        second.startMs = second.words.first().startMs;
        second.endMs = first.endMs;
        first.endMs = std::max(first.startMs + 1, std::min(first.words.last().endMs, second.startMs));
        first.words.last().endMs = first.endMs;
        // Each half must still be long enough to be edited (and shown).
        if (first.endMs - first.startMs < kMinLineMs || second.endMs - second.startMs < kMinLineMs)
            return false;
    }
    setByHand(first);
    setByHand(second);
    line = first;
    lyrics.lines.insert(index + 1, second);
    return true;
}

bool mergeWithNext(SongLyrics& lyrics, int index)
{
    if (!valid(lyrics, index) || !valid(lyrics, index + 1))
        return false;
    // The next line starts a named part: joined, the part would start
    // earlier (or its name be lost). Its name is taken off first.
    if (!lyrics.lines[index + 1].section.isEmpty())
        return false;
    LyricLine& line = lyrics.lines[index];
    LyricLine next = lyrics.lines[index + 1];
    // Spread out only if every timed half was (an untimed half is spread).
    const bool spread = (!timed(line) || line.wordsSpread) && (!timed(next) || next.wordsSpread);
    completeLineWords(line);
    completeLineWords(next);
    if (timed(line) && timed(next)) {
        line.endMs = next.endMs;
    } else if (timed(next)) {
        line.startMs = next.startMs;
        line.endMs = next.endMs;
        for (TimedWord& w : line.words)
            w.startMs = w.endMs = -1;
    } else {
        for (TimedWord& w : next.words)
            w.startMs = w.endMs = -1;
    }
    line.words += next.words;
    line.wordsSpread = spread;
    setByHand(line);
    lyrics.lines.removeAt(index + 1);
    if (timed(line)) {
        // The words of an untimed half are shared out where there is room.
        LyricLine filled = line;
        completeLineWords(filled);
        line = filled;
        fitWords(line);
    }
    return true;
}

int duplicateLine(SongLyrics& lyrics, int index)
{
    if (!valid(lyrics, index))
        return -1;
    LyricLine copy = lyrics.lines[index];
    untime(copy);
    copy.wordsSpread = false;
    setByHand(copy);
    copy.section.clear();  // the part's label stays where the part begins
    lyrics.lines.insert(index + 1, copy);
    return index + 1;
}

bool deleteLine(SongLyrics& lyrics, int index)
{
    if (!valid(lyrics, index))
        return false;
    lyrics.lines.removeAt(index);
    return true;
}

int insertLine(SongLyrics& lyrics, int before, const QString& text)
{
    const QList<LyricLine> parsed = linesFromText(QString(text).replace(QLatin1Char('\n'), QLatin1Char(' ')));
    if (parsed.isEmpty() || before < 0 || before > lyrics.lines.size())
        return -1;
    LyricLine line = parsed.first();
    setByHand(line);
    lyrics.lines.insert(before, line);
    return before;
}

bool setLineText(SongLyrics& lyrics, int index, const QString& text)
{
    if (!valid(lyrics, index))
        return false;
    const QList<LyricLine> parsed = linesFromText(QString(text).replace(QLatin1Char('\n'), QLatin1Char(' ')));
    if (parsed.isEmpty())
        return false;
    LyricLine& line = lyrics.lines[index];
    QList<TimedWord> words = parsed.first().words;
    if (words.size() == line.words.size()) {
        for (int k = 0; k < words.size(); ++k) {
            words[k].startMs = line.words[k].startMs;
            words[k].endMs = line.words[k].endMs;
            words[k].confidence = line.words[k].confidence;  // still timed as before
        }
    } else if (timed(line)) {
        line.wordsSpread = true;  // the new words are spread out over the line
    }
    line.words = words;
    completeLineWords(line);
    setByHand(line);
    return true;
}

bool setLineSection(SongLyrics& lyrics, int index, const QString& label)
{
    if (!valid(lyrics, index))
        return false;
    const QString clean = QString(label).remove(QLatin1Char('[')).remove(QLatin1Char(']')).simplified().left(40);
    if (lyrics.lines[index].section == clean)
        return false;
    lyrics.lines[index].section = clean;
    return true;
}

} // namespace maker
