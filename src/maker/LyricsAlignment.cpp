#include "maker/LyricsAlignment.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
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

// 0 = the same word, 1 = close enough to be the same sung word, 2 = different
// (costs doubled so the alignment stays in whole numbers).
int matchCost(const QString& typed, const QString& heard)
{
    if (typed == heard)
        return 0;
    const int longest = std::max<int>(typed.size(), heard.size());
    if (longest >= 4 && editDistance(typed, heard) <= std::max(1, longest / 4))
        return 1;
    return 2;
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

QList<HeardWord> heardWordsFromWhisperJson(const QByteArray& json, QString* error)
{
    QJsonParseError parse{};
    const QJsonDocument doc = QJsonDocument::fromJson(json, &parse);
    if (parse.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error)
            *error = QStringLiteral("the transcription could not be read");
        return {};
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
        // With voice detection on, whisper.cpp gives segment times in the
        // song's time; token offsets are in the time of the speech-only audio
        // (pauses taken out) and only the DTW times are mapped back (in the
        // versions the engine uses). DTW times lying before their segment mean
        // an engine that does not map them: refused rather than guessed, as
        // such lyrics would run ahead of the singing.
        const QJsonObject segOffsets = seg.value(QStringLiteral("offsets")).toObject();
        const qint64 segFrom = segOffsets.value(QStringLiteral("from")).toInteger(-1);
        const qint64 segTo = segOffsets.value(QStringLiteral("to")).toInteger(-1);
        const qint64 firstTime = tokens.first().dtw >= 0 ? tokens.first().dtw : tokens.first().from;
        if (segFrom >= 0 && firstTime + 1000 < segFrom) {
            if (error)
                *error = QStringLiteral("the times of the words could not be read (the Song Maker engine needs "
                                        "setting up again)");
            return {};
        }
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
        cost[at(i, 0)] = static_cast<int>(2 * i);
    for (std::size_t j = 0; j <= m; ++j)
        cost[at(0, j)] = static_cast<int>(2 * j);
    for (std::size_t i = 1; i <= n; ++i) {
        for (std::size_t j = 1; j <= m; ++j) {
            cost[at(i, j)] = std::min({cost[at(i - 1, j)] + 2, cost[at(i, j - 1)] + 2,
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
            if (c < 2) {
                matchOf[i - 1] = static_cast<int>(j - 1);
                exact[i - 1] = c == 0;
            }
            --i;
            --j;
        } else if (cost[at(i, j)] == cost[at(i - 1, j)] + 2) {
            --i;
        } else {
            --j;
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
        line.startMs = std::max(previousEnd, line.words[first].startMs - before);
        line.endMs = std::max(line.startMs + 200, line.words[last].endMs + after);
        // Matched words keep their order inside the line.
        for (int w = 0; w < count; ++w) {
            if (line.words[w].startMs >= 0)
                line.words[w].startMs = std::max(line.words[w].startMs, line.startMs);
        }
        previousEnd = line.endMs;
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

} // namespace maker
