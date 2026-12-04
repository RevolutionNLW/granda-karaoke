#include "maker/BeatTracker.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QLoggingCategory>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>
#include <numeric>

namespace maker {

namespace {

Q_LOGGING_CATEGORY(lcBeats, "fks.maker.beats", QtInfoMsg)

namespace {
constexpr qint64 kMaxAnalysisBytes = 16 * 1024 * 1024;
}

constexpr int kFramesPerSecond = 100;  // onset envelope: one value every 10 ms
constexpr int kBands = 24;
constexpr double kPreferredBpm = 120;
constexpr double kTightness = 100;     // how strongly beats keep to the tempo
// Where the detector puts an onset relative to the analysis window's
// centre: measured on click tracks (tests/tst_musicaltiming.cpp: mean
// error under 2 ms), so no correction is needed.
constexpr double kDetectorLeadMs = 0;

// ---- WAV --------------------------------------------------------------------

quint16 u16(const char* p) { return qFromLittleEndian<quint16>(reinterpret_cast<const uchar*>(p)); }
quint32 u32(const char* p) { return qFromLittleEndian<quint32>(reinterpret_cast<const uchar*>(p)); }

// ---- FFT --------------------------------------------------------------------

void fft(std::vector<std::complex<float>>& a)
{
    const std::size_t n = a.size();
    for (std::size_t i = 1, j = 0; i < n; ++i) {
        std::size_t bit = n >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j)
            std::swap(a[i], a[j]);
    }
    for (std::size_t len = 2; len <= n; len <<= 1) {
        const double angle = -2 * std::numbers::pi / double(len);
        const std::complex<float> step(float(std::cos(angle)), float(std::sin(angle)));
        for (std::size_t i = 0; i < n; i += len) {
            std::complex<float> w(1, 0);
            for (std::size_t k = 0; k < len / 2; ++k) {
                const std::complex<float> u = a[i + k];
                const std::complex<float> v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= step;
            }
        }
    }
}

struct Envelope {
    std::vector<double> all;  // full-band onset strength per frame
    std::vector<double> low;  // below about 250 Hz (bass and kick drum)
    std::vector<double> loud; // how much louder (not just how suddenly): loud sounds weigh more
    double frameCentreMs = 0; // the time of frame 0's centre
};

Envelope onsetEnvelope(const AudioSamples& audio, const ShouldStop& stop)
{
    Envelope env;
    const int rate = audio.rate;
    std::size_t size = 256;
    while (double(size) < 0.046 * rate)
        size <<= 1;
    const std::size_t total = audio.mono.size();
    if (rate <= 0 || total < size * 4)
        return env;
    const std::size_t frames = (total - size) * kFramesPerSecond / std::size_t(rate) + 1;
    env.frameCentreMs = 1000.0 * double(size) / 2 / rate - kDetectorLeadMs;

    std::vector<float> window(size);
    for (std::size_t i = 0; i < size; ++i)
        window[i] = float(0.5 - 0.5 * std::cos(2 * std::numbers::pi * double(i) / double(size)));
    // Band of each FFT bin (log-spaced 40 Hz .. 8 kHz), -1 outside.
    const double top = std::min(8000.0, rate / 2.0);
    std::vector<int> band(size / 2 + 1, -1);
    int lowBands = 0;
    for (int b = 0; b < kBands; ++b) {
        const double from = 40 * std::pow(top / 40, double(b) / kBands);
        const double to = 40 * std::pow(top / 40, double(b + 1) / kBands);
        if (to <= 250)
            lowBands = b + 1;
        for (std::size_t k = 0; k < band.size(); ++k) {
            const double f = double(k) * rate / double(size);
            if (f >= from && f < to)
                band[k] = b;
        }
    }
    lowBands = std::max(lowBands, 2);

    std::vector<std::array<double, kBands>> level(frames);
    std::vector<std::complex<float>> buffer(size);
    double loudest = 0;
    for (std::size_t f = 0; f < frames; ++f) {
        if (stop && f % 1024 == 0 && stop())
            return {};
        const std::size_t start = std::size_t(std::llround(double(f) * rate / kFramesPerSecond));
        for (std::size_t i = 0; i < size; ++i)
            buffer[i] = {start + i < total ? audio.mono[start + i] * window[i] : 0.0f, 0.0f};
        fft(buffer);
        std::array<double, kBands> e{};
        for (std::size_t k = 1; k < band.size(); ++k) {
            if (band[k] >= 0)
                e[std::size_t(band[k])] += double(std::norm(buffer[k]));
        }
        for (const double v : e)
            loudest = std::max(loudest, v);
        level[f] = e;
    }
    if (loudest <= 0)
        return env;
    env.loud.assign(frames, 0);
    for (std::size_t f = 2; f < frames; ++f) {
        double rise = 0;
        for (int b = 0; b < kBands; ++b)
            rise += std::max(0.0, level[f][std::size_t(b)] - level[f - 2][std::size_t(b)]);
        env.loud[f] = std::sqrt(rise / loudest);
    }
    // Decibels, at most 80 below the loudest.
    const double floor = loudest * 1e-8;
    for (auto& e : level) {
        for (double& v : e)
            v = 10 * std::log10(std::max(v, floor));
    }
    env.all.assign(frames, 0);
    env.low.assign(frames, 0);
    for (std::size_t f = 2; f < frames; ++f) {
        double all = 0, low = 0;
        for (int b = 0; b < kBands; ++b) {
            const double rise = std::max(0.0, level[f][std::size_t(b)] - level[f - 2][std::size_t(b)]);
            all += rise;
            if (b < lowBands)
                low += rise;
        }
        env.all[f] = all / kBands;
        env.low[f] = low / lowBands;
    }
    // Only what stands out from its surroundings (a quarter second each side).
    const auto standOut = [](std::vector<double>& v) {
        const int half = kFramesPerSecond / 4;
        std::vector<double> sum(v.size() + 1, 0);
        for (std::size_t i = 0; i < v.size(); ++i)
            sum[i + 1] = sum[i] + v[i];
        std::vector<double> out(v.size());
        for (std::size_t i = 0; i < v.size(); ++i) {
            const std::size_t a = i >= std::size_t(half) ? i - half : 0;
            const std::size_t b = std::min(v.size(), i + half + 1);
            out[i] = std::max(0.0, v[i] - (sum[b] - sum[a]) / double(b - a));
        }
        v = out;
    };
    standOut(env.all);
    standOut(env.low);
    standOut(env.loud);
    return env;
}

double meanOf(const std::vector<double>& v)
{
    return v.empty() ? 0 : std::accumulate(v.begin(), v.end(), 0.0) / double(v.size());
}

double stdOf(const std::vector<double>& v)
{
    const double m = meanOf(v);
    double s = 0;
    for (const double x : v)
        s += (x - m) * (x - m);
    return v.empty() ? 0 : std::sqrt(s / double(v.size()));
}

// Autocorrelation of the envelope in 8-second windows (so a drifting tempo
// stays sharp), averaged over the song, each window normalised: 1 at lag 0.
// Index = lag in frames.
std::vector<double> tempogram(const std::vector<double>& onset, int maxLag, const ShouldStop& stop)
{
    const std::size_t window = std::size_t(8 * kFramesPerSecond);
    const std::size_t hop = std::size_t(2 * kFramesPerSecond);
    std::vector<double> sum(std::size_t(maxLag) + 2, 0);
    int windows = 0;
    const std::size_t n = onset.size();
    for (std::size_t from = 0; from == 0 || from + window <= n; from += hop) {
        const std::size_t len = std::min(window, n - from);
        if (len <= std::size_t(maxLag) + 2 || (stop && stop()))
            break;
        double mean = 0;
        for (std::size_t i = 0; i < len; ++i)
            mean += onset[from + i];
        mean /= double(len);
        std::vector<double> c(len);
        for (std::size_t i = 0; i < len; ++i)
            c[i] = onset[from + i] - mean;
        double zero = 0;
        for (const double v : c)
            zero += v * v;
        zero /= double(len);
        if (zero <= 1e-9)
            continue;  // silence
        for (int lag = 0; lag <= maxLag + 1; ++lag) {
            double s = 0;
            for (std::size_t i = 0; i + std::size_t(lag) < len; ++i)
                s += c[i] * c[i + std::size_t(lag)];
            sum[std::size_t(lag)] += s / double(len - std::size_t(lag)) / zero;
        }
        ++windows;
        if (len < window)
            break;
    }
    if (windows > 0) {
        for (double& v : sum)
            v /= windows;
    }
    return sum;
}

// The peak of the tempogram near `lag` (fractional, by a parabola).
double refinedLag(const std::vector<double>& t, double lag)
{
    const int i = std::clamp(int(std::lround(lag)), 1, int(t.size()) - 2);
    int best = i;
    for (int k = std::max(1, i - 2); k <= std::min(int(t.size()) - 2, i + 2); ++k)
        if (t[std::size_t(k)] > t[std::size_t(best)])
            best = k;
    const double a = t[std::size_t(best) - 1], b = t[std::size_t(best)], c = t[std::size_t(best) + 1];
    const double denom = a - 2 * b + c;
    return best + (std::abs(denom) > 1e-12 ? std::clamp(0.5 * (a - c) / denom, -0.5, 0.5) : 0.0);
}

double tempoPrior(double lagFrames)
{
    const double octaves = std::log2(60.0 * kFramesPerSecond / lagFrames / kPreferredBpm);
    return std::exp(-0.5 * octaves * octaves);
}

// The best path of beats through the envelope at about `period` frames apart.
std::vector<int> trackBeats(const std::vector<double>& onset, double period, const ShouldStop& stop)
{
    const std::size_t n = onset.size();
    // Smoothed a little (librosa's local score).
    std::vector<double> local(n, 0);
    const int reach = int(std::ceil(period / 8));
    const double sigma = std::max(0.5, period / 32);
    for (std::size_t t = 0; t < n; ++t) {
        double s = 0;
        for (int k = -reach; k <= reach; ++k) {
            const long long i = static_cast<long long>(t) + k;
            if (i >= 0 && i < static_cast<long long>(n))
                s += onset[std::size_t(i)] * std::exp(-0.5 * (k / sigma) * (k / sigma));
        }
        local[t] = s;
    }
    std::vector<double> score(n, 0);
    std::vector<int> back(n, -1);
    const int nearest = std::max(1, int(std::round(period / 2)));
    const int farthest = int(std::round(period * 2));
    // Nothing starts before the music does.
    const double threshold = 0.01 * *std::max_element(local.begin(), local.end());
    bool started = false;
    for (std::size_t t = 0; t < n; ++t) {
        if (stop && t % 4096 == 0 && stop())
            return {};
        started = started || local[t] > threshold;
        double best = -1e300;
        int from = -1;
        for (int d = nearest; d <= farthest && d <= int(t); ++d) {
            const double ratio = std::log(d / period);
            const double s = score[t - std::size_t(d)] - kTightness * ratio * ratio;
            if (s > best) {
                best = s;
                from = int(t) - d;
            }
        }
        if (from >= 0 && started) {
            score[t] = local[t] + best;
            back[t] = from;
        } else {
            score[t] = local[t];
        }
    }
    // The last beat: the last peak of the score that is a real one.
    std::vector<double> peaks;
    for (std::size_t t = 1; t + 1 < n; ++t) {
        if (score[t] > score[t - 1] && score[t] >= score[t + 1])
            peaks.push_back(score[t]);
    }
    if (peaks.empty())
        return {};
    std::nth_element(peaks.begin(), peaks.begin() + long(peaks.size() / 2), peaks.end());
    const double half = 0.5 * peaks[peaks.size() / 2];
    int last = -1;
    for (std::size_t t = n - 2; t >= 1 && last < 0; --t) {
        if (score[t] > score[t - 1] && score[t] >= score[t + 1] && score[t] > half)
            last = int(t);
    }
    std::vector<int> beats;
    for (int t = last; t >= 0; t = back[std::size_t(t)])
        beats.push_back(t);
    std::reverse(beats.begin(), beats.end());
    // No beats in the quiet before the music starts or after it stops.
    std::vector<double> atBeats;
    for (const int b : beats)
        atBeats.push_back(local[std::size_t(b)]);
    double rms = 0;
    for (const double v : atBeats)
        rms += v * v;
    rms = atBeats.empty() ? 0 : std::sqrt(rms / double(atBeats.size()));
    std::size_t first = 0, end = beats.size();
    while (first < end && local[std::size_t(beats[first])] < 0.25 * rms)
        ++first;
    while (end > first && local[std::size_t(beats[end - 1])] < 0.25 * rms)
        --end;
    // Nor the odd ones at the very ends, where the path bends to reach the
    // last sound (the grid carries on at the song's tempo there anyway).
    const auto irregular = [&](std::size_t a, std::size_t b) {
        const double d = beats[b] - beats[a];
        return d < 0.8 * period || d > 1.25 * period;
    };
    while (end - first >= 4 && irregular(end - 2, end - 1))
        --end;
    while (end - first >= 4 && irregular(first, first + 1))
        ++first;
    return std::vector<int>(beats.begin() + long(first), beats.begin() + long(end));
}

// The strongest value within `reach` frames of `at`.
double peakNear(const std::vector<double>& v, double at, int reach)
{
    double best = 0;
    const long long centre = std::llround(at);
    for (long long i = centre - reach; i <= centre + reach; ++i) {
        if (i >= 0 && i < static_cast<long long>(v.size()))
            best = std::max(best, v[std::size_t(i)]);
    }
    return best;
}

// Time signature from accents: which grouping of beats (2, 3 or 4) has one
// clearly stronger beat, and which beat that is.
void guessMeter(const Envelope& env, const std::vector<int>& beats, BeatAnalysis* out)
{
    out->meter = Meter{4, 4};
    out->downbeatIndex = 0;
    out->meterConfidence = 0;
    if (beats.size() < 16)
        return;
    std::vector<double> accent;
    for (const int b : beats)
        accent.push_back(peakNear(env.low, b, 3) + 0.5 * peakNear(env.all, b, 3));
    const double spread = stdOf(accent) + 1e-9;
    const auto contrast = [&](int group, int* phase) {
        double best = -1e300;
        for (int p = 0; p < group; ++p) {
            double on = 0, off = 0;
            int nOn = 0, nOff = 0;
            for (std::size_t i = 0; i < accent.size(); ++i) {
                if (int(i % std::size_t(group)) == p) {
                    on += accent[i];
                    ++nOn;
                } else {
                    off += accent[i];
                    ++nOff;
                }
            }
            const double c = (on / std::max(1, nOn) - off / std::max(1, nOff)) / spread;
            if (c > best) {
                best = c;
                *phase = p;
            }
        }
        return best;
    };
    int phase2 = 0, phase3 = 0, phase4 = 0;
    const double c2 = contrast(2, &phase2);
    const double c3 = contrast(3, &phase3);
    const double c4 = contrast(4, &phase4);
    // Four (or two, which is counted in fours) against three.
    const double duple = std::max(c2, c4);
    const bool triple = c3 > duple;
    const double best = triple ? c3 : duple;
    const double other = triple ? duple : c3;
    out->meterConfidence = best > 0.3 ? std::clamp((best - std::max(0.0, other)) / best, 0.0, 1.0) : 0.0;
    int pulses = 4;
    if (out->meterConfidence >= 0.25 && triple) {
        pulses = 3;
        out->downbeatIndex = phase3;
    } else {
        out->downbeatIndex = c4 >= 0.8 * c2 ? phase4 : phase2;
    }
    // Compound time: each beat heard in three (triplet) rather than in two.
    double thirds = 0, halves = 0, onBeats = 0;
    for (std::size_t i = 0; i + 1 < beats.size(); ++i) {
        const double a = beats[i], len = beats[i + 1] - beats[i];
        thirds += (peakNear(env.all, a + len / 3, 1) + peakNear(env.all, a + 2 * len / 3, 1)) / 2;
        halves += peakNear(env.all, a + len / 2, 1);
        onBeats += peakNear(env.all, a, 1);
    }
    const bool compound = thirds > 1.4 * halves && thirds > 0.25 * onBeats;
    if (compound)
        out->meter = Meter{pulses * 3, 8};
    else
        out->meter = Meter{pulses, 4};
}

} // namespace

