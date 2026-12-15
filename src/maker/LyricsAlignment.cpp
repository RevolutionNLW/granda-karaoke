#include "maker/LyricsAlignment.h"

#include "maker/LyricsEditing.h"
#include "maker/ReviewFlags.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>

#include <algorithm>
#include <cstdlib>
#include <vector>

namespace maker {

namespace {

int editDistance(const QString& a, const QString& b)
{
    std::vector<int> previous(b.size() + 1);
    std::vector<int> current(b.size() + 1);
    for (int j = 0; j <= b.size(); ++j)
        previous[j] = j;
    for (int i = 1; i <= a.size(); ++i) {
        current[0] = i;
        for (int j = 1; j <= b.size(); ++j)
            current[j] = std::min({previous[j] + 1, current[j - 1] + 1, previous[j - 1] + (a[i - 1] != b[j - 1])});
        std::swap(previous, current);
    }
    return previous[b.size()];
}

// 0 = the same word, 1 = close enough to be the same sung word, 3 =
// different. A word left out (typed and not heard, or heard and not typed)
// costs 2: taking one different word for another costs a little less than
// leaving both out (a misheard word keeps its place), but more than one left
// out, so a word heard that was never sung (a sigh, an invented word)
// does not push the right words off their match.
constexpr int kDifferent = 3;
constexpr int kLeftOut = 2;

int matchCost(const QString& typed, const QString& heard)
{
    if (typed == heard)
        return 0;
    const int longest = std::max<int>(typed.size(), heard.size());
    if (longest >= 4 && editDistance(typed, heard) <= std::max(1, longest / 4))
        return 1;
    return kDifferent;
}

// The least a sung word lasts when the line after needs its room.
constexpr qint64 kHeldWordMs = 300;
// Timing the words of a placed line: a word heard up to this much before
// the start given may still be the line's (it was placed a moment late), if
// the line goes on being heard after the start; anything earlier is the
// line before, heard only for context.
constexpr qint64 kHeardEarlyMs = 400;

bool lineTimed(const LyricLine& line)
{
    return line.startMs >= 0 && line.endMs > line.startMs;
}

// The part of the song a line's words are listened for in (see
// wordTimingParts): from a little before its start to the next timed
// line's start, or as long as its words could take.
TimeSpan listeningFor(const SongLyrics& lyrics, int index)
{
    const LyricLine& line = lyrics.lines[index];
    qint64 next = lyrics.durationMs > 0 ? lyrics.durationMs : line.endMs;
    for (int k = index + 1; k < lyrics.lines.size(); ++k) {
        if (lineTimed(lyrics.lines[k])) {
            next = lyrics.lines[k].startMs;
            break;
        }
    }
    const qint64 most = line.startMs + std::max<qint64>(6000, 1200 * qint64(line.words.size()) + 3000);
    return {std::max<qint64>(0, line.startMs - kListenBeforeMs), std::max(line.endMs, std::min(next, most))};
}

QList<TimeSpan> joined(QList<TimeSpan> spans, qint64 gapMs)
{
    std::sort(spans.begin(), spans.end());
    QList<TimeSpan> out;
    for (const TimeSpan& s : spans) {
        if (s.second <= s.first)
            continue;
        if (!out.isEmpty() && s.first <= out.last().second + gapMs)
            out.last().second = std::max(out.last().second, s.second);
        else
            out.append(s);
    }
    return out;
}

} // namespace

QString normaliseWord(const QString& word)
{
    QString out;
    for (const QChar c : word.toLower()) {
        if (c.isLetterOrNumber())
            out.append(c);
        else if (c == QLatin1Char('\'') || c == QChar(0x2019))
            out.append(QLatin1Char('\''));
    }
    while (out.startsWith(QLatin1Char('\'')))
        out.remove(0, 1);
    while (out.endsWith(QLatin1Char('\'')))
        out.chop(1);
    return out;
}

namespace {
// A segment's first word this much before the segment's start is "early";
// early in more than a third of the segments, the times are not trusted.
constexpr qint64 kWordBeforeSegmentMs = 1000;
// Mapped, segments start on their first words (typically 0.1 s after them).
constexpr qint64 kMostWordsBeforeSegmentMs = 700;
// Pauses taken out before a segment: its start and its first word's token
// offset differ by more than this. (A mapped engine's first word may lie
// about a second before its segment with nothing taken out, which looks the
// same in that one segment; an engine that does not map its times falls
// further behind with every pause, and while it is less than this behind,
// its words are early in most segments: kWordBeforeSegmentMs.)
constexpr qint64 kPausesTakenOutMs = 2000;
} // namespace

QList<HeardWord> heardWordsFromWhisperJson(const QByteArray& json, QString* error)
{
    QJsonParseError parse{};
    const QJsonDocument doc = QJsonDocument::fromJson(json, &parse);
    if (parse.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error)
            *error = QStringLiteral("the transcription could not be read");
        return {};
    }
    // With voice detection on, whisper.cpp gives segment times in the
    // song's time; token offsets are in the time of the speech-only audio
    // (pauses taken out) and only the DTW times are mapped back (in the
    // versions the engine uses). An engine that does not map them gives word
    // times in the speech-only time, before their segments by all the pauses
    // taken out so far: refused rather than guessed, as such lyrics would run
    // ahead of the singing. Known by the whole song, not one word (a mapped
    // engine's first word lies a little before its segment's rounded start
    // now and then, which in that one segment can look the same):
    // - most segments' first words before their starts by more than
    //   kMostWordsBeforeSegmentMs (a mapped engine's lie on them), or
    // - first words over a second early in more than a third of the
    //   segments (not to be trusted either way), or
    // - where pauses were taken out before a segment (its start and its first
    //   word's token offset differ), its first word's time is nearer to one or
    //   the other: more, and at least two, nearer the speech-only time.
    {
        int segments = 0;
        int early = 0;
        int songTime = 0;
        int speechOnlyTime = 0;
        std::vector<qint64> before;
        for (const QJsonValue segValue : doc.object().value(QStringLiteral("transcription")).toArray()) {
            const QJsonObject seg = segValue.toObject();
            const qint64 segFrom = seg.value(QStringLiteral("offsets")).toObject().value(QStringLiteral("from")).toInteger(-1);
            for (const QJsonValue tokValue : seg.value(QStringLiteral("tokens")).toArray()) {
                const QJsonObject tok = tokValue.toObject();
                const QString t = tok.value(QStringLiteral("text")).toString();
                if (t.startsWith(QLatin1String("[_")) || t.startsWith(QLatin1String("<|")))
                    continue;
                const qint64 dtw = tok.value(QStringLiteral("t_dtw")).toInteger(-1);
                const qint64 offset = tok.value(QStringLiteral("offsets")).toObject().value(QStringLiteral("from")).toInteger(0);
                const qint64 first = dtw >= 0 ? dtw * 10 : offset;
                if (segFrom >= 0) {
                    ++segments;
                    before.push_back(segFrom - first);
                    if (first + kWordBeforeSegmentMs < segFrom)
                        ++early;
                    if (segFrom - offset > kPausesTakenOutMs) {
                        if (qAbs(first - offset) < qAbs(first - segFrom))
                            ++speechOnlyTime;
                        else
                            ++songTime;
                    }
                }
                break;  // (the segment's first word)
            }
        }
        qint64 typicallyBefore = 0;
        if (!before.empty()) {
            const auto middle = before.begin() + static_cast<std::ptrdiff_t>((before.size() - 1) / 2);  // (not more than half above)
            std::nth_element(before.begin(), middle, before.end());
            typicallyBefore = *middle;
        }
        if (typicallyBefore > kMostWordsBeforeSegmentMs || early * 3 > segments
            || (speechOnlyTime >= 2 && speechOnlyTime > songTime)) {
            if (error)
                *error = QStringLiteral("the times of the words could not be read (the Song Maker engine needs "
                                        "setting up again)");
            return {};
        }
    }
    QList<HeardWord> words;
    qint64 lastStart = 0;
    for (const QJsonValue segValue : doc.object().value(QStringLiteral("transcription")).toArray()) {
        const QJsonObject seg = segValue.toObject();
        struct Token {
            QString text;
            qint64 from;  // offsets (ms)
            qint64 to;
            qint64 dtw;   // DTW time (ms), or -1
            double p;     // probability, or -1
        };
        QList<Token> tokens;
        for (const QJsonValue tokValue : seg.value(QStringLiteral("tokens")).toArray()) {
            const QJsonObject tok = tokValue.toObject();
            const QString t = tok.value(QStringLiteral("text")).toString();
            if (t.startsWith(QLatin1String("[_")) || t.startsWith(QLatin1String("<|")))
                continue;  // timestamps and other special tokens
            const QJsonObject offsets = tok.value(QStringLiteral("offsets")).toObject();
            const qint64 dtw = tok.value(QStringLiteral("t_dtw")).toInteger(-1);
            const qint64 from = offsets.value(QStringLiteral("from")).toInteger(0);
            const double p = tok.value(QStringLiteral("p")).toDouble(-1);
            tokens.append(Token{t, from, offsets.value(QStringLiteral("to")).toInteger(from), dtw >= 0 ? dtw * 10 : -1,
                                p >= 0 && p <= 1 ? p : -1});
        }
        if (tokens.isEmpty())
            continue;
        const QJsonObject segOffsets = seg.value(QStringLiteral("offsets")).toObject();
        const qint64 segTo = segOffsets.value(QStringLiteral("to")).toInteger(-1);
        // Words: each starts at its first token's time and lasts until the
        // next word (the last one: until the segment ends).
        struct Raw {
            QString text;
            qint64 start;
            double probability;
        };
        QList<Raw> raw;
        QString text;
        qint64 start = -1;
        double pSum = 0;
        int pCount = 0;
        int depth = 0;  // inside [..] or (..): sound descriptions, not lyrics
        const auto flush = [&] {
            const QString trimmed = text.trimmed();
            if (!trimmed.isEmpty() && !normaliseWord(trimmed).isEmpty() && start >= 0)
                raw.append(Raw{trimmed, start, pCount > 0 ? pSum / pCount : -1});
            text.clear();
            start = -1;
            pSum = 0;
            pCount = 0;
        };
        for (const Token& tok : tokens) {
            const QString& t = tok.text;
            if (t.startsWith(QLatin1Char(' ')) && !text.isEmpty())
                flush();
            for (const QChar c : t) {
                if (c == QLatin1Char('[') || c == QLatin1Char('('))
                    ++depth;
            }
            const bool skipped = depth > 0 || t.contains(QChar(0x266A)) || t.contains(QChar(0x266B));
            for (const QChar c : t) {
                if ((c == QLatin1Char(']') || c == QLatin1Char(')')) && depth > 0)
                    --depth;
            }
            if (skipped) {
                flush();
                continue;
            }
            if (start < 0)
                start = tok.dtw >= 0 ? tok.dtw : tok.from;
            text += t;
            if (tok.p >= 0) {
                pSum += tok.p;
                ++pCount;
            }
        }
        flush();
        for (int k = 0; k < raw.size(); ++k) {
            const qint64 s0 = std::max(raw[k].start, lastStart);
            qint64 e = k + 1 < raw.size() ? raw[k + 1].start : (segTo > s0 ? segTo : s0 + 400);
            e = std::max(e, s0 + 50);
            words.append(HeardWord{raw[k].text, s0, e, raw[k].probability});
            lastStart = s0;
        }
    }
    return words;
}

