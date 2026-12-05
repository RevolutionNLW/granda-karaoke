#include "maker/SoundLevel.h"

#include <QFile>
#include <QJsonDocument>
#include <QSaveFile>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace maker {

namespace {

bool fail(QString* error, const QString& why)
{
    if (error)
        *error = why;
    return false;
}

} // namespace

bool measureLevel(const QString& wavPath, SoundLevel* level, QString* error, const std::function<bool()>& stop)
{
    *level = SoundLevel{};
    QFile file(wavPath);
    if (!file.open(QIODevice::ReadOnly))
        return fail(error, QStringLiteral("the music could not be read"));
    char riff[12];
    if (file.read(riff, 12) != 12 || qstrncmp(riff, "RIFF", 4) != 0 || qstrncmp(riff + 8, "WAVE", 4) != 0)
        return fail(error, QStringLiteral("the music is not a WAV file"));
    int channels = 0, rate = 0, bits = 0;
    qint64 dataSize = -1;
    // Chunks, each checked against what is left of the file.
    while (!file.atEnd()) {
        char header[8];
        if (file.read(header, 8) != 8)
            break;
        const quint32 size = qFromLittleEndian<quint32>(header + 4);
        const qint64 left = file.size() - file.pos();
        if (qstrncmp(header, "fmt ", 4) == 0) {
            if (size < 16 || size > 1024 || qint64(size) > left)
                return fail(error, QStringLiteral("the music's WAV header is damaged"));
            const QByteArray fmt = file.read(size);
            const auto* f = reinterpret_cast<const uchar*>(fmt.constData());
            const quint16 format = qFromLittleEndian<quint16>(f);
            channels = qFromLittleEndian<quint16>(f + 2);
            rate = int(qFromLittleEndian<quint32>(f + 4));
            const quint32 byteRate = qFromLittleEndian<quint32>(f + 8);
            const quint16 blockAlign = qFromLittleEndian<quint16>(f + 12);
            bits = qFromLittleEndian<quint16>(f + 14);
            if ((format != 1 && format != 0xFFFE) || bits != 16 || channels < 1 || channels > 8 || rate < 8000
                || rate > 192000 || blockAlign != 2 * channels || byteRate != quint32(rate) * blockAlign)
                return fail(error, QStringLiteral("the music is not 16-bit PCM"));
            if (format == 0xFFFE) {
                // WAVE_FORMAT_EXTENSIBLE: only PCM with all 16 bits used.
                static const uchar pcmTail[14] = {0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80,
                                                  0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71};
                const quint16 extra = qFromLittleEndian<quint16>(f + 16);
                if (size < 40 || extra < 22 || 18u + extra > size || qFromLittleEndian<quint16>(f + 18) != 16
                    || qFromLittleEndian<quint16>(f + 24) != 1 || memcmp(f + 26, pcmTail, sizeof pcmTail) != 0)
                    return fail(error, QStringLiteral("the music is not 16-bit PCM"));
            }
            if (size % 2)
                file.read(1);
        } else if (qstrncmp(header, "data", 4) == 0) {
            // A file cut short is not measured as if it were the whole song
            // (a size left unset by a writer that could not go back, ~0, runs
            // to the end).
            if (size == 0xFFFFFFFFu)
                dataSize = left;
            else if (qint64(size) > left)
                return fail(error, QStringLiteral("the music's WAV file is cut short"));
            else
                dataSize = size;
            break;
        } else {
            if (qint64(size) > left)
                break;
            file.seek(file.pos() + size + (size % 2));
        }
    }
    if (channels == 0 || dataSize < 0)
        return fail(error, QStringLiteral("the music's WAV header is damaged"));

    // A last frame cut short (a byte or two) is left out, as players do.
    const qint64 frameBytes = 2LL * channels;
    const qint64 maxFrames = qint64(rate) * 2 * 60 * 60;
    const qint64 frames = std::min(dataSize / frameBytes, maxFrames);
    const qint64 apart = std::max<qint64>(1, rate / 10);  // clips 0.1 s apart are separate places
    std::vector<int> run(channels, 0);
    qint64 clippedFrames = 0;
    qint64 countedTo = 0;  // frames before this are already counted as clipped (once, whatever the channels)
    qint64 lastClip = -apart - 1;
    int peak = 0;
    long double power = 0;
    const qint64 blockFrames = 16384;
    QByteArray block;
    for (qint64 done = 0; done < frames;) {
        if (stop && stop())
            return fail(error, QStringLiteral("cancelled"));
        const qint64 want = std::min(blockFrames, frames - done);
        block = file.read(want * frameBytes);
        const qint64 got = block.size() / frameBytes;
        if (got <= 0)
            break;
        const auto* samples = reinterpret_cast<const uchar*>(block.constData());
        for (qint64 f = 0; f < got; ++f) {
            bool clippedHere = false;
            bool runStarts = false;  // a channel's run just became long enough: its first frames count too
            for (int c = 0; c < channels; ++c) {
                const int s = qFromLittleEndian<qint16>(samples + 2 * (f * channels + c));
                const int a = std::abs(s);
                peak = std::max(peak, a);
                power += double(s) * s;
                if (a >= 32767) {
                    if (++run[c] >= kClipRunSamples) {
                        clippedHere = true;
                        runStarts = runStarts || run[c] == kClipRunSamples;
                    }
                } else {
                    run[c] = 0;
                }
            }
            if (clippedHere) {
                const qint64 at = done + f;
                const qint64 from = std::max(countedTo, runStarts ? at - (kClipRunSamples - 1) : at);
                clippedFrames += at + 1 - from;
                countedTo = at + 1;
                if (at - lastClip > apart)
                    ++level->clips;
                lastClip = at;
            }
        }
        done += got;
        if (got < want)
            break;
    }
    const qint64 measured = std::max<qint64>(1, std::min(frames, dataSize / frameBytes));
    level->measured = true;
    level->peakDb = peak > 0 ? 20 * std::log10(peak / 32768.0) : -120;
    const double rms = std::sqrt(double(power / (measured * channels))) / 32768.0;
    level->loudnessDb = rms > 0 ? std::max(-120.0, 20 * std::log10(rms)) : -120;
    level->clippedMs = clippedFrames * 1000 / rate;
    return true;
}