bool readWavMono(const QString& path, int targetRate, AudioSamples* out, QString* error, qint64 maxMs,
                 const ShouldStop& stop)
{
    const auto fail = [error](const QString& why) {
        if (error)
            *error = why;
        return false;
    };
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return fail(QStringLiteral("cannot be opened"));
    const QByteArray head = file.read(12);
    if (head.size() != 12 || !head.startsWith("RIFF") || head.mid(8, 4) != "WAVE")
        return fail(QStringLiteral("not a WAV file"));
    int format = 0, channels = 0, rate = 0, bits = 0;
    qint64 dataSize = -1;
    while (!file.atEnd()) {
        const QByteArray chunk = file.read(8);
        if (chunk.size() != 8)
            break;
        const quint32 size = u32(chunk.constData() + 4);
        if (chunk.startsWith("fmt ")) {
            // 16, 18 or 40 bytes; anything else is not a WAV this reads (the
            // size is checked before anything is read: it may be damaged).
            if (size < 16 || size > 1024 || qint64(size) > file.size() - file.pos())
                return fail(QStringLiteral("damaged WAV header"));
            const QByteArray fmt = file.read(qint64(size));
            if (fmt.size() != qint64(size) || ((size & 1) && !file.seek(file.pos() + 1)))
                return fail(QStringLiteral("damaged WAV header"));
            format = u16(fmt.constData());
            channels = u16(fmt.constData() + 2);
            rate = int(u32(fmt.constData() + 4));
            bits = u16(fmt.constData() + 14);
            if (format == 0xFFFE && fmt.size() >= 26)
                format = u16(fmt.constData() + 24);
        } else if (chunk.startsWith("data")) {
            dataSize = size;
            break;
        } else if (!file.seek(file.pos() + qint64(size) + (size & 1))) {
            break;
        }
    }
    const bool pcm = format == 1 && (bits == 16 || bits == 24);
    const bool floats = format == 3 && bits == 32;
    if (dataSize < 0 || channels < 1 || channels > 16 || rate < 4000 || rate > 384000 || !(pcm || floats))
        return fail(QStringLiteral("unsupported WAV format"));
    const int bytes = bits / 8;
    const qint64 frameBytes = qint64(bytes) * channels;
    qint64 frames = std::min(dataSize, file.size() - file.pos()) / frameBytes;
    const qint64 most = qint64(rate) * std::max<qint64>(0, maxMs) / 1000;
    out->truncated = frames > most;
    frames = std::min(frames, most);
    const int step = std::max(1, rate / std::max(1, targetRate));
    out->rate = rate / step;
    out->mono.clear();
    out->mono.reserve(std::size_t(frames / step + 1));
    double sum = 0;
    int counted = 0;
    const qint64 blockFrames = 65536;
    while (frames > 0) {
        if (stop && stop())
            return fail(QStringLiteral("cancelled"));
        const qint64 want = std::min(frames, blockFrames);
        const QByteArray block = file.read(want * frameBytes);
        const qint64 got = block.size() / frameBytes;
        if (got <= 0)
            break;
        const char* p = block.constData();
        for (qint64 f = 0; f < got; ++f) {
            double v = 0;
            for (int c = 0; c < channels; ++c, p += bytes) {
                if (floats) {
                    float x;
                    const quint32 raw = u32(p);
                    std::memcpy(&x, &raw, 4);
                    v += std::isfinite(x) ? x : 0.0f;
                } else if (bits == 16) {
                    v += qint16(u16(p)) / 32768.0;
                } else {
                    const qint32 x = qint32(quint32(uchar(p[0])) << 8 | quint32(uchar(p[1])) << 16
                                            | quint32(uchar(p[2])) << 24) >> 8;
                    v += x / 8388608.0;
                }
            }
            sum += v / channels;
            if (++counted == step) {
                out->mono.push_back(float(sum / step));
                sum = 0;
                counted = 0;
            }
        }
        frames -= got;
    }
    return true;
}

