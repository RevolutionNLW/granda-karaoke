#include "maker/VoiceTiming.h"

#include "maker/LyricsEditing.h"
#include "maker/ReviewFlags.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <cmath>

namespace maker {

namespace {

bool timed(const LyricLine& line)
{
    return line.startMs >= 0 && line.endMs > line.startMs;
}

void untime(LyricLine& line)
{
    line.startMs = line.endMs = -1;
    for (TimedWord& w : line.words) {
        w.startMs = w.endMs = -1;
        w.confidence = -1;
    }
}

// Only the times of `from` (and what they mean) on `to`'s words.
LyricLine withTimesOf(const LyricLine& to, const LyricLine& from)
{
    LyricLine line = to;
    line.startMs = from.startMs;
    line.endMs = from.endMs;
    for (int w = 0; w < line.words.size() && w < from.words.size(); ++w) {
        line.words[w].startMs = from.words[w].startMs;
        line.words[w].endMs = from.words[w].endMs;
        line.words[w].confidence = from.words[w].confidence;
    }
    line.wordsTimedByListening = false;
    line.wordsSpread = false;
    return line;
}

bool sameWords(const LyricLine& a, const LyricLine& b)
{
    if (a.words.size() != b.words.size())
        return false;
    for (int w = 0; w < a.words.size(); ++w) {
        if (a.words[w].text != b.words[w].text)
            return false;
    }
    return true;
}

} // namespace

QByteArray wordsForVoiceTiming(const QList<LyricLine>& lines)
{
    QJsonArray all;
    for (const LyricLine& line : lines) {
        QJsonArray words;
        for (const TimedWord& w : line.words)
            words.append(w.text);
        all.append(words);
    }
    return QJsonDocument(QJsonObject{{QStringLiteral("lines"), all}}).toJson(QJsonDocument::Compact);
}

bool readVoiceTiming(const QByteArray& json, const QList<LyricLine>& lines, qint64 durationMs, qint64 lateMs,
                     VoiceTiming* timing, QString* error)
{
    const auto fail = [error](const QString& why) {
        if (error)
            *error = why;
        return false;
    };
    QJsonParseError parse{};
    const QJsonDocument doc = QJsonDocument::fromJson(json, &parse);
    if (parse.error != QJsonParseError::NoError || !doc.isObject() || doc.object().value(QStringLiteral("format")).toInt() != 1)
        return fail(QStringLiteral("the word timing could not be read"));
    const QJsonArray all = doc.object().value(QStringLiteral("lines")).toArray();
    if (all.size() != lines.size())
        return fail(QStringLiteral("the word timing is for other lyrics"));
    VoiceTiming out;
    qint64 last = -1;
    const qint64 latest = std::max<qint64>(0, durationMs) + 2000;
    for (int l = 0; l < all.size(); ++l) {
        const QJsonArray words = all.at(l).toObject().value(QStringLiteral("words")).toArray();
        if (words.size() != lines[l].words.size())
            return fail(QStringLiteral("the word timing is for other lyrics"));
        QList<VoiceWord> line;
        for (const QJsonValue v : words) {
            const QJsonObject o = v.toObject();
            if (!o.value(QStringLiteral("start")).isDouble() || !o.value(QStringLiteral("end")).isDouble())
                return fail(QStringLiteral("the word timing could not be read"));
            VoiceWord w;
            const qint64 start = o.value(QStringLiteral("start")).toInteger(-1);
            const qint64 end = o.value(QStringLiteral("end")).toInteger(-1);
            const double score = o.value(QStringLiteral("score")).toDouble(0);
            if (start >= 0) {
                if (end < start || start > latest || !std::isfinite(score))
                    return fail(QStringLiteral("the word timing could not be read"));
                w.startMs = std::max<qint64>(0, start - lateMs);
                w.endMs = std::max(w.startMs + 1, end - lateMs);
                w.score = std::clamp(score, 0.0, 1.0);
                if (w.startMs < last)
                    return fail(QStringLiteral("the word timing is out of order"));
                last = w.startMs;
            }
            line.append(w);
        }
        out.lines.append(line);
    }
    *timing = out;
    return true;
}

VoiceTimingReport timeFromVoice(QList<LyricLine>& lines, const VoiceTiming& voice)
{
    VoiceTimingReport report;
    if (voice.lines.size() != lines.size())
        return report;
    const QList<LyricLine> before = lines;
    QList<bool> fromVoice(lines.size(), false);
    QList<bool> notSure(lines.size(), false);
    for (int l = 0; l < lines.size(); ++l) {
        LyricLine& line = lines[l];
        const QList<VoiceWord>& v = voice.lines[l];
        if (line.manual || v.size() != line.words.size())
            continue;
        int withTime = 0;
        int missing = 0;
        int agree = 0;
        int disagree = 0;
        double scores = 0;
        for (int w = 0; w < v.size(); ++w) {
            if (v[w].startMs < 0) {
                if (!normaliseWord(line.words[w].text).isEmpty())
                    ++missing;  // a word with something to sing that could not be placed
                continue;
            }
            ++withTime;
            scores += v[w].score;
            const TimedWord& heard = line.words[w];
            if (heard.startMs >= 0 && heard.confidence > 0) {
                const qint64 apart = std::abs(heard.startMs - v[w].startMs);
                agree += apart <= kAgreeMs ? 1 : 0;
                disagree += apart > kDisagreeMs ? 1 : 0;
            }
        }
        if (withTime == 0)
            continue;  // nothing in it to sing: left as it is
        const double mean = scores / withTime;
        // Placed with confidence by the voice timing, or (less clearly)
        // where the recogniser heard the same words.
        const bool trusted = missing == 0 && (mean >= kSureLineScore || agree > disagree);
        if (!trusted) {
            notSure[l] = true;
            for (TimedWord& w : line.words) {
                if (w.confidence > kToCheckConfidence)
                    w.confidence = kToCheckConfidence;
            }
            continue;
        }
        for (int w = 0; w < v.size(); ++w) {
            TimedWord& word = line.words[w];
            if (v[w].startMs < 0) {
                word.startMs = word.endMs = -1;  // shared out below (nothing to sing)
                word.confidence = kVoiceOnlyConfidence;
                continue;
            }
            double confidence = kVoiceOnlyConfidence;
            if (word.startMs >= 0 && word.confidence > 0) {
                const qint64 apart = std::abs(word.startMs - v[w].startMs);
                if (apart <= kAgreeMs)
                    confidence = kAgreedConfidence;
                else if (apart > kDisagreeMs)
                    confidence = kToCheckConfidence;  // heard somewhere else: one of them is wrong
            }
            word.startMs = v[w].startMs;
            word.endMs = std::max(v[w].endMs, v[w].startMs + 1);
            word.confidence = confidence;
        }
        qint64 first = -1;
        qint64 lastEnd = -1;
        for (const TimedWord& w : std::as_const(line.words)) {
            if (w.startMs < 0)
                continue;
            if (first < 0)
                first = w.startMs;
            lastEnd = std::max(lastEnd, w.endMs);
        }
        line.startMs = first;
        line.endMs = std::max(lastEnd, first + 1);
        line.wordsTimedByListening = false;
        line.wordsSpread = false;
        completeLineWords(line);
        fromVoice[l] = true;
    }
    // Order: the voice timing's lines come in order and never overlap one
    // another; a line set by hand stays where it is, so a voice-timed line
    // that would overlap one goes back to what it was (and is not sure); a
    // line it could not place that would overlap a placed one loses its
    // time (for the user to set).
    const auto overlaps = [&](int a, int b) {  // a before b
        return timed(lines[a]) && timed(lines[b]) && lines[a].endMs > lines[b].startMs;
    };
    for (int l = 0; l < lines.size(); ++l) {
        if (!fromVoice[l])
            continue;
        bool clash = false;
        for (int k = l - 1; k >= 0 && !clash; --k) {
            if (!timed(lines[k]))
                continue;
            clash = lines[k].manual && (overlaps(k, l) || lines[k].startMs > lines[l].startMs);
            if (!lines[k].manual)
                break;
        }
        for (int k = l + 1; k < lines.size() && !clash; ++k) {
            if (!timed(lines[k]))
                continue;
            clash = lines[k].manual && (overlaps(l, k) || lines[k].startMs < lines[l].startMs);
            if (!lines[k].manual)
                break;
        }
        if (clash) {
            lines[l] = before[l];
            fromVoice[l] = false;
            notSure[l] = true;
            for (TimedWord& w : lines[l].words) {
                if (w.confidence > kToCheckConfidence)
                    w.confidence = kToCheckConfidence;
            }
        }
    }
    for (int l = 0; l < lines.size(); ++l) {
        if (!notSure[l] || !timed(lines[l]) || lines[l].manual)
            continue;
        bool clash = false;
        for (int k = 0; k < lines.size() && !clash; ++k) {
            if (k == l || !fromVoice[k] || !timed(lines[k]))
                continue;
            clash = k < l ? (lines[k].endMs > lines[l].startMs || lines[k].startMs > lines[l].startMs)
                          : (lines[l].endMs > lines[k].startMs || lines[l].startMs > lines[k].startMs);
        }
        if (clash)
            untime(lines[l]);
    }
    for (int l = 0; l < lines.size(); ++l) {
        if (fromVoice[l]) {
            report.timed.append(l);
            for (const TimedWord& w : std::as_const(lines[l].words)) {
                ++report.words;
                report.agreed += w.confidence >= kAgreedConfidence ? 1 : 0;
                report.wordsToCheck += w.confidence < kNotSureConfidence ? 1 : 0;
            }
        } else if (notSure[l]) {
            report.notSure.append(l);
        }
    }
    return report;
}

bool timeFromVoiceFile(QList<LyricLine>& lines, const QString& path, qint64 durationMs, VoiceTimingReport* report,
                       QString* error)
{
    if (error)
        error->clear();
    QFile file(path);
    if (!file.exists() || !file.open(QIODevice::ReadOnly))
        return false;
    VoiceTiming timing;
    if (!readVoiceTiming(file.read(64 * 1024 * 1024), lines, durationMs, 0, &timing, error))
        return false;
    const VoiceTimingReport found = timeFromVoice(lines, timing);
    tidyTimes(lines, durationMs);
    if (report)
        *report = found;
    return true;
}

QList<RefinedLine> refinedTiming(const SongLyrics& lyrics, const QList<HeardWord>& heard, const VoiceTiming& voice)
{
    // The song timed afresh, as when it is made (nothing set by hand).
    QList<LyricLine> fresh = lyrics.lines;
    for (LyricLine& line : fresh) {
        line.manual = false;
        line.wordsTimedByListening = false;
        line.wordsSpread = false;
        untime(line);
    }
    if (alignLyrics(fresh, heard).tooLong) {
        for (LyricLine& line : fresh)
            untime(line);
    }
    tidyTimes(fresh, lyrics.durationMs);
    const VoiceTimingReport report = timeFromVoice(fresh, voice);
    tidyTimes(fresh, lyrics.durationMs);
    QList<RefinedLine> out;
    for (int l = 0; l < lyrics.lines.size(); ++l) {
        RefinedLine r;
        r.line = l;
        r.before = lyrics.lines[l];
        r.after = r.before;
        if (!report.timed.contains(l) || !timed(fresh[l]) || !sameWords(fresh[l], r.before)) {
            r.kind = RefinedLine::Kind::NotSure;
            out.append(r);
            continue;
        }
        r.after = withTimesOf(r.before, fresh[l]);
        const LyricLine& a = r.before;
        const LyricLine& b = r.after;
        if (!timed(a)) {
            r.moveMs = -1;  // it had no time
        } else {
            qint64 most = std::max(std::abs(a.startMs - b.startMs), std::abs(a.endMs - b.endMs));
            for (int w = 0; w < a.words.size(); ++w) {
                if (a.words[w].startMs < 0 || b.words[w].startMs < 0)
                    most = std::max<qint64>(most, kSameTimingMs);
                else
                    most = std::max(most, std::abs(a.words[w].startMs - b.words[w].startMs));
            }
            r.moveMs = most;
        }
        if (r.moveMs >= 0 && r.moveMs < kSameTimingMs)
            r.kind = RefinedLine::Kind::Same;
        else
            r.kind = r.before.manual ? RefinedLine::Kind::HandSet : RefinedLine::Kind::Better;
        r.chosen = r.kind == RefinedLine::Kind::Better;
        out.append(r);
    }
    return out;
}

int applyRefinedTiming(QList<LyricLine>& lines, const QList<RefinedLine>& proposal, int* givenWay)
{
    const QList<LyricLine> before = lines;
    QList<bool> taken(lines.size(), false);
    for (const RefinedLine& r : proposal) {
        if (!r.chosen || r.kind == RefinedLine::Kind::NotSure || r.kind == RefinedLine::Kind::Same || r.line < 0
            || r.line >= lines.size() || !sameWords(lines[r.line], r.after) || !timed(r.after))
            continue;
        // Only the times: the words, and all else about the line, stay.
        lines[r.line] = withTimesOf(lines[r.line], r.after);
        taken[r.line] = true;
    }
    // A new timing that runs into a line kept as it is (or out of order)
    // gives way: the old one comes back, until every line fits.
    int gaveWay = 0;
    for (int pass = 0; pass <= lines.size(); ++pass) {
        bool reverted = false;
        int previous = -1;
        for (int l = 0; l < lines.size() && !reverted; ++l) {
            if (!timed(lines[l]))
                continue;
            if (previous >= 0 && (lines[previous].endMs > lines[l].startMs || lines[previous].startMs >= lines[l].startMs)) {
                const int giveWay = taken[l] ? l : previous;
                if (taken[giveWay]) {
                    lines[giveWay] = before[giveWay];
                    taken[giveWay] = false;
                    ++gaveWay;
                    reverted = true;
                }
            }
            previous = l;
        }
        if (!reverted)
            break;
    }
    if (givenWay)
        *givenWay = gaveWay;
    return int(std::count(taken.cbegin(), taken.cend(), true));
}

} // namespace maker
