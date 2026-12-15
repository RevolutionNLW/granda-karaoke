#include "maker/ReviewFlags.h"

#include "maker/LyricsAlignment.h"

#include <QSet>

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

namespace maker {

static_assert(kDraftLineLetters <= kLongLineLetters, "lines the computer writes are not flagged as long");

namespace {

QString clockText(qint64 ms)
{
    ms = std::max<qint64>(0, ms);
    const qint64 seconds = ms / 1000;
    return QStringLiteral("%1:%2").arg(seconds / 60).arg(seconds % 60, 2, 10, QLatin1Char('0'));
}

bool timed(const LyricLine& line)
{
    return line.startMs >= 0 && line.endMs > line.startMs;
}

// Where singing was heard: sorted, touching or close spans joined.
std::vector<std::pair<qint64, qint64>> voiceSpans(const KaraokeProject& project, qint64 joinMs)
{
    std::vector<std::pair<qint64, qint64>> spans(project.voiceHeard.begin(), project.voiceHeard.end());
    std::sort(spans.begin(), spans.end());
    std::vector<std::pair<qint64, qint64>> joined;
    for (const auto& span : spans) {
        if (!joined.empty() && span.first - joined.back().second <= joinMs)
            joined.back().second = std::max(joined.back().second, span.second);
        else
            joined.push_back(span);
    }
    return joined;
}

// How much of [from, to) is inside the spans.
qint64 heardWithin(const std::vector<std::pair<qint64, qint64>>& spans, qint64 from, qint64 to)
{
    auto it = std::lower_bound(spans.begin(), spans.end(), std::pair<qint64, qint64>{from, from},
                               [](const auto& a, const auto& b) { return a.second < b.second; });
    qint64 total = 0;
    for (; it != spans.end() && it->first < to; ++it)
        total += std::max<qint64>(0, std::min(to, it->second) - std::max(from, it->first));
    return total;
}

bool writtenByComputer(const KaraokeProject& project)
{
    // "written by the computer (draft)" (the program), "<model> (draft, not
    // checked)" (fks-make-song).
    return project.transcriptionModel.contains(QLatin1String("draft"), Qt::CaseInsensitive);
}

QString plural(int n, const char* one, const char* many)
{
    return QString::fromLatin1(n == 1 ? one : many).arg(n);
}

// For each typed word of a timed line, what was heard in its place when that
// was clearly another word (empty: nothing else). The line's words and the
// words heard while it is sung (from kHeardBeforeLineMs before it starts)
// are lined up with the fewest changes; a heard word standing in for a typed
// word it does not match, heard surely (kSoundedDifferentConfidence), is
// "instead".
// Only ever shown: the typed words are never changed by it.
constexpr qint64 kHeardBeforeLineMs = 500;
struct Heard {
    qint64 startMs;
    QString word;   // normalised
    QString shown;  // as heard, without trailing punctuation
    double probability;
};
// What was heard, in time order (once for all the lines).
std::vector<Heard> heardInOrder(const QList<HeardWord>& heard)
{
    std::vector<Heard> out;
    out.reserve(static_cast<std::size_t>(heard.size()));
    for (const HeardWord& h : heard) {
        QString word = normaliseWord(h.text);
        if (word.isEmpty())
            continue;
        QString shown = h.text.trimmed();
        while (!shown.isEmpty() && QStringLiteral(",.;:!?").contains(shown.back()))
            shown.chop(1);
        out.push_back(Heard{h.startMs, std::move(word), std::move(shown), h.probability});
    }
    std::stable_sort(out.begin(), out.end(), [](const Heard& a, const Heard& b) { return a.startMs < b.startMs; });
    return out;
}
// All the comparing for one review together is bounded (lines that overlap,
// in a project changed by hand, could otherwise compare the same words over
// and over): past it, the rest is not compared.
constexpr qint64 kMaxComparedPairs = 4000000;
QStringList heardInstead(const LyricLine& line, const std::vector<Heard>& heard, qint64* budget)
{
    const int n = static_cast<int>(line.words.size());
    QStringList instead(n);
    auto it = std::lower_bound(heard.cbegin(), heard.cend(), line.startMs - kHeardBeforeLineMs,
                               [](const Heard& h, qint64 t) { return h.startMs < t; });
    std::vector<const Heard*> near;
    for (; n > 0 && it != heard.cend() && it->startMs < line.endMs; ++it) {
        if (qint64(n) * qint64(near.size() + 1) > *budget) {
            *budget = 0;  // too much to compare: the rest is not compared
            return instead;
        }
        near.push_back(&*it);
    }
    if (n == 0 || near.empty())
        return instead;
    *budget -= qint64(n) * qint64(near.size());
    QStringList typed, said;
    for (const TimedWord& w : line.words)
        typed << normaliseWord(w.text);
    for (const Heard* h : near)
        said << h->word;
    const QList<int> paired = lineUpWords(typed, said);
    for (int k = 0; k < n; ++k) {
        const int j = paired[k];
        if (j >= 0 && !typed[k].isEmpty() && said[j] != typed[k]
            && near[static_cast<std::size_t>(j)]->probability >= kSoundedDifferentConfidence)
            instead[k] = near[static_cast<std::size_t>(j)]->shown;
    }
    return instead;
}

} // namespace

QList<ReviewFlag> reviewFlags(const KaraokeProject& project)
{
    QList<ReviewFlag> songFlags;
    QList<ReviewFlag> flags;
    const auto& lines = project.lyrics.lines;
    const QSet<QString> checkedKeys(project.checked.cbegin(), project.checked.cend());
    const auto checked = [&checkedKeys](const QString& key) { return checkedKeys.contains(key); };

    // ---- The beat ----
    const TimingMap& timing = project.timing;
    if (!checked(QStringLiteral("beat"))) {
        QString text;
        if (!timing.hasGrid())
            text = QStringLiteral("No beat was found, so there are no count-in dots. Play the music and tap T on "
                                  "each beat.");
        else if (!timing.tempoManual && timing.confidence < kUnclearBeat)
            text = QStringLiteral("The beat was not heard clearly. Play the music and check it with Tap Along (A).");
        else if (!timing.meterManual && timing.meterConfidence < 0.5 && !lines.isEmpty())
            text = QStringLiteral("The time signature (%1) is a guess: check that the count-in dots fit the music.")
                       .arg(timing.meter.text());
        if (!text.isEmpty())
            songFlags.append(ReviewFlag{FlagKind::Beat, -1, -1, -1, -1, -1, text, QStringLiteral("beat")});
    }

    // ---- The sound ----
    const SoundLevel& level = project.level;
    if (level.measured && !checked(QStringLiteral("sound"))) {
        QString text;
        if (level.clips >= kClipsToCheck || level.clippedMs >= kClippedMsToCheck)
            text = QStringLiteral("The music without the voice is distorted (clipped) in %1 (%2 seconds in all). "
                                  "Listen to it; if it sounds harsh, try Again > Make the Music Again.")
                       .arg(level.clips == 1 ? QStringLiteral("one place") : QStringLiteral("%1 places").arg(level.clips))
                       .arg(level.clippedMs / 1000.0, 0, 'f', 1);
        else if (level.loudnessDb < kQuietDb)
            text = QStringLiteral("The music without the voice is very quiet (%1 dB): listen to check it is right.")
                       .arg(qRound(level.loudnessDb));
        if (!text.isEmpty())
            songFlags.append(ReviewFlag{FlagKind::Sound, -1, -1, -1, -1, -1, text, QStringLiteral("sound")});
    }

    // ---- Lines ----
    const auto voice = voiceSpans(project, 600);
    const bool computer = writtenByComputer(project);
    const std::vector<Heard> heard = computer ? std::vector<Heard>() : heardInOrder(project.heard);
    qint64 comparing = kMaxComparedPairs;
    for (int i = 0; i < lines.size(); ++i) {
        const LyricLine& line = lines[i];
        if (!timed(line)) {
            flags.append(ReviewFlag{FlagKind::NoTime, i, -1, -1, -1, -1,
                                    QStringLiteral("This line has no time yet: play the song and press Starts Here "
                                                   "when it is sung."),
                                    {}});
            continue;
        }
        if (line.manual) {
            // Placed by hand: only what the computer still guessed in it.
            if (wordsNeedTiming(line)) {
                flags.append(ReviewFlag{FlagKind::NotSure, i, -1, -1, line.startMs, line.endMs,
                                        QStringLiteral("Its words are only spread out evenly, not timed to the "
                                                       "singing: choose Again > Time the Words of the Lines Placed "
                                                       "by Hand."),
                                        {}});
                continue;
            }
            if (!line.wordsTimedByListening)
                continue;  // changed or checked by hand
            int guessed = 0, first = -1;
            for (int w = 0; w < line.words.size(); ++w) {
                if (line.words[w].confidence < kNotSureConfidence) {
                    ++guessed;
                    if (first < 0)
                        first = w;
                }
            }
            if (guessed > 0)
                flags.append(ReviewFlag{FlagKind::NotSure, i, first, -1, line.startMs, line.endMs,
                                        plural(guessed, "%1 word's time is not sure: play the line and check it.",
                                               "%1 words' times are not sure: play the line and check them."),
                                        {}});
            continue;
        }
        const qint64 duration = line.endMs - line.startMs;
        const int count = static_cast<int>(line.words.size());

        // Typed words that sounded like other words (each one is worth a
        // look: the typed words may be approximate, such as words found
        // online), then words not sure, or not heard.
        const QStringList instead = computer ? QStringList() : heardInstead(line, heard, &comparing);
        int differ = 0, firstDiffer = -1;
        for (int w = 0; w < instead.size(); ++w) {
            if (!instead[w].isEmpty() && ++differ == 1)
                firstDiffer = w;
        }
        int notSure = 0, notHeard = 0, first = firstDiffer;
        for (int w = 0; w < count; ++w) {
            const double c = line.words[w].confidence;
            if (c < 0 || (w < instead.size() && !instead[w].isEmpty()))
                continue;
            if (c == 0)
                ++notHeard;
            else if (c < kNotSureConfidence)
                ++notSure;
            else
                continue;
            if (first < 0 || w < first)
                first = w;
        }
        const bool manyNotHeard = notHeard >= std::max(2, int(std::ceil(count * 0.3)));
        if (differ > 0 || notSure > 0 || manyNotHeard) {
            QStringList parts;
            if (differ > 0)
                parts << QStringLiteral("\"%1\" sounded like \"%2\"%3")
                             .arg(line.words[firstDiffer].text, instead[firstDiffer],
                                  differ > 1 ? plural(differ - 1, " (and %1 more word sounded different)",
                                                      " (and %1 more words sounded different)")
                                             : QString());
            if (notSure > 0)
                parts << plural(notSure, "%1 word may be misheard", "%1 words may be misheard");
            if (manyNotHeard)
                parts << plural(notHeard, "%1 word was not heard (its time is a guess)",
                                "%1 words were not heard (their times are guesses)");
            flags.append(ReviewFlag{FlagKind::NotSure, i, first, -1, line.startMs, line.endMs,
                                    parts.join(QStringLiteral("; ")) + QLatin1Char('.'), {}});
        }

        // The same words over and over (only words the computer wrote: typed
        // lyrics may repeat on purpose).
        if (computer) {
            bool repeated = false;
            QString previousWord;
            int run = 0;
            for (const TimedWord& w : line.words) {
                const QString n = normaliseWord(w.text);
                run = !n.isEmpty() && n == previousWord ? run + 1 : 1;
                previousWord = n;
                if (run >= 4)
                    repeated = true;
            }
            const QString text = normaliseWord(line.text());
            const auto sameAs = [&](int k) {
                return k >= 0 && k < lines.size() && normaliseWord(lines[k].text()) == text;
            };
            if (!text.isEmpty() && ((sameAs(i - 1) && sameAs(i - 2)) || (sameAs(i - 1) && sameAs(i + 1))
                                    || (sameAs(i + 1) && sameAs(i + 2))))
                repeated = true;
            if (repeated)
                flags.append(ReviewFlag{FlagKind::Repeated, i, -1, -1, line.startMs, line.endMs,
                                        QStringLiteral("The same words over and over: the computer may have got "
                                                       "stuck. Check them against the singing."),
                                        {}});
        }

        // Timing that singing does not do.
        QString odd;
        if (count >= 2 && duration < 100 * count)
            odd = QStringLiteral("Too quick to sing (%1 words in %2 seconds).").arg(count).arg(duration / 1000.0, 0, 'f', 1);
        else if (duration > 20000)
            odd = QStringLiteral("The line lasts %1 seconds.").arg(duration / 1000);
        int oddWord = -1;
        if (odd.isEmpty()) {
            for (int w = 0; w + 1 < count; ++w) {
                const TimedWord& word = line.words[w];
                if (word.startMs >= 0 && word.endMs - word.startMs > 6000) {
                    odd = QStringLiteral("A word lasts %1 seconds.").arg((word.endMs - word.startMs) / 1000);
                    oddWord = w;
                    break;
                }
            }
        }
        if (!odd.isEmpty())
            flags.append(ReviewFlag{FlagKind::OddTiming, i, oddWord, -1, line.startMs, line.endMs, odd, {}});

        // Shown where nobody sings.
        if (!voice.empty() && duration >= 500 && heardWithin(voice, line.startMs, line.endMs) * 100 < duration * 15)
            flags.append(ReviewFlag{FlagKind::NoVoice, i, -1, -1, line.startMs, line.endMs,
                                    QStringLiteral("No singing is heard while this line is shown: is its time "
                                                   "right?"),
                                    {}});

        // Long, or a scrap.
        const int letters = static_cast<int>(line.text().size());
        if (letters > kLongLineLetters)
            flags.append(ReviewFlag{FlagKind::LongLine, i, -1, -1, line.startMs, line.endMs,
                                    QStringLiteral("A long line (%1 letters): it is easier to read split in two.")
                                        .arg(letters),
                                    {}});
        else if (count <= 2 && duration < 1500 && i > 0 && timed(lines[i - 1])
                 && line.startMs - lines[i - 1].endMs <= 500)
            flags.append(ReviewFlag{FlagKind::ShortLine, i, -1, -1, line.startMs, line.endMs,
                                    QStringLiteral("A short line right after the one before: should they be one "
                                                   "line (Join)?"),
                                    {}});
    }

    // ---- Singing with no words ----
    if (!voice.empty()) {
        std::vector<std::pair<qint64, qint64>> covered;
        for (const LyricLine& line : lines) {
            if (timed(line))
                covered.emplace_back(line.startMs - 300, line.endMs + 300);
        }
        std::sort(covered.begin(), covered.end());
        // Joined, so both ends ascend: one pass over the lines and the voice
        // together (a long song does not cost lines times spans).
        std::vector<std::pair<qint64, qint64>> merged;
        for (const auto& c : covered) {
            if (!merged.empty() && c.first <= merged.back().second)
                merged.back().second = std::max(merged.back().second, c.second);
            else
                merged.push_back(c);
        }
        std::size_t first = 0;
        int reported = 0;
        for (const auto& [from, to] : voice) {
            // The parts of the span no line covers.
            while (first < merged.size() && merged[first].second <= from)
                ++first;
            qint64 at = from;
            for (std::size_t k = first; k < merged.size(); ++k) {
                const auto& [cFrom, cTo] = merged[k];
                if (cFrom >= to)
                    break;
                if (cFrom - at >= kMissingWordsMs && reported < 500) {
                    const QString key = QStringLiteral("voice:%1").arg(at / 100);
                    if (!checked(key)) {
                        flags.append(ReviewFlag{FlagKind::MissingWords, -1, -1, -1, at, cFrom,
                                                QStringLiteral("Singing is heard from %1 to %2 but there are no "
                                                               "words. Add a line, or say it is right.")
                                                    .arg(clockText(at), clockText(cFrom)),
                                                key});
                        ++reported;
                    }
                }
                at = std::max(at, cTo);
            }
            if (to - at >= kMissingWordsMs && reported < 500) {
                const QString key = QStringLiteral("voice:%1").arg(at / 100);
                if (!checked(key)) {
                    flags.append(ReviewFlag{FlagKind::MissingWords, -1, -1, -1, at, to,
                                            QStringLiteral("Singing is heard from %1 to %2 but there are no words. "
                                                           "Add a line, or say it is right.")
                                                .arg(clockText(at), clockText(to)),
                                            key});
                    ++reported;
                }
            }
        }
    }

    // ---- Count-ins over singing ----
    for (int c = 0; c < project.countIns.size(); ++c) {
        const CountIn& countIn = project.countIns[c];
        if (!countIn.enabled)
            continue;
        const QList<qint64> dots = countInDotTimes(countIn, timing);
        if (dots.isEmpty())
            continue;
        const QList<qint64> shown = clearCountInDotTimes(countIn, timing, project.lyrics);
        if (shown.size() >= dots.size())
            continue;
        const QString key = QStringLiteral("countin:%1").arg(countIn.entranceMs / 10);
        if (checked(key))
            continue;
        int line = -1;
        for (int i = 0; i < lines.size(); ++i) {
            if (timed(lines[i]) && lines[i].startMs >= countIn.entranceMs - kCountInEntranceSlackMs) {
                line = i;
                break;
            }
        }
        const QString text = shown.isEmpty()
                                 ? QStringLiteral("The count-in at %1 is not shown: the words before are still "
                                                  "being sung. Fewer dots, or none?")
                                       .arg(clockText(countIn.entranceMs))
                                 : QStringLiteral("The count-in at %1 shows %2 of its %3 dots: the words before are "
                                                  "still being sung.")
                                       .arg(clockText(countIn.entranceMs))
                                       .arg(shown.size())
                                       .arg(dots.size());
        flags.append(ReviewFlag{FlagKind::CountIn, line, -1, c, dots.first(), countIn.entranceMs, text, key});
    }

    // In song order: by where they are (a line with no time goes where its
    // neighbours put it).
    std::vector<qint64> lineAt(lines.size(), 0);
    qint64 last = 0;
    for (int i = 0; i < lines.size(); ++i) {
        if (timed(lines[i]))
            last = lines[i].startMs;
        lineAt[i] = last;
    }
    const auto where = [&](const ReviewFlag& f) {
        if (f.fromMs >= 0)
            return f.fromMs;
        return f.line >= 0 ? lineAt[f.line] : qint64(0);
    };
    std::stable_sort(flags.begin(), flags.end(),
                     [&](const ReviewFlag& a, const ReviewFlag& b) { return where(a) < where(b); });
    return songFlags + flags;
}

bool markChecked(KaraokeProject& project, const ReviewFlag& flag)
{
    if (!flag.canBeChecked())
        return false;
    if (!flag.key.isEmpty()) {
        if (project.checked.contains(flag.key) || project.checked.size() >= kMaxProjectChecked)
            return false;
        project.checked.append(flag.key);
        return true;
    }
    if (flag.line < 0 || flag.line >= project.lyrics.lines.size())
        return false;
    LyricLine& line = project.lyrics.lines[flag.line];
    if (!line.manual) {
        line.manual = true;
        return true;
    }
    // Set by hand already: its word times are right as they are (timed by
    // listening, or only spread out evenly).
    if (line.wordsTimedByListening) {
        line.wordsTimedByListening = false;
        return true;
    }
    if (wordsNeedTiming(line)) {
        for (TimedWord& w : line.words)
            w.confidence = 1.0;
        line.wordsSpread = false;  // right as they are
        return true;
    }
    return false;
}

TimingSummary timingSummary(const KaraokeProject& project)
{
    TimingSummary s;
    const auto& lines = project.lyrics.lines;
    s.lines = int(lines.size());
    for (int i = 0; i < lines.size(); ++i) {
        const LyricLine& line = lines[i];
        if (!timed(line)) {
            ++s.untimed;
            if (s.firstUntimed < 0)
                s.firstUntimed = i;
            continue;
        }
        ++s.timed;
        if (line.manual)
            ++s.placedByHand;
        bool check = false;
        if (wordsNeedTiming(line)) {
            ++s.spreadOnly;
            check = true;
        }
        if (line.wordsTimedByListening) {
            for (const TimedWord& w : line.words) {
                if (w.confidence < kNotSureConfidence) {
                    ++s.wordsToCheck;
                    check = true;
                }
            }
        }
        if (check && s.firstToCheck < 0)
            s.firstToCheck = i;
    }
    return s;
}

} // namespace maker