BeatAnalysis analyseBeats(const AudioSamples& audio, const ShouldStop& stop)
{
    BeatAnalysis out;
    const Envelope env = onsetEnvelope(audio, stop);
    if (env.all.size() < std::size_t(kFramesPerSecond) * 4)
        return out;
    const double spread = stdOf(env.all);
    if (spread <= 1e-9)
        return out;
    std::vector<double> onset = env.all;
    for (double& v : onset)
        v /= spread;
    std::vector<double> loud = env.loud;
    const double loudSpread = std::max(1e-12, stdOf(loud));
    for (double& v : loud)
        v /= loudSpread;
    // Candidate beat lengths: the best of the tempogram (with a gentle
    // preference for about 120 a minute), and its double, half, and the
    // 3:2 relations (a beat heard in threes). The one whose beats land on
    // the strongest sounds (with that same preference) is the beat.
    const int minLag = int(std::floor(kFramesPerSecond * 60.0 / 240));
    const int maxLag = int(std::ceil(kFramesPerSecond * 60.0 / 40));
    if (onset.size() <= std::size_t(maxLag) * 4)
        return out;
    const std::vector<double> gram = tempogram(onset, maxLag, stop);
    if (stop && stop())
        return out;
    int bestLag = minLag;
    for (int lag = minLag; lag <= maxLag; ++lag) {
        if (std::max(0.0, gram[std::size_t(lag)]) * tempoPrior(lag)
            > std::max(0.0, gram[std::size_t(bestLag)]) * tempoPrior(bestLag))
            bestLag = lag;
    }
    const double clarity = std::max(0.0, gram[std::size_t(bestLag)]);
    const double found = refinedLag(gram, bestLag);
    double period = 0;
    std::vector<int> beats;
    double bestScore = -1;
    const double minPeriod = kFramesPerSecond * 60.0 / 200, maxPeriod = kFramesPerSecond * 60.0 / 40;
    for (const double factor : {1.0, 2.0, 0.5, 1.5, 2.0 / 3.0}) {
        const double candidate = factor == 1.0 ? found : refinedLag(gram, found * factor);
        if (candidate < minPeriod || candidate > maxPeriod)
            continue;
        if (stop && stop())
            return {};
        const std::vector<int> path = trackBeats(onset, candidate, stop);
        if (path.size() < 8)
            continue;
        double strength = 0;
        for (const int b : path)
            strength += 0.5 * (peakNear(onset, b, 1) + peakNear(loud, b, 1));
        strength /= double(path.size());
        const double score = strength * std::sqrt(tempoPrior(candidate))
                             * std::max(0.05, gram[std::size_t(std::lround(candidate))]);
        qCDebug(lcBeats) << "candidate bpm" << 6000.0 / candidate << "strength" << strength << "prior"
                         << tempoPrior(candidate) << "gram" << gram[std::size_t(std::lround(candidate))] << "score" << score;
        if (score > bestScore) {
            bestScore = score;
            period = candidate;
            beats = path;
        }
    }
    if (beats.size() < 8)
        return out;
    for (const int b : beats)
        out.beatsMs.append(std::llround(env.frameCentreMs + 1000.0 * b / kFramesPerSecond));
    out.bpm = 60.0 * kFramesPerSecond / period;
    // How much stronger the sound is on the beats than elsewhere.
    double on = 0;
    for (const int b : beats)
        on += peakNear(onset, b, 1);
    on /= double(beats.size());
    const double ratio = on / std::max(1e-9, meanOf(onset));
    out.confidence = std::clamp(std::min((ratio - 1.0) / 1.5, clarity / 0.25), 0.0, 1.0);
    qCDebug(lcBeats) << "tempogram clarity" << clarity << "on-beat ratio" << ratio << "period" << period;
    guessMeter(env, beats, &out);
    return out;
}

