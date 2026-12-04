#include "maker/Waveform.h"

#include "maker/AudioConvert.h"
#include "maker/BeatTracker.h"

#include <QTemporaryDir>

#include <algorithm>
#include <cmath>

namespace maker {

float Waveform::peakBetween(qint64 fromMs, qint64 toMs) const
{
    if (peaks.empty() || toMs < 0)
        return 0;
    const qint64 a = std::clamp<qint64>(fromMs / kBucketMs, 0, qint64(peaks.size()) - 1);
    const qint64 b = std::clamp<qint64>(toMs / kBucketMs, a, qint64(peaks.size()) - 1);
    float best = 0;
    for (qint64 i = a; i <= b; ++i)
        best = std::max(best, peaks[std::size_t(i)]);
    return best;
}

Waveform waveformOf(const AudioSamples& audio, qint64 offsetMs)
{
    Waveform w;
    if (audio.rate <= 0)
        return w;
    const std::size_t bucket = std::max<std::size_t>(1, std::size_t(audio.rate) * Waveform::kBucketMs / 1000);
    const std::size_t skip = std::size_t(std::max<qint64>(0, offsetMs) * audio.rate / 1000);
    for (std::size_t i = skip; i < audio.mono.size(); i += bucket) {
        float peak = 0;
        for (std::size_t k = i; k < std::min(audio.mono.size(), i + bucket); ++k)
            peak = std::max(peak, std::abs(audio.mono[k]));
        w.peaks.push_back(std::min(1.0f, peak));
    }
    return w;
}

bool loadWaveform(const QString& path, qint64 offsetMs, Waveform* out, QString* error,
                  const std::function<bool()>& stop)
{
    QTemporaryDir temp;
    if (!temp.isValid()) {
        if (error)
            *error = QStringLiteral("no room for a temporary file");
        return false;
    }
    const QString wav = temp.filePath(QStringLiteral("outline.wav"));
    ConvertControl control;
    control.stop = stop;
    if (!convertAudio(path, wav, AudioTarget::Wav16kMono, error, control))
        return false;
    AudioSamples audio;
    if (!readWavMono(wav, 4000, &audio, error, kMaxWavReadMs, stop))
        return false;
    *out = waveformOf(audio, offsetMs);
    return true;
}

} // namespace maker