QList<int> lineUpWords(const QStringList& a, const QStringList& b)
{
    const int n = static_cast<int>(a.size());
    const int m = static_cast<int>(b.size());
    QList<int> paired(n, -1);
    if (n == 0 || m == 0 || qint64(n) * qint64(m) > kMaxLineUpPairs)
        return paired;
    // cost(i, j): the fewest changes from a[0..i) to b[0..j).
    std::vector<int> cost(static_cast<std::size_t>(n + 1) * static_cast<std::size_t>(m + 1));
    const auto at = [m](int i, int j) { return static_cast<std::size_t>(i) * static_cast<std::size_t>(m + 1) + static_cast<std::size_t>(j); };
    for (int i = 0; i <= n; ++i)
        cost[at(i, 0)] = i;
    for (int j = 0; j <= m; ++j)
        cost[at(0, j)] = j;
    for (int i = 1; i <= n; ++i) {
        for (int j = 1; j <= m; ++j) {
            const int pair = cost[at(i - 1, j - 1)] + (a[i - 1] == b[j - 1] ? 0 : 1);
            cost[at(i, j)] = std::min({pair, cost[at(i - 1, j)] + 1, cost[at(i, j - 1)] + 1});
        }
    }
    for (int i = n, j = m; i > 0 && j > 0;) {
        if (cost[at(i, j)] == cost[at(i - 1, j - 1)] + (a[i - 1] == b[j - 1] ? 0 : 1)) {
            paired[i - 1] = j - 1;
            --i;
            --j;
        } else if (cost[at(i, j)] == cost[at(i - 1, j)] + 1) {
            --i;
        } else {
            --j;
        }
    }
    return paired;
}