TimingMap timingFromBeats(const BeatAnalysis& analysis)
{
    TimingMap map;
    map.meter = analysis.meter;
    map.confidence = analysis.confidence;
    map.meterConfidence = analysis.meterConfidence;
    const QList<qint64>& t = analysis.beatsMs;
    const int n = int(t.size());
    if (n < 8)
        return map;
    map.downbeat = analysis.downbeatIndex;
    // A steady fit over the whole song.
    double sx = 0, sy = 0, sxx = 0, sxy = 0;
    for (int i = 0; i < n; ++i) {
        sx += i;
        sy += double(t[i]);
        sxx += double(i) * i;
        sxy += double(i) * double(t[i]);
    }
    const double b = (n * sxy - sx * sy) / (n * sxx - sx * sx);
    const double a = (sy - b * sx) / n;
    double worst = 0, squares = 0;
    for (int i = 0; i < n; ++i) {
        const double r = double(t[i]) - (a + b * i);
        worst = std::max(worst, std::abs(r));
        squares += r * r;
    }
    if (worst <= 40 && std::sqrt(squares / n) <= 15) {
        map.anchors = {BeatAnchor{0, std::llround(a), false}, BeatAnchor{n - 1, std::llround(a + b * (n - 1)), false}};
    } else {
        // Each beat from a straight line through its neighbours (four each side).
        for (int i = 0; i < n; ++i) {
            const int from = std::max(0, i - 4), to = std::min(n - 1, i + 4);
            double lx = 0, ly = 0, lxx = 0, lxy = 0;
            const int m = to - from + 1;
            for (int j = from; j <= to; ++j) {
                lx += j;
                ly += double(t[j]);
                lxx += double(j) * j;
                lxy += double(j) * double(t[j]);
            }
            const double lb = (m * lxy - lx * ly) / (m * lxx - lx * lx);
            const double la = (ly - lb * lx) / m;
            qint64 ms = std::llround(la + lb * i);
            if (!map.anchors.isEmpty())
                ms = std::max(ms, map.anchors.last().ms + 1);
            map.anchors.append(BeatAnchor{i, ms, false});
        }
    }
    // No beat before the song starts (a beat grid starting at 0 ms or later).
    if (map.anchors.first().ms < 0) {
        const BeatAnchor first = map.anchors.first();
        const BeatAnchor next = map.anchors[1];
        const double perBeat = double(next.ms - first.ms) / double(next.beat - first.beat);
        const int skip = int(std::ceil(-double(first.ms) / perBeat));
        if (skip < next.beat - first.beat)
            map.anchors.first() = BeatAnchor{first.beat + skip, first.ms + std::llround(skip * perBeat), false};
        else
            map.anchors.removeFirst();
    }
    if (!map.hasGrid())
        map.anchors.clear();
    return map;
}

