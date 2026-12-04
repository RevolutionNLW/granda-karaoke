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

QByteArray cdgFor(const KaraokeProject& project)
{
    const std::vector<std::uint8_t> data = writeCdgLyrics(forPlayback(project.lyrics));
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
    return m;
}

} // namespace maker