int markWordsHeardDifferently(QList<LyricLine>& lines, const QList<HeardWord>& check)
{
    // The second listening's words near each line (its times may differ a
    // little from the first's).
    constexpr qint64 kNearMs = 500;
    std::vector<std::pair<qint64, QString>> sorted;  // (start, normalised), in time order
    sorted.reserve(static_cast<std::size_t>(check.size()));
    for (const HeardWord& h : check) {
        QString n = normaliseWord(h.text);
        if (!n.isEmpty())
            sorted.emplace_back(h.startMs, std::move(n));
    }
    std::stable_sort(sorted.begin(), sorted.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
    int marked = 0;
    for (LyricLine& line : lines) {
        if (line.manual || line.words.isEmpty() || line.startMs < 0 || line.endMs < line.startMs)
            continue;
        QStringList heardThere;
        auto it = std::lower_bound(sorted.cbegin(), sorted.cend(), line.startMs - kNearMs,
                                   [](const auto& x, qint64 t) { return x.first < t; });
        for (; it != sorted.cend() && it->first < line.endMs + kNearMs; ++it)
            heardThere << it->second;
        if (heardThere.isEmpty())
            continue;  // nothing to go by
        QStringList written;
        for (const TimedWord& w : line.words)
            written << normaliseWord(w.text);
        const QList<int> paired = lineUpWords(written, heardThere);
        for (int k = 0; k < written.size(); ++k) {
            if (written[k].isEmpty() || (paired[k] >= 0 && heardThere[paired[k]] == written[k]))
                continue;
            TimedWord& w = line.words[k];
            const double before = w.confidence >= 0 ? w.confidence : 1.0;
            // (Not 0: that means "not heard", and its time is a guess.)
            w.confidence = std::clamp(std::min(before, kNotSureConfidence / 2), 0.01, kNotSureConfidence / 2);
            ++marked;
        }
    }
    return marked;
}

QList<LyricLine> draftLinesFromHeard(const QList<HeardWord>& heard, qint64 gapMs, int maxWords, int maxLetters)
{
    QList<LyricLine> lines;
    LyricLine current;
    for (int i = 0; i < heard.size(); ++i) {
        const HeardWord& w = heard[i];
        const bool pause = !current.words.isEmpty() && w.startMs - current.words.last().endMs > gapMs;
        // (The heard word, before its punctuation is dropped below.)
        const QString previous = current.words.isEmpty() || i == 0 ? QString() : heard[i - 1].text;
        const bool sentence = previous.endsWith(QLatin1Char('.')) || previous.endsWith(QLatin1Char('?'))
                              || previous.endsWith(QLatin1Char('!'));
        QString text = w.text;
        while (!text.isEmpty() && QStringLiteral(",.;:").contains(text.back()))
            text.chop(1);
        const bool full = !current.words.isEmpty()
                          && (current.words.size() >= maxWords
                              || current.text().size() + 1 + text.trimmed().size() > maxLetters);
        if (!current.words.isEmpty() && (pause || sentence || full)) {
            lines.append(current);
            current = LyricLine{};
        }
        current.words.append(TimedWord{text, w.startMs, w.endMs, w.probability >= 0 ? w.probability : 1.0});
    }
    if (!current.words.isEmpty())
        lines.append(current);
    for (LyricLine& line : lines) {
        line.startMs = line.words.first().startMs;
        line.endMs = line.words.last().endMs;
    }
    for (int k = 0; k + 1 < lines.size(); ++k)
        lines[k].endMs = std::min(lines[k].endMs, lines[k + 1].startMs);
    return lines;
}

AlignmentReport alignLyrics(QList<LyricLine>& lines, const QList<HeardWord>& heard)
{
    AlignmentReport report;
    qint64 typedWords = 0;
    for (const LyricLine& line : std::as_const(lines))
        typedWords += line.words.size();
    if ((typedWords + 1) * (qint64(heard.size()) + 1) > kMaxAlignmentPairs) {
        report.words = static_cast<int>(typedWords);
        report.tooLong = true;
        return report;
    }
    struct Typed {
        int line;
        int word;
        QString text;
    };
    std::vector<Typed> typed;
    for (int l = 0; l < lines.size(); ++l) {
        lines[l].wordsSpread = false;  // timed (or not) from what is heard now
        for (int w = 0; w < lines[l].words.size(); ++w) {
            lines[l].words[w].startMs = -1;
            lines[l].words[w].endMs = -1;
            lines[l].words[w].confidence = -1;
            typed.push_back({l, w, normaliseWord(lines[l].words[w].text)});
        }
        lines[l].startMs = lines[l].endMs = -1;
    }
    report.words = static_cast<int>(typed.size());
    std::vector<QString> said;
    for (const HeardWord& h : heard)
        said.push_back(normaliseWord(h.text));

    // Edit-distance alignment (in order: no word can jump back).
    const std::size_t n = typed.size();
    const std::size_t m = said.size();
    std::vector<int> cost((n + 1) * (m + 1));
    const auto at = [m](std::size_t i, std::size_t j) { return i * (m + 1) + j; };
    for (std::size_t i = 0; i <= n; ++i)
        cost[at(i, 0)] = static_cast<int>(kLeftOut * i);
    for (std::size_t j = 0; j <= m; ++j)
        cost[at(0, j)] = static_cast<int>(kLeftOut * j);
    for (std::size_t i = 1; i <= n; ++i) {
        for (std::size_t j = 1; j <= m; ++j) {
            cost[at(i, j)] = std::min({cost[at(i - 1, j)] + kLeftOut, cost[at(i, j - 1)] + kLeftOut,
                                       cost[at(i - 1, j - 1)] + matchCost(typed[i - 1].text, said[j - 1])});
        }
    }
    std::vector<int> matchOf(n, -1);
    std::vector<bool> exact(n, false);
    std::size_t i = n;
    std::size_t j = m;
    while (i > 0 && j > 0) {
        const int c = matchCost(typed[i - 1].text, said[j - 1]);
        if (cost[at(i, j)] == cost[at(i - 1, j - 1)] + c) {
            if (c < kDifferent) {
                matchOf[i - 1] = static_cast<int>(j - 1);
                exact[i - 1] = c == 0;
            }
            --i;
            --j;
        } else if (cost[at(i, j)] == cost[at(i - 1, j)] + kLeftOut) {
            --i;
        } else {
            --j;
        }
    }

    // A match that could as well be another place where the same words are
    // typed (repeated words or lines, with nothing heard between to tell
    // which: "Oh, oh, oh" sung fourteen times and heard three) is not a
    // match: those lines are left for the user rather than timed at the
    // wrong repeat. Each run of words matched one after another is checked
    // against the unmatched words around it, until nothing more changes.
    for (bool changed = true; changed;) {
        changed = false;
        for (std::size_t a = 0; a < n;) {
            if (matchOf[a] < 0) {
                ++a;
                continue;
            }
            std::size_t b = a;
            while (b + 1 < n && matchOf[b + 1] >= 0)
                ++b;
            // Unmatched typed words on either side, up to the next matches.
            std::size_t lo = a;
            while (lo > 0 && matchOf[lo - 1] < 0)
                --lo;
            std::size_t hi = b + 1;
            while (hi < n && matchOf[hi] < 0)
                ++hi;
            const std::size_t len = b - a + 1;
            bool elsewhere = false;
            for (std::size_t s = lo; !elsewhere && s + len <= hi; ++s) {
                if (s == a)
                    continue;
                bool same = true;
                for (std::size_t k = 0; same && k < len; ++k) {
                    const std::size_t other = s + k;
                    // (Overlapping itself is fine: it is the run's own words.)
                    same = typed[other].text == typed[a + k].text;
                }
                elsewhere = same;
            }
            if (elsewhere) {
                for (std::size_t k = a; k <= b; ++k)
                    matchOf[k] = -1;
                changed = true;
            } else {
                // The run's first (last) word could as well be one of the same
                // words typed just before (after) it.
                const auto sameIn = [&](std::size_t from, std::size_t to, std::size_t k) {
                    for (std::size_t s = from; s < to; ++s) {
                        if (typed[s].text == typed[k].text)
                            return true;
                    }
                    return false;
                };
                if (sameIn(lo, a, a)) {
                    matchOf[a] = -1;
                    changed = true;
                }
                if (b != a && sameIn(b + 1, hi, b)) {
                    matchOf[b] = -1;
                    changed = true;
                } else if (b == a && matchOf[a] >= 0 && sameIn(b + 1, hi, b)) {
                    matchOf[a] = -1;
                    changed = true;
                }
            }
            a = b + 1;
        }
    }

    for (std::size_t k = 0; k < n; ++k) {
        if (matchOf[k] < 0)
            continue;
        ++report.matched;
        TimedWord& w = lines[typed[k].line].words[typed[k].word];
        w.startMs = heard[matchOf[k]].startMs;
        w.endMs = heard[matchOf[k]].endMs;
        const double heardP = heard[matchOf[k]].probability >= 0 ? heard[matchOf[k]].probability : 1.0;
        // A word only like the one heard is less sure (a different word
        // may have been matched).
        w.confidence = exact[k] ? heardP : heardP * 0.6;
    }

    // Single-word lines need the word itself, not just something like it.
    for (std::size_t k = 0; k < n; ++k) {
        if (matchOf[k] >= 0 && !exact[k] && lines[typed[k].line].words.size() == 1) {
            lines[typed[k].line].words[typed[k].word].startMs = -1;
            lines[typed[k].line].words[typed[k].word].endMs = -1;
            lines[typed[k].line].words[typed[k].word].confidence = -1;
            --report.matched;
        }
    }

    // Lines: timed from their matched words, or left for the user.
    qint64 previousEnd = 0;
    int previousLine = -1;
    for (int l = 0; l < lines.size(); ++l) {
        LyricLine& line = lines[l];
        int first = -1;
        int last = -1;
        int matched = 0;
        for (int w = 0; w < line.words.size(); ++w) {
            if (line.words[w].startMs >= 0) {
                ++matched;
                if (first < 0)
                    first = w;
                last = w;
            }
        }
        const int count = static_cast<int>(line.words.size());
        // At least half the line heard, and not squeezed into less time than
        // its words can be sung in (a sign of matching the wrong passage).
        bool trusted = matched > 0 && matched * 2 >= count;
        if (trusted && matched >= 2) {
            // Neither squeezed nor stretched beyond what singing allows.
            const qint64 span = line.words[last].startMs - line.words[first].startMs;
            const qint64 between = last - first;
            trusted = span >= 60 * between && span <= std::max<qint64>(8000, 2500 * between);
        }
        if (!trusted) {
            for (TimedWord& w : line.words) {
                w.startMs = w.endMs = -1;
                w.confidence = -1;
            }
            report.matched -= matched;
            report.uncertainLines.append(l);
            continue;
        }
        // Words not heard: their times are shared out (not sure at all).
        for (TimedWord& w : line.words) {
            if (w.startMs < 0)
                w.confidence = 0;
        }
        // Unmatched words before the first (after the last) matched word get
        // time at the line's own pace.
        const qint64 span = std::max<qint64>(1, line.words[last].endMs - line.words[first].startMs);
        qint64 matchedLetters = 0;
        for (int w = first; w <= last; ++w)
            matchedLetters += std::max<qint64>(1, line.words[w].text.size());
        const qint64 perLetter = std::clamp<qint64>(span / matchedLetters, 40, 250);
        qint64 before = 0;
        for (int w = 0; w < first; ++w)
            before += std::max<qint64>(1, line.words[w].text.size()) * perLetter;
        qint64 after = 0;
        for (int w = last + 1; w < count; ++w)
            after += std::max<qint64>(1, line.words[w].text.size()) * perLetter;
        // Words not heard at the start of a line need room: a last word of
        // the line before that was heard lasts until the next word heard (a
        // held note, or the pause after it), so it gives some of that back
        // rather than leave them squeezed into nothing.
        const qint64 wantedStart = line.words[first].startMs - before;
        if (wantedStart < previousEnd && previousLine >= 0 && lines[previousLine].words.last().startMs >= 0) {
            LyricLine& above = lines[previousLine];
            const qint64 least = std::max(above.words.last().startMs + kHeldWordMs, above.startMs + kMinLineMs);
            const qint64 end = std::max(least, wantedStart);
            if (end < previousEnd) {
                above.endMs = end;
                for (TimedWord& w : above.words)
                    w.endMs = std::min(w.endMs, end);
                previousEnd = end;
            }
        }
        line.startMs = std::max(previousEnd, wantedStart);
        line.endMs = std::max(line.startMs + 200, line.words[last].endMs + after);
        // Matched words keep their order inside the line.
        for (int w = 0; w < count; ++w) {
            if (line.words[w].startMs >= 0)
                line.words[w].startMs = std::max(line.words[w].startMs, line.startMs);
        }
        previousEnd = line.endMs;
        previousLine = l;
    }
    // A line may not run into the next timed one.
    int previous = -1;
    for (int l = 0; l < lines.size(); ++l) {
        if (lines[l].startMs < 0)
            continue;
        if (previous >= 0 && lines[previous].endMs > lines[l].startMs) {
            lines[previous].endMs = std::max(lines[previous].startMs + 100, lines[l].startMs);
            for (TimedWord& w : lines[previous].words) {
                if (w.endMs > lines[previous].endMs)
                    w.endMs = lines[previous].endMs;
                if (w.startMs > lines[previous].endMs)
                    w.startMs = -1;
            }
        }
        previous = l;
    }
    return report;
}

int retimeUnmarkedLines(QList<LyricLine>& lines, const QList<HeardWord>& heard, qint64 durationMs)
{
    if (heard.isEmpty())
        return 0;
    // The whole song is matched again (the hand-set lines' words help keep
    // the others in their places); only the other lines take the result.
    QList<LyricLine> found = lines;
    if (alignLyrics(found, heard).tooLong)
        return -1;
    tidyTimes(found, durationMs);
    const QList<LyricLine> before = lines;
    QList<bool> taken(lines.size(), false);
    for (int l = 0; l < lines.size(); ++l) {
        if (lines[l].manual || found[l].startMs < 0 || found[l].endMs <= found[l].startMs
            || found[l].words.size() != lines[l].words.size())
            continue;
        // Only the times are taken: the words stay exactly the user's.
        LyricLine line = lines[l];
        line.startMs = found[l].startMs;
        line.endMs = found[l].endMs;
        for (int w = 0; w < line.words.size(); ++w) {
            line.words[w].startMs = found[l].words[w].startMs;
            line.words[w].endMs = found[l].words[w].endMs;
            line.words[w].confidence = found[l].words[w].confidence;
        }
        line.manual = false;
        line.wordsTimedByListening = false;
        line.wordsSpread = false;
        lines[l] = line;
        taken[l] = true;
    }
    // A new timing that runs into its neighbour (or out of order) gives way:
    // the old one comes back, until every line fits (old timings fitted).
    for (int pass = 0; pass <= lines.size(); ++pass) {
        bool reverted = false;
        int previous = -1;
        for (int l = 0; l < lines.size(); ++l) {
            if (lines[l].startMs < 0)
                continue;
            if (previous >= 0 && lines[previous].endMs > lines[l].startMs) {
                const int giveWay = taken[l] ? l : previous;
                if (!taken[giveWay])
                    break;  // two old timings: as they were
                lines[giveWay] = before[giveWay];
                taken[giveWay] = false;
                reverted = true;
                break;
            }
            previous = l;
        }
        if (!reverted)
            break;
    }
    int changed = 0;
    for (int l = 0; l < lines.size(); ++l) {
        if (!taken[l])
            continue;
        bool same = lines[l].startMs == before[l].startMs && lines[l].endMs == before[l].endMs
                    && lines[l].words.size() == before[l].words.size();
        for (int w = 0; same && w < lines[l].words.size(); ++w)
            same = lines[l].words[w].startMs == before[l].words[w].startMs
                   && lines[l].words[w].endMs == before[l].words[w].endMs;
        if (!same)
            ++changed;
    }
    return changed;
}

// ---- Listening again, part by part --------------------------------------------

QList<TimeSpan> partsToListenAgain(const QList<LyricLine>& timed, const QList<TimeSpan>& voice,
                                   const QList<HeardWord>& heard, qint64 durationMs)
{
    QList<HeardWord> said = heard;
    std::stable_sort(said.begin(), said.end(), [](const HeardWord& a, const HeardWord& b) { return a.startMs < b.startMs; });
    // Where to look: each run of untimed lines, between the timed lines
    // around it (the lines on either side keep what timed them).
    QList<TimeSpan> wanted;
    for (int l = 0; l < timed.size();) {
        if (timed[l].startMs >= 0) {
            ++l;
            continue;
        }
        int end = l;
        while (end < timed.size() && timed[end].startMs < 0)
            ++end;
        qint64 from = 0;
        for (int k = l - 1; k >= 0; --k) {
            if (timed[k].startMs >= 0) {
                from = std::max(timed[k].startMs, timed[k].endMs);
                break;
            }
        }
        const qint64 to = end < timed.size() ? timed[end].startMs : durationMs;
        if (to > from)
            wanted.append({from, to});
        l = end;
    }
    // And singing with no word heard in it or near it.
    constexpr qint64 kNear = 1500;
    for (const TimeSpan& v : voice) {
        qint64 cursor = v.first;
        for (const HeardWord& h : std::as_const(said)) {
            // (A word's end can run on to the next one heard: only its start
            // and a moment after it count.)
            const qint64 a = h.startMs - kNear;
            const qint64 b = std::min(h.endMs, h.startMs + 1000) + kNear;
            if (b <= cursor)
                continue;
            if (a >= v.second)
                break;
            if (a - cursor >= kMissedVoiceMs)
                wanted.append({cursor, a});
            cursor = std::max(cursor, b);
            if (cursor >= v.second)
                break;
        }
        if (v.second - cursor >= kMissedVoiceMs)
            wanted.append({cursor, v.second});
    }
    // Only where the voice sings (all of it when where is not known), a
    // little either side, never beyond what was wanted.
    constexpr qint64 kPad = 800;
    QList<TimeSpan> parts;
    for (const TimeSpan& w : joined(wanted, 0)) {
        QList<TimeSpan> sung;
        if (voice.isEmpty()) {
            sung.append(w);
        } else {
            for (const TimeSpan& v : voice) {
                const qint64 a = std::max(w.first, v.first), b = std::min(w.second, v.second);
                if (b > a)
                    sung.append({a, b});
            }
        }
        for (const TimeSpan& s : joined(sung, 3000)) {
            // (Less is a breath or the last note dying away: listened to
            // alone, the recogniser tends to invent words there.)
            if (s.second - s.first < kMissedVoiceMs)
                continue;
            parts.append({std::max(w.first, s.first - kPad), std::min(w.second, s.second + kPad)});
        }
    }
    parts = joined(parts, 0);
    for (TimeSpan& p : parts) {
        p.first = std::clamp<qint64>(p.first, 0, durationMs);
        p.second = std::clamp<qint64>(p.second, 0, durationMs);
    }
    parts.removeIf([](const TimeSpan& p) { return p.second - p.first < 1000; });
    if (parts.size() > kMaxPartsAgain)
        parts.resize(kMaxPartsAgain);
    return parts;
}

QList<HeardWord> mergeHeard(const QList<HeardWord>& first, const QList<HeardWord>& again,
                            const QList<TimeSpan>& parts)
{
    QList<TimeSpan> replaced;
    for (const TimeSpan& p : parts) {
        if (std::any_of(again.cbegin(), again.cend(),
                        [&](const HeardWord& h) { return h.startMs >= p.first && h.startMs < p.second; }))
            replaced.append(p);
    }
    const auto inReplaced = [&](qint64 t) {
        return std::any_of(replaced.cbegin(), replaced.cend(),
                           [t](const TimeSpan& p) { return t >= p.first && t < p.second; });
    };
    QList<HeardWord> out;
    for (const HeardWord& h : first) {
        if (!inReplaced(h.startMs))
            out.append(h);
    }
    for (const HeardWord& h : again) {
        if (inReplaced(h.startMs))
            out.append(h);
    }
    std::stable_sort(out.begin(), out.end(), [](const HeardWord& a, const HeardWord& b) { return a.startMs < b.startMs; });
    // A word ends by the time the next one starts.
    for (int k = 0; k + 1 < out.size(); ++k)
        out[k].endMs = std::max(out[k].startMs + 50, std::min(out[k].endMs, out[k + 1].startMs));
    return out;
}

bool writeHeardAgain(const QString& path, const QList<TimeSpan>& parts, const QList<HeardWord>& heard)
{
    QJsonArray partArray;
    for (const TimeSpan& p : parts)
        partArray.append(QJsonArray{p.first, p.second});
    QJsonArray words;
    for (const HeardWord& h : heard)
        words.append(QJsonArray{h.text, h.startMs, h.endMs, h.probability});
    QSaveFile file(path);
    const QByteArray json =
        QJsonDocument(QJsonObject{{QStringLiteral("parts"), partArray}, {QStringLiteral("words"), words}}).toJson();
    return file.open(QIODevice::WriteOnly) && file.write(json) == json.size() && file.commit();
}

bool readHeardAgain(const QString& path, QList<TimeSpan>* parts, QList<HeardWord>* heard)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const QJsonObject o = QJsonDocument::fromJson(file.read(16 * 1024 * 1024)).object();
    if (!o.value(QStringLiteral("parts")).isArray() || !o.value(QStringLiteral("words")).isArray())
        return false;
    // Every entry exactly as written, or none of it is used.
    QList<TimeSpan> readParts;
    QList<HeardWord> readWords;
    for (const QJsonValue v : o.value(QStringLiteral("parts")).toArray()) {
        const QJsonArray a = v.toArray();
        if (!v.isArray() || a.size() != 2 || !a.at(0).isDouble() || !a.at(1).isDouble())
            return false;
        const qint64 from = a.at(0).toInteger(-1), to = a.at(1).toInteger(-1);
        if (from < 0 || to <= from)
            return false;
        readParts.append({from, to});
    }
    for (const QJsonValue v : o.value(QStringLiteral("words")).toArray()) {
        const QJsonArray a = v.toArray();
        if (!v.isArray() || a.size() != 4 || !a.at(0).isString() || !a.at(1).isDouble() || !a.at(2).isDouble()
            || !a.at(3).isDouble())
            return false;
        const HeardWord h{a.at(0).toString(), a.at(1).toInteger(-1), a.at(2).toInteger(-1), a.at(3).toDouble(-1)};
        if (h.text.isEmpty() || h.startMs < 0 || h.endMs < h.startMs)
            return false;
        readWords.append(h);
    }
    *parts = readParts;
    *heard = readWords;
    return true;
}