QList<TimeSpan> voiceActivity(const AudioSamples& vocals)
{
    QList<TimeSpan> spans;
    const int rate = vocals.rate;
    if (rate <= 0)
        return spans;
    const std::size_t frame = std::size_t(rate / 20);  // 50 ms
    std::vector<double> db;
    for (std::size_t i = 0; i + frame <= vocals.mono.size(); i += frame) {
        double s = 0;
        for (std::size_t k = i; k < i + frame; ++k)
            s += double(vocals.mono[k]) * vocals.mono[k];
        db.push_back(10 * std::log10(s / double(frame) + 1e-12));
    }
    if (db.empty())
        return spans;
    std::vector<double> sorted = db;
    std::sort(sorted.begin(), sorted.end());
    const double loud = sorted[sorted.size() * 95 / 100];
    const double threshold = std::max(loud - 30, -60.0);
    qint64 start = -1;
    for (std::size_t i = 0; i <= db.size(); ++i) {
        const bool voiced = i < db.size() && db[i] > threshold;
        const qint64 ms = qint64(i) * 50;
        if (voiced && start < 0) {
            start = ms;
        } else if (!voiced && start >= 0) {
            if (!spans.isEmpty() && start - spans.last().second < 400)
                spans.last().second = ms;
            else
                spans.append({start, ms});
            start = -1;
        }
    }
    spans.removeIf([](const TimeSpan& s) { return s.second - s.first < 200; });
    return spans;
}

