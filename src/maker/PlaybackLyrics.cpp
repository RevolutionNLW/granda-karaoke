#include "maker/PlaybackLyrics.h"

#include "maker/CdgLyricsWriter.h"

#include <algorithm>

namespace maker {

SongLyrics forPlayback(const SongLyrics& lyrics)
{
    // Every time moves by the whole offset, the last words too: the MP3's
    // audio (and so its end) comes that much later as well.
    SongLyrics out = lyrics;
    const auto shift = [](qint64 t) { return t < 0 ? t : t + kMp3LyricsOffsetMs; };
    for (LyricLine& line : out.lines) {
        line.startMs = shift(line.startMs);
        line.endMs = shift(line.endMs);
        for (TimedWord& w : line.words) {
            w.startMs = std::clamp(shift(w.startMs), line.startMs, line.endMs);
            w.endMs = std::clamp(shift(w.endMs), w.startMs, line.endMs);
        }
    }
    return out;
}

QList<PlaybackCountIn> countInsForPlayback(const KaraokeProject& project)
{
    QList<PlaybackCountIn> out;
    for (const CountIn& c : project.countIns) {
        const QList<qint64> dots = clearCountInDotTimes(c, project.timing, project.lyrics);
        if (dots.isEmpty() || out.size() >= lyrics::kMaxCountIns)
            continue;
        PlaybackCountIn p;
        for (const qint64 t : dots)
            p.dotsMs.append(t + kMp3LyricsOffsetMs);
        p.entranceMs = c.entranceMs + kMp3LyricsOffsetMs;
        out.append(p);
    }
    return out;
}

QByteArray cdgFor(const KaraokeProject& project)
{
    QList<CdgCountIn> countIns;
    for (const PlaybackCountIn& c : countInsForPlayback(project))
        countIns.append(CdgCountIn{c.dotsMs, c.entranceMs});
    const std::vector<std::uint8_t> data = writeCdgLyrics(forPlayback(project.lyrics), {}, nullptr, countIns);
    return QByteArray(reinterpret_cast<const char*>(data.data()), static_cast<qsizetype>(data.size()));
}

lyrics::ModernLyrics modernLyricsFor(const KaraokeProject& project, const QByteArray& audioSha256,
                                     const QString& mp3FileName)
{
    const SongLyrics played = forPlayback(project.lyrics);
    lyrics::ModernLyrics m;
    m.title = played.title;
    m.artist = played.artist;
    m.audioFile = mp3FileName;
    m.durationMs = played.durationMs;
    m.audioSha256 = audioSha256;
    m.offsetMs = kMp3LyricsOffsetMs;
    for (const LyricLine& line : played.lines) {
        lyrics::Line l;
        l.startMs = line.startMs;
        l.endMs = line.endMs;
        for (const TimedWord& w : line.words)
            l.words.append(lyrics::Word{w.text, w.startMs, w.endMs});
        m.lines.append(l);
    }
    // Everything else moves with the words, and stays inside what a player
    // accepts (up to a few seconds past the end).
    const qint64 last = m.durationMs + lyrics::kEndSlackMs;
    for (const PlaybackCountIn& c : countInsForPlayback(project)) {
        if (c.entranceMs <= last)
            m.countIns.append(lyrics::CountIn{c.dotsMs, c.entranceMs});
    }
    // Only the instrumental breaks are shown to the singer (a typed label
    // such as "Chorus" is for the editor).
    for (const SongSection& s : project.sections) {
        if (s.kind != QLatin1String("instrumental"))
            continue;
        const qint64 start = s.startMs + kMp3LyricsOffsetMs;
        const qint64 end = std::min(last, s.endMs + kMp3LyricsOffsetMs);
        if (end > start && m.sections.size() < lyrics::kMaxSections)
            m.sections.append(lyrics::Section{s.kind, start, end, s.label});
    }
    m.timing.meter = project.timing.meter.text();
    m.timing.confidence = project.timing.confidence;
    m.timing.manual = project.timing.tempoManual;
    for (const BeatAnchor& a : project.timing.anchors) {
        const qint64 ms = a.ms + kMp3LyricsOffsetMs;
        if (ms <= last && m.timing.anchors.size() < lyrics::kMaxAnchors)
            m.timing.anchors.append(lyrics::TimingAnchor{a.beat, ms});
    }
    if (m.timing.anchors.size() < 2)
        m.timing.anchors.clear();
    return m;
}

} // namespace maker