QList<HeardWord> heardInPart(const QByteArray& json, qint64 offsetMs, qint64 fromMs, qint64 toMs, QString* error)
{
    QList<HeardWord> out;
    for (HeardWord w : heardWordsFromWhisperJson(json, error)) {
        w.startMs += offsetMs;
        w.endMs += offsetMs;
        if (w.startMs < fromMs || w.startMs >= toMs)
            continue;
        w.endMs = std::min(w.endMs, toMs);
        out.append(w);
    }
    // More than anyone sings in that time: the recogniser went round in a loop.
    if (out.size() > (toMs - fromMs) * 6 / 1000 + 4)
        return {};
    return out;
}

// ---- Timing the words of lines placed by hand --------------------------------------

namespace {

// Whether the gaps between word starts, from word `from` on (the last word
// aside), are in proportion to the words' letters.
bool spreadByLength(const LyricLine& line, int from)
{
    const int n = int(line.words.size());
    const auto letters = [&](int k) { return std::max<qint64>(1, line.words[k].text.size()); };
    qint64 gaps = 0, total = 0;
    for (int k = from; k + 1 < n; ++k) {
        gaps += line.words[k + 1].startMs - line.words[k].startMs;
        total += letters(k);
    }
    if (total == 0)
        return true;
    const double perLetter = double(gaps) / double(total);
    for (int k = from; k + 1 < n; ++k) {
        const double gap = double(line.words[k + 1].startMs - line.words[k].startMs);
        if (std::abs(gap - perLetter * double(letters(k))) > 2.0)
            return false;
    }
    return true;
}

} // namespace