QByteArray analysisToJson(const BeatAnalysis& analysis, const QList<TimeSpan>& voice)
{
    QJsonArray beats;
    for (const qint64 b : analysis.beatsMs)
        beats.append(b);
    QJsonArray spans;
    for (const TimeSpan& s : voice)
        spans.append(QJsonArray{s.first, s.second});
    return QJsonDocument(QJsonObject{{QStringLiteral("beatsMs"), beats},
                                     {QStringLiteral("bpm"), analysis.bpm},
                                     {QStringLiteral("meter"), analysis.meter.text()},
                                     {QStringLiteral("downbeatIndex"), analysis.downbeatIndex},
                                     {QStringLiteral("confidence"), analysis.confidence},
                                     {QStringLiteral("meterConfidence"), analysis.meterConfidence},
                                     {QStringLiteral("voice"), spans}})
        .toJson(QJsonDocument::Compact);
}

bool analysisFromJson(const QByteArray& json, BeatAnalysis* analysis, QList<TimeSpan>* voice)
{
    const QJsonDocument doc = QJsonDocument::fromJson(json);
    if (!doc.isObject())
        return false;
    const QJsonObject o = doc.object();
    BeatAnalysis a;
    qint64 previous = -1;
    for (const QJsonValue v : o.value(QStringLiteral("beatsMs")).toArray()) {
        const qint64 t = v.toInteger(-1);
        if (t <= previous)
            return false;
        a.beatsMs.append(t);
        previous = t;
    }
    a.bpm = o.value(QStringLiteral("bpm")).toDouble();
    a.meter = Meter::fromText(o.value(QStringLiteral("meter")).toString()).value_or(Meter{});
    a.downbeatIndex = std::max(0, o.value(QStringLiteral("downbeatIndex")).toInt());
    a.confidence = std::clamp(o.value(QStringLiteral("confidence")).toDouble(), 0.0, 1.0);
    a.meterConfidence = std::clamp(o.value(QStringLiteral("meterConfidence")).toDouble(), 0.0, 1.0);
    QList<TimeSpan> spans;
    for (const QJsonValue v : o.value(QStringLiteral("voice")).toArray()) {
        const QJsonArray s = v.toArray();
        if (s.size() == 2 && s[0].toInteger(-1) >= 0 && s[1].toInteger(-1) > s[0].toInteger(-1))
            spans.append({s[0].toInteger(), s[1].toInteger()});
    }
    *analysis = a;
    if (voice)
        *voice = spans;
    return true;
}