QJsonObject levelToJson(const SoundLevel& level)
{
    if (!level.measured)
        return {};
    return QJsonObject{{QStringLiteral("peakDb"), std::round(level.peakDb * 100) / 100},
                       {QStringLiteral("loudnessDb"), std::round(level.loudnessDb * 100) / 100},
                       {QStringLiteral("clips"), level.clips},
                       {QStringLiteral("clippedMs"), level.clippedMs}};
}

SoundLevel levelFromJson(const QJsonObject& json)
{
    SoundLevel level;
    const double peak = json.value(QStringLiteral("peakDb")).toDouble(1);
    const double loudness = json.value(QStringLiteral("loudnessDb")).toDouble(1);
    const int clips = json.value(QStringLiteral("clips")).toInt(-1);
    const qint64 clipped = json.value(QStringLiteral("clippedMs")).toInteger(-1);
    if (!(peak >= -120 && peak <= 0) || !(loudness >= -120 && loudness <= 0) || clips < 0 || clips > 10000000
        || clipped < 0 || clipped > 24LL * 60 * 60 * 1000)
        return {};
    level.measured = true;
    level.peakDb = peak;
    level.loudnessDb = loudness;
    level.clips = clips;
    level.clippedMs = clipped;
    return level;
}

bool writeLevelFile(const SoundLevel& level, const QString& path)
{
    QSaveFile file(path);
    const QByteArray json = QJsonDocument(levelToJson(level)).toJson(QJsonDocument::Compact);
    return file.open(QIODevice::WriteOnly) && file.write(json) == json.size() && file.commit();
}

SoundLevel readLevelFile(const QString& path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    const QByteArray json = file.read(4096);
    return levelFromJson(QJsonDocument::fromJson(json).object());
}

} // namespace maker