bool wordsNeedTiming(const LyricLine& line)
{
    if (!line.manual || !lineTimed(line) || line.words.isEmpty()
        || !std::all_of(line.words.cbegin(), line.words.cend(), [](const TimedWord& w) { return w.confidence < 0; }))
        return false;
    if (line.wordsSpread)
        return true;
    // A project from before lines were marked: spread out by length, as
    // placing the line spreads them (each word lasting in proportion to its
    // letters; the first gap may be longer, the start moved later, and the
    // last word held, the end moved later). A word dragged by hand breaks the
    // proportion; it takes at least two gaps to show, so a line of two words
    // (or three with a moved start) is kept as it is. A one-word line has
    // no word times of its own.
    const int n = int(line.words.size());
    return n == 1 || (n >= 3 && spreadByLength(line, 0)) || (n >= 4 && spreadByLength(line, 1));
}

QList<HeardWord> withHeardAgain(const QList<HeardWord>& first, const QString& heardAgainPath, int* partsAgain,
                                QString* error)
{
    QList<TimeSpan> parts;
    QList<HeardWord> again;
    if (partsAgain)
        *partsAgain = 0;
    if (!QFileInfo::exists(heardAgainPath))
        return first;  // nothing needed listening to again (or it could not be)
    if (!readHeardAgain(heardAgainPath, &parts, &again)) {
        if (error)
            *error = QStringLiteral("what was heard again could not be read");
        return first;
    }
    if (partsAgain)
        *partsAgain = int(parts.size());
    return mergeHeard(first, again, parts);
}