bool readAnalysisFile(const QString& path, TimingMap* timing, QList<TimeSpan>* voice)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const QByteArray json = file.read(kMaxAnalysisBytes + 1);
    BeatAnalysis analysis;
    QList<TimeSpan> spans;
    if (json.size() > kMaxAnalysisBytes || !analysisFromJson(json, &analysis, &spans))
        return false;
    *timing = timingFromBeats(analysis);
    *voice = spans;
    return true;
}

bool analyseSongFiles(const QString& instrumentalWav, const QString& vocalsWav, const QString& outputJson,
                      QString* error, const ShouldStop& stop)
{
    const auto stopped = [&] {
        if (!stop || !stop())
            return false;
        if (error)
            *error = QStringLiteral("cancelled");
        return true;
    };
    BeatAnalysis analysis;
    QList<TimeSpan> voice;
    if (!instrumentalWav.isEmpty()) {
        AudioSamples audio;
        if (!readWavMono(instrumentalWav, 11025, &audio, error, kMaxAnalysedMs, stop))
            return false;
        if (audio.truncated)
            qCInfo(lcBeats) << "longer than" << kMaxAnalysedMs / 60000 << "minutes: the beat is left to be tapped";
        else
            analysis = analyseBeats(audio, stop);
    }
    if (stopped())
        return false;
    if (!vocalsWav.isEmpty()) {
        AudioSamples vocals;
        if (!readWavMono(vocalsWav, 11025, &vocals, error, kMaxAnalysedMs, stop))
            return false;
        voice = voiceActivity(vocals);
    }
    if (stopped())
        return false;
    QSaveFile file(outputJson);
    const QByteArray json = analysisToJson(analysis, voice);
    if (!file.open(QIODevice::WriteOnly) || file.write(json) != json.size() || !file.commit()) {
        if (error)
            *error = QStringLiteral("the analysis could not be written");
        return false;
    }
    return true;
}

} // namespace maker
