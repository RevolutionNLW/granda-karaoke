#include "maker/SongLyrics.h"

#include <QRegularExpression>
#include <QStringList>

namespace maker {

QString LyricLine::text() const
{
    QStringList parts;
    for (const TimedWord& word : words)
        parts << word.text;
    return parts.join(QLatin1Char(' '));
}

QString sectionLabel(const QString& text)
{
    // "[Verse 2]", "[Chorus: both]": square brackets around the whole line.
    static const QRegularExpression square(QStringLiteral("^\\s*\\[\\s*([^\\[\\]]{1,40}?)\\s*\\]\\s*:?\\s*$"));
    // "(Chorus)", "(Repeat chorus x2)", "(Verse 2)", "(Chorus: both)": round
    // brackets only around a part's name, with no more than a number, how
    // many times, or who sings it (a whole line in round brackets is often
    // sung: "(Ooh, ooh)", "(Chorus, we sing all night)").
    static const QRegularExpression round(
        QStringLiteral("^\\s*\\(\\s*((?:repeat\\s+(?:the\\s+)?)?%1(?:\\s+%1)?(?:\\s*\\d{1,2})?"
                       "(?:\\s*[x\\x{00d7}]\\s*\\d{1,2}|\\s+\\d{1,2}\\s*[x\\x{00d7}])?"
                       "(?:\\s*[:\\-\\x{2013}]\\s*[^():]{1,30}?)?)\\s*\\)\\s*:?\\s*$")
            .arg(QStringLiteral("(?:verse|chorus|pre-?chorus|bridge|intro|outro|hook|refrain|instrumental|solo|"
                                "interlude|break|coda|tag|ending)")),
        QRegularExpression::CaseInsensitiveOption);
    QRegularExpressionMatch match = square.match(text);
    if (!match.hasMatch())
        match = round.match(text);
    return match.hasMatch() ? match.captured(1).simplified() : QString();
}

QStringList wordsOf(const QList<LyricLine>& lines)
{
    QStringList words;
    for (const LyricLine& line : lines) {
        for (const TimedWord& w : line.words)
            words << w.text;
        words << QStringLiteral("\n");
    }
    return words;
}

QList<LyricLine> linesFromText(const QString& text)
{
    QList<LyricLine> lines;
    QString section;
    static const QRegularExpression space(QStringLiteral("\\s+"));
    for (const QString& raw : text.split(QLatin1Char('\n'))) {
        const QString label = sectionLabel(raw);
        if (!label.isEmpty()) {
            section = label;
            continue;
        }
        const QStringList words = raw.simplified().split(space, Qt::SkipEmptyParts);
        if (words.isEmpty())
            continue;
        LyricLine line;
        for (const QString& w : words)
            line.words.append(TimedWord{w, -1, -1});
        line.section = section;
        section.clear();
        lines.append(line);
    }
    return lines;
}

QString textOf(const QList<LyricLine>& lines)
{
    QStringList out;
    for (const LyricLine& line : lines) {
        // As the editor names a part (setLineSection), so that it reads back
        // as one (a name from an older or hand-made file may be longer).
        const QString section =
            QString(line.section).remove(QLatin1Char('[')).remove(QLatin1Char(']')).simplified().left(40);
        if (!section.isEmpty()) {
            if (!out.isEmpty())
                out << QString();
            out << QStringLiteral("[%1]").arg(section);
        }
        out << line.text();
    }
    return out.isEmpty() ? QString() : out.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

void tidyTimes(QList<LyricLine>& lines, qint64 durationMs, qint64 minLineMs)
{
    qint64 previousEnd = 0;
    for (LyricLine& line : lines) {
        if (line.startMs < 0)
            continue;
        line.startMs = qMax(line.startMs, previousEnd);
        line.endMs = qMax(line.endMs, line.startMs + minLineMs);
        if (durationMs > 0 && line.endMs > durationMs) {
            // Too close to the end: earlier, if that does not overlap.
            line.endMs = durationMs;
            line.startMs = qMax(previousEnd, qMin(line.startMs, durationMs - minLineMs));
        }
        if (line.endMs - line.startMs < minLineMs) {
            line.startMs = line.endMs = -1;
            for (TimedWord& w : line.words)
                w.startMs = w.endMs = -1;
            continue;
        }
        qint64 wordFloor = line.startMs;
        for (TimedWord& w : line.words) {
            if (w.startMs >= 0) {
                w.startMs = qBound(wordFloor, w.startMs, line.endMs);
                wordFloor = w.startMs;
            }
            if (w.endMs >= 0)
                w.endMs = qBound(qMax<qint64>(w.startMs, line.startMs), w.endMs, line.endMs);
        }
        previousEnd = line.endMs;
    }
}

bool completeTimes(SongLyrics& lyrics, QString* error)
{
    const auto fail = [error](const QString& why) {
        if (error)
            *error = why;
        return false;
    };
    if (lyrics.durationMs <= 0)
        return fail(QStringLiteral("the song's length is not known"));
    qint64 previousEnd = 0;
    for (int i = 0; i < lyrics.lines.size(); ++i) {
        LyricLine& line = lyrics.lines[i];
        const QString which = QStringLiteral("line %1").arg(i + 1);
        if (line.words.isEmpty())
            return fail(which + QStringLiteral(" has no words"));
        // Line times from its words when not given.
        if (line.startMs < 0 && line.words.first().startMs >= 0)
            line.startMs = line.words.first().startMs;
        if (line.endMs < 0 && line.words.last().endMs >= 0)
            line.endMs = line.words.last().endMs;
        if (line.startMs < 0 || line.endMs < 0)
            return fail(which + QStringLiteral(" has no time yet"));
        if (line.startMs < previousEnd)
            return fail(which + QStringLiteral(" starts before the line above it ends"));
        if (line.endMs <= line.startMs)
            return fail(which + QStringLiteral(" ends before it starts"));
        if (line.endMs > lyrics.durationMs)
            return fail(which + QStringLiteral(" runs past the end of the song"));
        // Words: keep the given times (clamped into the line and in order);
        // share the rest of the line out by length.
        int n = static_cast<int>(line.words.size());
        int i0 = 0;
        while (i0 < n) {
            if (line.words[i0].startMs >= 0) {
                line.words[i0].startMs = qBound(line.startMs, line.words[i0].startMs, line.endMs);
                if (i0 > 0)
                    line.words[i0].startMs = qMax(line.words[i0].startMs, line.words[i0 - 1].startMs);
                ++i0;
                continue;
            }
            // A run of words without times, shared out by length between the
            // previous word (or the line start) and the next timed word (or the
            // line end). A previous timed word without its own end takes its
            // share too, so it is not squeezed to nothing.
            int j = i0;
            while (j < n && line.words[j].startMs < 0)
                ++j;
            const auto length = [&](int k) { return qMax<qint64>(1, line.words[k].text.size()); };
            qint64 from = line.startMs;
            qint64 used = 0;
            qint64 letters = 0;
            if (i0 > 0) {
                const TimedWord& previous = line.words[i0 - 1];
                if (previous.endMs >= 0) {
                    from = qMax(previous.startMs, previous.endMs);
                } else {
                    from = previous.startMs;
                    used = letters = length(i0 - 1);
                }
            }
            const qint64 to = j < n ? qBound(from, line.words[j].startMs, line.endMs) : line.endMs;
            for (int k = i0; k < j; ++k)
                letters += length(k);
            for (int k = i0; k < j; ++k) {
                line.words[k].startMs = from + (to - from) * used / letters;
                used += length(k);
            }
            i0 = j;
        }
        for (int k = 0; k < n; ++k) {
            const qint64 next = k + 1 < n ? line.words[k + 1].startMs : line.endMs;
            if (line.words[k].endMs < 0 || line.words[k].endMs > next || line.words[k].endMs < line.words[k].startMs)
                line.words[k].endMs = next;
        }
        previousEnd = line.endMs;
    }
    return true;
}

} // namespace maker