WordTimingPlan wordTimingParts(const SongLyrics& lyrics, const QList<int>& lines)
{
    WordTimingPlan plan;
    QMap<int, TimeSpan> own;
    for (const int l : lines) {
        if (l >= 0 && l < lyrics.lines.size() && lineTimed(lyrics.lines[l]))
            own.insert(l, listeningFor(lyrics, l));
    }
    for (auto it = own.cbegin(); it != own.cend(); ++it) {
        plan.partsOfLine[it.key()].append(int(plan.parts.size()));
        plan.parts.append(it.value());
    }
    // The lines that run on into each other, together.
    const QList<TimeSpan> together = joined(own.values(), 200);
    for (const TimeSpan& t : together) {
        QList<int> inside;
        for (auto it = own.cbegin(); it != own.cend(); ++it) {
            if (it.value().first >= t.first && it.value().second <= t.second)
                inside.append(it.key());
        }
        if (inside.size() < 2)
            continue;  // the same as the line's own
        for (const int l : inside)
            plan.partsOfLine[l].append(int(plan.parts.size()));
        plan.parts.append(t);
    }
    return plan;
}

namespace {

// One way of timing a line's words from what was heard (see
// timeWordsFromStarts); false when too little of it was heard.
bool timeLineFrom(const SongLyrics& lyrics, int l, const QList<HeardWord>& heard, LyricLine* result, bool* startOff)
{
    const LyricLine& line = lyrics.lines[l];
    const TimeSpan window = listeningFor(lyrics, l);
    const qint64 start = line.startMs;  // where the user put it: it stays
    const qint64 limit = window.second;
    const int n = int(line.words.size());
    // Room for the line and every word in it, or nothing is changed.
    if (n == 0 || limit - start < std::max<qint64>(kMinLineMs, qint64(n) * kMinWordMs))
        return false;
    QList<HeardWord> near;
    for (HeardWord h : heard) {
        // Not the line before (a repeated "oh" heard there is not this one).
        if (h.startMs < start - kHeardEarlyMs || h.startMs >= limit - 100)
            continue;
        h.endMs = std::min(h.endMs, limit);
        near.append(h);
    }
    QList<LyricLine> one{line};
    alignLyrics(one, near);
    const LyricLine& found = one.first();
    if (found.startMs < 0)
        return false;
    // Heard only before where it was put (a repeat of the line before, say):
    // not this line.
    int lastHeard = -1;
    for (int k = 0; k < n; ++k) {
        if (found.words[k].startMs >= 0)
            lastHeard = k;
    }
    if (lastHeard < 0 || found.words[lastHeard].startMs < start)
        return false;
    *startOff = found.words.first().startMs >= 0 && found.words.first().startMs - start > 500;
    // Only the times: the words, and all else about the line, stay.
    LyricLine timedLine = line;
    for (int k = 0; k < n; ++k) {
        const TimedWord& f = found.words[k];
        TimedWord& w = timedLine.words[k];
        w.startMs = f.startMs;
        w.endMs = f.startMs >= 0 ? f.endMs : -1;
        w.confidence = f.confidence;
        // Bunched-up times are not to be trusted, nor a word heard before
        // where the line was put.
        if (f.startMs >= 0 && (f.endMs - f.startMs < kShortestHeardWordMs || f.startMs < start))
            w.confidence = std::min(w.confidence, kNotSureConfidence / 2);
    }
    timedLine.startMs = start;
    timedLine.words[0].startMs = start;
    // Its start is the user's (kept); its word times are to check.
    timedLine.manual = true;
    timedLine.wordsTimedByListening = true;
    timedLine.wordsSpread = false;
    // Heard words in order after the start, each with room for the rest.
    qint64 floor = start;
    for (int k = 1; k < n; ++k) {
        TimedWord& w = timedLine.words[k];
        if (w.startMs < 0)
            continue;
        w.startMs = std::clamp(w.startMs, floor + kMinWordMs, std::max(floor + kMinWordMs, limit - (n - k) * kMinWordMs));
        floor = w.startMs;
    }
    const qint64 leastEnd = std::max(floor + kMinWordMs, start + kMinLineMs);
    if (leastEnd > limit)
        return false;  // the words heard do not fit before the next line
    timedLine.endMs = std::clamp(found.endMs, leastEnd, limit);
    for (int k = 0; k < n; ++k) {
        TimedWord& w = timedLine.words[k];
        if (w.endMs >= 0)
            w.endMs = std::clamp(w.endMs, w.startMs, timedLine.endMs);
        if (w.endMs == w.startMs)
            w.endMs = -1;  // heard ending before where it now starts: until the next word
    }
    // A heard word followed by words not heard shares its time with them
    // (by length) rather than keeping it all: they are sung after it.
    for (int k = 0; k + 1 < n; ++k) {
        if (timedLine.words[k].startMs >= 0 && timedLine.words[k + 1].startMs < 0)
            timedLine.words[k].endMs = -1;
    }
    completeLineWords(timedLine);
    timedLine.words.last().endMs = timedLine.endMs;
    if (!lineTimed(timedLine) || timedLine.words.size() != line.words.size() || timedLine.startMs != start
        || timedLine.endMs > limit)
        return false;
    // Every word in the line, in order, each lasting a moment.
    for (int k = 0; k < n; ++k) {
        const TimedWord& w = timedLine.words[k];
        if (w.startMs < start || w.endMs <= w.startMs || w.endMs > timedLine.endMs
            || (k > 0 && w.startMs <= timedLine.words[k - 1].startMs))
            return false;
    }
    *result = timedLine;
    return true;
}

int sureWords(const LyricLine& line)
{
    return int(std::count_if(line.words.cbegin(), line.words.cend(),
                             [](const TimedWord& w) { return w.confidence >= kNotSureConfidence; }));
}

} // namespace

