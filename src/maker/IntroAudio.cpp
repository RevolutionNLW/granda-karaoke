#include "maker/IntroAudio.h"

#include "lyrics/FksIntro.h"
#include "lyrics/ModernLyrics.h"
#include "maker/KaraokeExport.h"
#include "maker/PlaybackLyrics.h"

#include <QCryptographicHash>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QTemporaryDir>
#include <QtEndian>

namespace maker {

namespace {

constexpr int kBytesPerFrame = 4;  // 16-bit stereo

// The PCM of a 16-bit 44.1 kHz stereo WAV (as AudioTarget::Wav44kStereo writes it).
bool pcmOf(const QByteArray& wav, QByteArray* pcm)
{
    if (wav.size() < 12 || !wav.startsWith("RIFF") || wav.mid(8, 4) != "WAVE")
        return false;
    qsizetype at = 12;
    bool format = false;
    while (at + 8 <= wav.size()) {
        const QByteArray id = wav.mid(at, 4);
        const quint32 size = qFromLittleEndian<quint32>(wav.constData() + at + 4);
        const qsizetype body = at + 8;
        if (id == "fmt ") {
            if (size < 16 || body + 16 > wav.size())
                return false;
            const quint16 kind = qFromLittleEndian<quint16>(wav.constData() + body);
            const quint16 channels = qFromLittleEndian<quint16>(wav.constData() + body + 2);
            const quint32 rate = qFromLittleEndian<quint32>(wav.constData() + body + 4);
            const quint16 bits = qFromLittleEndian<quint16>(wav.constData() + body + 14);
            format = kind == 1 && channels == 2 && rate == quint32(lyrics::kFksIntroSampleRate) && bits == 16;
        } else if (id == "data") {
            if (!format)
                return false;
            // A streaming writer may leave the size open: the rest of the file.
            const qsizetype available = wav.size() - body;
            const qsizetype length = size == 0 || qsizetype(size) > available ? available : qsizetype(size);
            *pcm = wav.mid(body, length - length % kBytesPerFrame);
            return true;
        }
        at = body + qsizetype(size) + (size & 1);
    }
    return false;
}

QByteArray wavOf(const QByteArray& pcm)
{
    QByteArray header("RIFF");
    const auto le32 = [&header](quint32 v) {
        char b[4];
        qToLittleEndian(v, b);
        header.append(b, 4);
    };
    const auto le16 = [&header](quint16 v) {
        char b[2];
        qToLittleEndian(v, b);
        header.append(b, 2);
    };
    le32(quint32(36 + pcm.size()));
    header.append("WAVEfmt ");
    le32(16);
    le16(1);
    le16(2);
    le32(quint32(lyrics::kFksIntroSampleRate));
    le32(quint32(lyrics::kFksIntroSampleRate * kBytesPerFrame));
    le16(kBytesPerFrame);
    le16(16);
    header.append("data");
    le32(quint32(pcm.size()));
    return header + pcm;
}

} // namespace

QByteArray musicSha256(const QString& mp3Path)
{
    QFile file(mp3Path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    const QByteArray audio = mp3Audio(file.readAll());
    return audio.isEmpty() ? QByteArray() : QCryptographicHash::hash(audio, QCryptographicHash::Sha256);
}

bool makeIntroMp3(const QString& musicMp3, const QString& output, QString* error, const ConvertControl& control,
                  qint64 introMs)
{
    const auto fail = [error](const QString& why) {
        if (error)
            *error = why;
        return false;
    };
    if (introMs <= 0 || introMs > lyrics::kMaxIntroMs || introMs % 10 != 0)
        return fail(QStringLiteral("the opening's length cannot be used"));
    // Working files beside the output (the same disk), gone afterwards.
    QTemporaryDir work(QDir(QFileInfo(output).absolutePath()).filePath(QStringLiteral(".fks-intro-XXXXXX")));
    if (!work.isValid())
        return fail(QStringLiteral("there is no room to add the opening"));
    const QString decoded = work.filePath(QStringLiteral("music.wav"));
    ConvertControl half = control;
    if (control.progress)
        half.progress = [&control](double f) { control.progress(f * 0.4); };
    if (!convertAudio(musicMp3, decoded, AudioTarget::Wav44kStereo, error, half))
        return false;
    QByteArray pcm;
    {
        QFile file(decoded);
        if (!file.open(QIODevice::ReadOnly) || !pcmOf(file.readAll(), &pcm))
            return fail(QStringLiteral("the music could not be read back"));
    }
    QFile::remove(decoded);
    const qsizetype delay = qsizetype(kMp3DecodedDelaySamples) * kBytesPerFrame;
    if (pcm.size() <= delay)
        return fail(QStringLiteral("the music is too short"));
    // The music from its own first sample, after exactly the opening's silence.
    QByteArray withIntro(qsizetype(lyrics::fksIntroSamplesFor(introMs)) * kBytesPerFrame, '\0');
    withIntro.append(pcm.constData() + delay, pcm.size() - delay);
    pcm.clear();
    const QString joined = work.filePath(QStringLiteral("with-opening.wav"));
    {
        QSaveFile file(joined);
        const QByteArray bytes = wavOf(withIntro);
        withIntro.clear();
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
            return fail(QStringLiteral("there is no room to add the opening"));
    }
    ConvertControl rest = control;
    if (control.progress)
        rest.progress = [&control](double f) { control.progress(0.4 + f * 0.6); };
    return convertAudio(joined, output, AudioTarget::Mp3Best, error, rest);
}

} // namespace maker