WordTimingReport timeWordsFromStarts(SongLyrics& lyrics, const WordTimingPlan& plan,
                                     const QList<QList<HeardWord>>& heardByPart)
{
    WordTimingReport report;
    // Every line is timed from the lyrics as they were (lines before it
    // that were just timed do not move its part).
    const SongLyrics before = lyrics;
    for (auto it = plan.partsOfLine.cbegin(); it != plan.partsOfLine.cend(); ++it) {
        const int l = it.key();
        if (l < 0 || l >= before.lines.size() || !lineTimed(before.lines[l]))
            continue;
        LyricLine best;
        bool found = false;
        bool bestOff = false;
        for (const int part : it.value()) {
            LyricLine candidate;
            bool off = false;
            if (part < 0 || part >= heardByPart.size() || !timeLineFrom(before, l, heardByPart[part], &candidate, &off))
                continue;
            if (!found || sureWords(candidate) > sureWords(best)) {
                best = candidate;
                bestOff = off;
                found = true;
            }
        }
        if (!found) {
            report.notHeard.append(l);
            continue;
        }
        lyrics.lines[l] = best;
        report.timed.append(l);
        report.words += int(best.words.size());
        report.wordsToCheck += int(best.words.size()) - sureWords(best);
        report.startsOff += bestOff ? 1 : 0;
    }
    return report;
}

} // namespace maker
