// Musical timing of made songs: the beat found in synthetic music (click
// tracks with known beats), the beat grid and what can be set by hand, and
// the count-ins and instrumental sections made from it.
#include "maker/BeatTracker.h"
#include "maker/KaraokeProject.h"
#include "maker/MusicalTiming.h"
#include "maker/PlaybackLyrics.h"

#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>

#include <cmath>
#include <functional>
#include <numbers>
#include <random>

using namespace maker;

namespace {

constexpr int kRate = 11025;

// Synthetic music: a bass drum on the first beat of each bar, a snare-like
// burst on the others, a quiet hi-hat between beats (in twos, or in threes
// for compound time), a held chord underneath and a little noise. Returns
// the true beat times.
struct Synth {
    double seconds = 30;
    qint64 firstBeatMs = 500;
    std::function<double(int)> beatLengthMs = [](int) { return 500.0; };
    int beatsPerBar = 4;
    int subdivision = 2;
    double hatLevel = 0.15;
};

AudioSamples synthesize(const Synth& s, QList<qint64>* beats)
{
    AudioSamples a;
    a.rate = kRate;
    a.mono.assign(std::size_t(s.seconds * kRate), 0.0f);
    std::mt19937 random(7);
    std::normal_distribution<float> noise(0.0f, 1.0f);
    const auto add = [&](double atMs, double frequency, double level, double decayMs, bool noisy) {
        const std::size_t start = std::size_t(atMs * kRate / 1000);
        const std::size_t length = std::size_t(decayMs * 6 * kRate / 1000);
        for (std::size_t i = 0; i < length && start + i < a.mono.size(); ++i) {
            const double t = double(i) / kRate;
            const double env = std::exp(-t * 1000 / decayMs);
            const double tone = noisy ? noise(random) : std::sin(2 * std::numbers::pi * frequency * t);
            a.mono[start + i] += float(level * env * tone);
        }
    };
    double t = double(s.firstBeatMs);
    int beat = 0;
    while (t < s.seconds * 1000 - 200) {
        beats->append(std::llround(t));
        const double length = s.beatLengthMs(beat);
        if (beat % s.beatsPerBar == 0)
            add(t, 55, 0.9, 120, false);  // bass drum
        else
            add(t, 0, 0.35, 40, true);    // snare
        for (int k = 1; k < s.subdivision; ++k)
            add(t + length * k / s.subdivision, 0, s.hatLevel, 15, true);
        t += length;
        ++beat;
    }
    for (std::size_t i = 0; i < a.mono.size(); ++i) {
        const double time = double(i) / kRate;
        a.mono[i] += float(0.05 * (std::sin(2 * std::numbers::pi * 220 * time) + std::sin(2 * std::numbers::pi * 277 * time))
                           + 0.01 * noise(random));
    }
    return a;
}

// Each found beat's distance from the nearest true beat; and how many true
// beats (inside the found range) have a found beat within `within` ms.
struct Match {
    double worstMs = 0;
    double meanMs = 0;
    double found = 0;  // fraction
};

Match match(const QList<qint64>& found, const QList<qint64>& truth, qint64 within = 35)
{
    Match m;
    if (found.isEmpty())
        return m;
    double sum = 0;
    for (const qint64 f : found) {
        qint64 best = 1 << 30;
        for (const qint64 t : truth)
            best = std::min(best, std::llabs(f - t));
        m.worstMs = std::max(m.worstMs, double(best));
        sum += double(best);
    }
    m.meanMs = sum / double(found.size());
    int inside = 0, hit = 0;
    for (const qint64 t : truth) {
        if (t < found.first() - within || t > found.last() + within)
            continue;
        ++inside;
        hit += std::any_of(found.begin(), found.end(), [&](qint64 f) { return std::llabs(f - t) <= within; });
    }
    m.found = inside ? double(hit) / inside : 0;
    return m;
}

QString describe(const BeatAnalysis& a, const Match& m)
{
    return QStringLiteral("bpm %1 meter %2 (%3) conf %4 beats %5 worst %6 mean %7 found %8")
        .arg(a.bpm, 0, 'f', 2)
        .arg(a.meter.text())
        .arg(a.meterConfidence, 0, 'f', 2)
        .arg(a.confidence, 0, 'f', 2)
        .arg(a.beatsMs.size())
        .arg(m.worstMs)
        .arg(m.meanMs, 0, 'f', 1)
        .arg(m.found, 0, 'f', 2);
}

// A steady 4/4 grid at `bpm` with beat 0 (a downbeat) at `firstMs`.
TimingMap grid(double bpm, qint64 firstMs, qint64 durationMs = 120000, Meter meter = {4, 4})
{
    TimingMap m = steadyGrid(bpm, firstMs, durationMs, meter);
    m.tempoManual = false;
    return m;
}

LyricLine timedLine(qint64 start, qint64 end)
{
    LyricLine l;
    l.words.append(TimedWord{QStringLiteral("la"), start, end});
    l.startMs = start;
    l.endMs = end;
    return l;
}

SongLyrics lyricsWith(const QList<std::pair<qint64, qint64>>& lines, qint64 durationMs = 120000)
{
    SongLyrics s;
    s.durationMs = durationMs;
    for (const auto& [a, b] : lines)
        s.lines.append(timedLine(a, b));
    return s;
}

bool writeWav(const QString& path, const std::vector<float>& left, const std::vector<float>& right, int rate)
{
    QByteArray data;
    for (std::size_t i = 0; i < left.size(); ++i) {
        for (const float v : {left[i], right[i]}) {
            const qint16 x = qint16(std::clamp(v, -1.0f, 1.0f) * 32767);
            data.append(char(x & 0xFF));
            data.append(char((x >> 8) & 0xFF));
        }
    }
    QByteArray head("RIFF");
    const auto u32 = [](quint32 v) {
        QByteArray b(4, 0);
        qToLittleEndian(v, b.data());
        return b;
    };
    const auto u16 = [](quint16 v) {
        QByteArray b(2, 0);
        qToLittleEndian(v, b.data());
        return b;
    };
    head += u32(quint32(36 + data.size())) + "WAVE" + "fmt " + u32(16) + u16(1) + u16(2) + u32(quint32(rate))
            + u32(quint32(rate * 4)) + u16(4) + u16(16) + "LIST" + u32(4) + "INFO" + "data" + u32(quint32(data.size()));
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(head + data) == head.size() + data.size();
}

} // namespace

class TestMusicalTiming : public QObject {
    Q_OBJECT

private slots:
    // Finding the beat.
    void steadyBeatIsFound();
    void waltzIsInThree();
    void driftingTempoIsFollowed();
    void compoundTimeIsCountedInDottedBeats();
    void noBeatInSilenceOrNoise();
    void wavFilesAreRead();
    void voiceIsHeardWhereItSings();
    void analysisIsKept();
    void damagedWavHeadersAreRefusedCheaply();
    void analysisCanBeStopped();
    // The grid and what is set by hand.
    void metersAndTheirBeats();
    void gridMapsBeatsAndTimes();
    void tapTempo();
    void tapToAlign();
    void beatsSetByHand();
    void findingTheBeatAgainKeepsWhatWasSetByHand();
    void handSetBeatsWinOverAFoundTempoTheyContradict();
    void damagedGridSetByHandIsFoundAgain();
    void hostileTimingInAProjectIsLeftOut();
    // Count-ins and sections.
    void countInDotsAreOnTheBeat();
    void countInsWhereSingingComesIn();
    void countInsSetByHandAreKept();
    void countInDotsNeverShowOverSinging();
    void instrumentalSections();
};

void TestMusicalTiming::steadyBeatIsFound()
{
    QList<qint64> truth;
    const AudioSamples audio = synthesize(Synth{}, &truth);
    const BeatAnalysis a = analyseBeats(audio);
    const Match m = match(a.beatsMs, truth);
    qInfo().noquote() << describe(a, m);
    QVERIFY(std::abs(a.bpm - 120) < 1.2);
    QVERIFY(m.worstMs <= 15);
    QVERIFY(m.found >= 0.95);
    QVERIFY(a.confidence > 0.6);
    QCOMPARE(a.meter, (Meter{4, 4}));
    // The first beat of each bar is where the bass drum is.
    const qint64 down = a.beatsMs[a.downbeatIndex];
    const int trueIndex = int(std::llround((down - 500) / 500.0));
    QCOMPARE(trueIndex % 4, 0);
    // A steady song gets a steady grid, true to a few milliseconds all along.
    const TimingMap map = timingFromBeats(a);
    QCOMPARE(map.anchors.size(), 2);
    for (int k = 0; k < truth.size(); ++k) {
        const qint64 near = map.msAt(std::round(map.beatAt(truth[k])));
        QVERIFY2(std::llabs(near - truth[k]) <= 10, qPrintable(QString::number(truth[k])));
    }
    QVERIFY(map.isDownbeat(int(std::lround(map.beatAt(down)))));
}

void TestMusicalTiming::waltzIsInThree()
{
    Synth waltz;
    waltz.beatLengthMs = [](int) { return 60000.0 / 90; };
    waltz.beatsPerBar = 3;
    waltz.seconds = 40;
    QList<qint64> truth;
    const BeatAnalysis a = analyseBeats(synthesize(waltz, &truth));
    const Match m = match(a.beatsMs, truth);
    qInfo().noquote() << describe(a, m);
    QVERIFY(std::abs(a.bpm - 90) < 1.5);
    QVERIFY(m.worstMs <= 20);
    QCOMPARE(a.meter, (Meter{3, 4}));
    QVERIFY(a.meterConfidence >= 0.25);
    const int trueIndex = int(std::llround((a.beatsMs[a.downbeatIndex] - 500) / (60000.0 / 90)));
    QCOMPARE(trueIndex % 3, 0);
}

void TestMusicalTiming::driftingTempoIsFollowed()
{
    // 100 beats a minute speeding up to about 115 over 50 seconds.
    Synth drift;
    drift.seconds = 50;
    drift.beatLengthMs = [](int beat) { return 600.0 - 1.0 * beat; };
    QList<qint64> truth;
    const BeatAnalysis a = analyseBeats(synthesize(drift, &truth));
    const Match m = match(a.beatsMs, truth);
    qInfo().noquote() << describe(a, m);
    QVERIFY(m.worstMs <= 25);
    QVERIFY(m.found >= 0.9);
    // Not steady: an anchor a beat, each close to the music.
    const TimingMap map = timingFromBeats(a);
    QVERIFY(map.anchors.size() > 10);
    for (const qint64 t : truth) {
        if (t < a.beatsMs.first() || t > a.beatsMs.last())
            continue;
        QVERIFY2(std::llabs(map.msAt(std::round(map.beatAt(t))) - t) <= 20, qPrintable(QString::number(t)));
    }
    QVERIFY(map.bpmAt(truth[10]) < map.bpmAt(truth[truth.size() - 10]));
}

void TestMusicalTiming::compoundTimeIsCountedInDottedBeats()
{
    // 6/8: two dotted-quarter beats a bar (here 70 a minute), each heard in three.
    Synth sixEight;
    sixEight.seconds = 40;
    sixEight.beatLengthMs = [](int) { return 60000.0 / 70; };
    sixEight.beatsPerBar = 2;
    sixEight.subdivision = 3;
    sixEight.hatLevel = 0.25;
    QList<qint64> truth;
    const BeatAnalysis a = analyseBeats(synthesize(sixEight, &truth));
    const Match m = match(a.beatsMs, truth);
    qInfo().noquote() << describe(a, m);
    QVERIFY(std::abs(a.bpm - 70) < 1.5);
    QVERIFY(a.meter.compound());
    QCOMPARE(defaultCountInDots(a.meter), a.meter.pulsesPerBar() < 3 ? 4 : a.meter.pulsesPerBar());
}

void TestMusicalTiming::noBeatInSilenceOrNoise()
{
    AudioSamples silence;
    silence.rate = kRate;
    silence.mono.assign(std::size_t(kRate * 20), 0.0f);
    QVERIFY(analyseBeats(silence).beatsMs.isEmpty());
    QVERIFY(!timingFromBeats(analyseBeats(silence)).hasGrid());
    AudioSamples noise = silence;
    std::mt19937 random(3);
    std::normal_distribution<float> n(0.0f, 0.2f);
    for (float& v : noise.mono)
        v = n(random);
    const BeatAnalysis a = analyseBeats(noise);
    qInfo() << "noise confidence" << a.confidence << "beats" << a.beatsMs.size();
    QVERIFY(a.confidence < 0.5);
    AudioSamples tooShort;
    tooShort.rate = kRate;
    tooShort.mono.assign(100, 0.1f);
    QVERIFY(analyseBeats(tooShort).beatsMs.isEmpty());
}

void TestMusicalTiming::wavFilesAreRead()
{
    QTemporaryDir dir;
    const int rate = 44100;
    std::vector<float> left(static_cast<std::size_t>(rate)), right(static_cast<std::size_t>(rate));
    for (int i = 0; i < rate; ++i) {
        left[std::size_t(i)] = 0.5f;
        right[std::size_t(i)] = i < rate / 2 ? 0.5f : -0.5f;
    }
    const QString path = dir.filePath(QStringLiteral("a.wav"));
    QVERIFY(writeWav(path, left, right, rate));
    AudioSamples a;
    QString error;
    QVERIFY2(readWavMono(path, 11025, &a, &error), qPrintable(error));
    QCOMPARE(a.rate, 11025);
    QCOMPARE(int(a.mono.size()), 11025);
    QVERIFY(std::abs(a.mono[100] - 0.5f) < 0.001f);   // both channels at 0.5
    QVERIFY(std::abs(a.mono[10000]) < 0.001f);        // 0.5 and -0.5
    // Not WAV, or damaged: refused.
    QFile junk(dir.filePath(QStringLiteral("junk.wav")));
    QVERIFY(junk.open(QIODevice::WriteOnly));
    junk.write("RIFF\0\0\0\0WAVEjunk", 16);
    junk.close();
    QVERIFY(!readWavMono(junk.fileName(), 11025, &a, &error));
    QVERIFY(!readWavMono(dir.filePath(QStringLiteral("none.wav")), 11025, &a, &error));
}

void TestMusicalTiming::voiceIsHeardWhereItSings()
{
    AudioSamples vocal;
    vocal.rate = kRate;
    vocal.mono.assign(std::size_t(kRate * 20), 0.0f);
    std::mt19937 random(5);
    std::normal_distribution<float> hiss(0.0f, 0.0005f);
    for (float& v : vocal.mono)
        v = hiss(random);
    const QList<std::pair<double, double>> sung{{2.0, 4.5}, {4.7, 6.0}, {12.0, 15.0}};
    for (const auto& [a, b] : sung) {
        for (std::size_t i = std::size_t(a * kRate); i < std::size_t(b * kRate); ++i)
            vocal.mono[i] += float(0.3 * std::sin(2 * std::numbers::pi * 300 * double(i) / kRate));
    }
    const QList<TimeSpan> heard = voiceActivity(vocal);
    QCOMPARE(heard.size(), 2);  // the short breath at 4.5 s is not a gap
    QVERIFY(std::llabs(heard[0].first - 2000) <= 60 && std::llabs(heard[0].second - 6000) <= 60);
    QVERIFY(std::llabs(heard[1].first - 12000) <= 60 && std::llabs(heard[1].second - 15000) <= 60);
}

void TestMusicalTiming::analysisIsKept()
{
    BeatAnalysis a;
    a.beatsMs = {500, 1000, 1500};
    a.bpm = 120;
    a.meter = Meter{3, 4};
    a.downbeatIndex = 2;
    a.confidence = 0.7;
    a.meterConfidence = 0.4;
    BeatAnalysis back;
    QList<TimeSpan> voice;
    QVERIFY(analysisFromJson(analysisToJson(a, {{100, 900}}), &back, &voice));
    QCOMPARE(back.beatsMs, a.beatsMs);
    QCOMPARE(back.meter, a.meter);
    QCOMPARE(back.downbeatIndex, 2);
    QCOMPARE(voice.size(), 1);
    QVERIFY(!analysisFromJson("{\"beatsMs\":[5,3]}", &back, &voice));  // out of order
    QVERIFY(!analysisFromJson("nonsense", &back, &voice));
}

void TestMusicalTiming::metersAndTheirBeats()
{
    QCOMPARE(Meter::fromText(QStringLiteral("6/8"))->pulsesPerBar(), 2);
    QVERIFY(Meter::fromText(QStringLiteral("6/8"))->compound());
    QCOMPARE(Meter::fromText(QStringLiteral(" 12 / 8 "))->pulsesPerBar(), 4);
    QCOMPARE(Meter::fromText(QStringLiteral("3/4"))->pulsesPerBar(), 3);
    QVERIFY(!Meter::fromText(QStringLiteral("4/3")));
    QVERIFY(!Meter::fromText(QStringLiteral("0/4")));
    QVERIFY(!Meter::fromText(QStringLiteral("four")));
    QCOMPARE(defaultCountInDots({4, 4}), 4);
    QCOMPARE(defaultCountInDots({3, 4}), 3);
    QCOMPARE(defaultCountInDots({2, 4}), 4);
    QCOMPARE(defaultCountInDots({6, 8}), 4);
    QCOMPARE(defaultCountInDots({9, 8}), 3);
    QCOMPARE(defaultCountInDots({12, 8}), 4);
    QCOMPARE(defaultCountInDots({5, 4}), 5);
    QCOMPARE(defaultCountInDots({2, 2}), 4);
    for (const Meter& m : Meter::offered())
        QCOMPARE(Meter::fromText(m.text()).value(), m);
}

void TestMusicalTiming::gridMapsBeatsAndTimes()
{
    const TimingMap m = steadyGrid(120, 1250, 60000, {4, 4});
    QVERIFY(m.hasGrid());
    QVERIFY(m.tempoManual);
    QCOMPARE(m.msAt(0), qint64(250));  // the first beat in the song
    QVERIFY(m.isDownbeat(int(std::lround(m.beatAt(1250)))));
    QCOMPARE(m.msAt(2), qint64(1250));
    QCOMPARE(m.msAt(100), qint64(50250));
    QCOMPARE(m.beatAt(1500), 2.5);
    QCOMPARE(m.averageBpm(), 120.0);
    QVERIFY(m.msAt(200) > 60000);  // carried on past the last anchor
    // A drifting map: straight between anchors.
    TimingMap d;
    d.anchors = {{0, 1000, false}, {4, 3000, false}, {8, 4600, false}};
    QCOMPARE(d.msAt(2), qint64(2000));
    QCOMPARE(d.msAt(6), qint64(3800));
    QCOMPARE(d.bpmAt(2000), 120.0);
    QCOMPARE(d.bpmAt(4000), 150.0);
    QCOMPARE(d.msAt(-1), qint64(500));    // before: at the first tempo
    QCOMPARE(d.msAt(9), qint64(5000));    // after: at the last
}

void TestMusicalTiming::tapTempo()
{
    // Taps at 100 a minute, a little uneven, one missed.
    QList<qint64> taps;
    std::mt19937 random(11);
    std::uniform_int_distribution<int> wobble(-12, 12);
    for (int i = 0; i < 12; ++i) {
        if (i != 6)
            taps.append(5000 + i * 600 + wobble(random));
    }
    QString why;
    const auto tempo = tempoFromTaps(taps, &why);
    QVERIFY2(tempo, qPrintable(why));
    QVERIFY(std::abs(tempo->bpm - 100) < 1.0);
    QVERIFY(std::llabs(tempo->beatMs - (5000 + 11 * 600)) <= 12);
    QVERIFY(!tempoFromTaps({1000, 1600, 2200}, &why));           // too few
    QVERIFY(!tempoFromTaps({1000, 1600, 2200, 2500, 3600, 3700}, &why));  // uneven
    QVERIFY(!tempoFromTaps({1000, 1600, 2200, 2800, 6000}, &why));  // a pause
    QVERIFY(!tempoFromTaps({1000, 1050, 1100, 1150}, &why));     // too fast
    // The grid from the taps.
    const TimingMap m = steadyGrid(tempo->bpm, tempo->beatMs, 60000, {4, 4});
    QVERIFY(std::llabs(m.msAt(std::round(m.beatAt(5600))) - 5600) <= 15);
}

void TestMusicalTiming::tapToAlign()
{
    // The grid is 80 ms early; taps (a little uneven) on the real beats.
    const TimingMap early = grid(120, 920);
    QString why;
    const auto aligned = alignedToTaps(early, {10000, 10510, 10990, 11500, 12005}, &why);
    QVERIFY2(aligned, qPrintable(why));
    QVERIFY(std::llabs(aligned->msAt(std::round(aligned->beatAt(10000))) - 10000) <= 5);
    QVERIFY(aligned->tempoManual);
    QCOMPARE(aligned->averageBpm(), 120.0);
    QVERIFY(!alignedToTaps(early, {10000}, &why));
    QVERIFY(!alignedToTaps(TimingMap{}, {10000, 10500}, &why));
}

void TestMusicalTiming::beatsSetByHand()
{
    // The first beat set by hand moves the whole grid.
    TimingMap m = grid(120, 1000);
    QString why;
    QVERIFY2(setBeatTime(m, 10, 6050, &why), qPrintable(why));
    QCOMPARE(m.msAt(10), qint64(6050));
    QCOMPARE(m.msAt(2), qint64(2050));
    QCOMPARE(m.msAt(40), qint64(21050));
    // A second one stretches the beats between them; beyond, they move with it.
    QVERIFY2(setBeatTime(m, 30, 16150, &why), qPrintable(why));
    QCOMPARE(m.msAt(10), qint64(6050));
    QCOMPARE(m.msAt(30), qint64(16150));
    QCOMPARE(m.msAt(20), qint64(11100));
    QCOMPARE(m.msAt(40), qint64(21150));
    // A third between them bends only its part.
    QVERIFY(setBeatTime(m, 20, 11000, &why));
    QCOMPARE(m.msAt(15), qint64(8525));
    QCOMPARE(m.msAt(30), qint64(16150));
    // Impossible: past a beat set by hand, or before the song.
    const TimingMap before = m;
    QVERIFY(!setBeatTime(m, 25, 16500, &why));
    QVERIFY(!why.isEmpty());
    QCOMPARE(m.msAt(25), before.msAt(25));
    QVERIFY(!setBeatTime(m, 10, -5, &why));
    // Given back: the beat follows its neighbours again.
    QVERIFY(releaseBeat(m, 20));
    QCOMPARE(m.msAt(20), qint64(11100));
    QVERIFY(!releaseBeat(m, 21));  // not one set by hand
}

void TestMusicalTiming::findingTheBeatAgainKeepsWhatWasSetByHand()
{
    TimingMap current = grid(120, 1000);
    QVERIFY(setBeatTime(current, 20, 11040, nullptr));
    current.meter = Meter{3, 4};
    current.meterManual = true;
    current.downbeat = 1;
    TimingMap found = grid(119.5, 1010);
    found.confidence = 0.8;
    const TimingMap merged = mergedTiming(found, current);
    QCOMPARE(merged.msAt(std::lround(merged.beatAt(11040))), qint64(11040));  // the hand-set beat
    QCOMPARE(merged.meter, (Meter{3, 4}));
    QVERIFY(merged.isDownbeat(int(std::lround(merged.beatAt(current.msAt(1))))));
    QCOMPARE(merged.confidence, 0.8);
    // A tempo set by hand is kept as it is; only the time signature follows
    // (when it was not set by hand either).
    TimingMap tapped = steadyGrid(100, 2000, 60000, {4, 4});
    found.meter = Meter{3, 4};
    const TimingMap kept = mergedTiming(found, tapped);
    QCOMPARE(kept.averageBpm(), 100.0);
    QCOMPARE(kept.meter, (Meter{3, 4}));
    // Nothing found: what there was stays.
    QCOMPARE(mergedTiming(TimingMap{}, current).anchors.size(), current.anchors.size());
}

void TestMusicalTiming::countInDotsAreOnTheBeat()
{
    const TimingMap m = grid(120, 1000);  // beats every 500 ms from 1000
    // Singing on beat 20 (11.0 s): dots go on beats 17, 18, 19 and 20.
    QCOMPARE(countInDotTimes(CountIn{11000, 0}, m), (QList<qint64>{9500, 10000, 10500, 11000}));
    QCOMPARE(countInShownFromMs(countInDotTimes(CountIn{11000, 0}, m)), qint64(9000));
    // A little before the beat: still that beat, the last dot at the words.
    QCOMPARE(countInDotTimes(CountIn{10960, 0}, m), (QList<qint64>{9500, 10000, 10500, 10960}));
    // A pick-up half a beat after: counted to the beat before it.
    QCOMPARE(countInDotTimes(CountIn{11250, 0}, m), (QList<qint64>{9500, 10000, 10500, 11000}));
    // Fewer or more by hand; none when switched off or without a grid.
    QCOMPARE(countInDotTimes(CountIn{11000, 2}, m), (QList<qint64>{10500, 11000}));
    QCOMPARE(countInDotTimes(CountIn{11000, 8}, m).size(), 8);
    QVERIFY(countInDotTimes(CountIn{11000, 0, true, false}, m).isEmpty());
    QVERIFY(countInDotTimes(CountIn{11000, 0}, TimingMap{}).isEmpty());
    // In 3/4, three; in 6/8, four dotted-quarter beats.
    QCOMPARE(countInDotTimes(CountIn{11000, 0}, grid(120, 1000, 120000, {3, 4})).size(), 3);
    const TimingMap sixEight = grid(60, 1000, 120000, {6, 8});
    QCOMPARE(countInDotTimes(CountIn{11000, 0}, sixEight), (QList<qint64>{8000, 9000, 10000, 11000}));
    // Near the start: only the beats there are.
    QCOMPARE(countInDotTimes(CountIn{1000, 0}, m), (QList<qint64>{0, 500, 1000}));
    // Over a drifting tempo, each dot on its own beat.
    TimingMap d;
    d.anchors = {{0, 0, false}, {10, 6000, false}, {20, 10000, false}};
    QCOMPARE(countInDotTimes(CountIn{10000, 4}, d), (QList<qint64>{8800, 9200, 9600, 10000}));
}

void TestMusicalTiming::countInsWhereSingingComesIn()
{
    const TimingMap m = grid(120, 1000);
    // The first line; a short gap (no); a long gap (yes); a gap only just
    // long enough for two dots after the words before it.
    const SongLyrics s = lyricsWith({{9000, 12000}, {12500, 15000}, {30000, 34000}, {38500, 40000}});
    const QList<CountIn> c = automaticCountIns(s, m, {});
    QCOMPARE(c.size(), 3);
    QCOMPARE(c[0].entranceMs, qint64(9000));
    QCOMPARE(countInDotTimes(c[0], m).size(), 4);
    QCOMPARE(c[1].entranceMs, qint64(30000));
    QCOMPARE(c[2].entranceMs, qint64(38500));
    for (const CountIn& x : c) {
        QVERIFY(!x.manual && x.enabled);
        QVERIFY(!countInOverlapsSinging(x, m, s));
        const QList<qint64> dots = countInDotTimes(x, m);
        QVERIFY(dots.last() <= x.entranceMs);
    }
    // After words ending at 34.0 s, the dots cannot appear before 34.15 s:
    // 38.5 s is beat 75 (37.0 s... ) so fewer dots fit.
    QVERIFY(countInShownFromMs(countInDotTimes(c[2], m)) >= 34000 + kCountInClearMs);
    // A first line too close to the start for two dots: none.
    QVERIFY(automaticCountIns(lyricsWith({{300, 2000}}), m, {}).isEmpty());
    // No beat grid: none.
    QVERIFY(automaticCountIns(s, TimingMap{}, {}).isEmpty());
    // A count-in that would show over singing is noticed.
    QVERIFY(countInOverlapsSinging(CountIn{12500, 4}, m, s));
}

void TestMusicalTiming::countInsSetByHandAreKept()
{
    const TimingMap m = grid(120, 1000);
    const SongLyrics s = lyricsWith({{9000, 12000}, {30000, 34000}, {50000, 52000}});
    // Made longer by hand for line 2; switched off for line 3; one added by
    // hand where none would be.
    const QList<CountIn> current{CountIn{30000, 8, true, true}, CountIn{50000, 0, true, false},
                                 CountIn{9000, 0, false, true}, CountIn{20000, 2, true, true}};
    const QList<CountIn> c = automaticCountIns(s, m, current);
    QCOMPARE(c.size(), 4);
    QCOMPARE(c[0].entranceMs, qint64(9000));
    QVERIFY(!c[0].manual);
    QCOMPARE(c[1].entranceMs, qint64(20000));
    QCOMPARE(c[2].dots, 8);
    QVERIFY(!c[3].enabled);
    // Moved slightly by hand: still that line's, so no second count-in.
    const QList<CountIn> moved = automaticCountIns(s, m, {CountIn{29600, 4, true, true}});
    QCOMPARE(std::count_if(moved.begin(), moved.end(), [](const CountIn& x) { return x.entranceMs >= 29000 && x.entranceMs <= 31000; }),
             qsizetype(1));
}

void TestMusicalTiming::instrumentalSections()
{
    const SongLyrics s = lyricsWith({{5000, 9000}, {10000, 14000}, {30000, 34000}, {40000, 44000}});
    QList<SongSection> sections = automaticSections(s, {});
    QCOMPARE(sections.size(), 1);
    QCOMPARE(sections[0].kind, QStringLiteral("instrumental"));
    QCOMPARE(sections[0].startMs, qint64(14000));
    QCOMPARE(sections[0].endMs, qint64(30000));
    // Hand-made sections stay; automatic ones that would overlap them go.
    const SongSection chorus{QStringLiteral("chorus"), QStringLiteral("Chorus"), 20000, 34000, true};
    sections = automaticSections(s, {chorus, SongSection{QStringLiteral("instrumental"), QString(), 1, 2, false}});
    QCOMPARE(sections.size(), 1);
    QCOMPARE(sections[0].label, QStringLiteral("Chorus"));
}

namespace {

QByteArray projectJson(const QString& timing, const QString& extra = {}, const QString& lineTimes = QStringLiteral("1000, \"end\": 2000"))
{
    return QStringLiteral(R"({"product": "FrankiesKaraokeStudio.SongMakerProject", "format": 2, "durationMs": 60000,
        "lines": [{"start": %1, "words": [{"text": "la", "start": null, "end": null}]}],
        "timing": %2 %3})")
        .arg(lineTimes, timing, extra)
        .toUtf8();
}

} // namespace

void TestMusicalTiming::damagedWavHeadersAreRefusedCheaply()
{
    QTemporaryDir dir;
    // A format chunk claiming four gigabytes: refused before anything is read.
    QByteArray forged("RIFF\x24\0\0\0WAVEfmt ", 16);
    forged += QByteArray("\xff\xff\xff\xff", 4);
    forged += QByteArray(16, '\0');
    QFile file(dir.filePath(QStringLiteral("forged.wav")));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(forged);
    file.close();
    AudioSamples a;
    QString error;
    QVERIFY(!readWavMono(file.fileName(), 11025, &a, &error));
    QCOMPARE(error, QStringLiteral("damaged WAV header"));
    // Only as much as asked for is read.
    std::vector<float> tone(44100 * 2, 0.25f);
    const QString path = dir.filePath(QStringLiteral("two.wav"));
    QVERIFY(writeWav(path, tone, tone, 44100));
    QVERIFY2(readWavMono(path, 11025, &a, &error, 500), qPrintable(error));
    QVERIFY(a.truncated);
    QCOMPARE(int(a.mono.size()), 11025 / 2);
    QVERIFY(readWavMono(path, 11025, &a, &error));
    QVERIFY(!a.truncated);
}

void TestMusicalTiming::analysisCanBeStopped()
{
    QList<qint64> truth;
    const AudioSamples audio = synthesize(Synth{}, &truth);
    QVERIFY(analyseBeats(audio, [] { return true; }).beatsMs.isEmpty());
    int asked = 0;
    QVERIFY(analyseBeats(audio, [&asked] { return ++asked > 3; }).beatsMs.isEmpty());
    QVERIFY(!analyseBeats(audio, [] { return false; }).beatsMs.isEmpty());
    QTemporaryDir dir;
    const QString wav = dir.filePath(QStringLiteral("music.wav"));
    QVERIFY(writeWav(wav, audio.mono, audio.mono, kRate));
    const QString json = dir.filePath(QStringLiteral("analysis.json"));
    QString error;
    QVERIFY(!analyseSongFiles(wav, {}, json, &error, [] { return true; }));
    QCOMPARE(error, QStringLiteral("cancelled"));
    QVERIFY(!QFile::exists(json));
    QVERIFY2(analyseSongFiles(wav, {}, json, &error), qPrintable(error));
    TimingMap timing;
    QList<TimeSpan> voice;
    QVERIFY(readAnalysisFile(json, &timing, &voice));
    QVERIFY(timing.hasGrid());
}

void TestMusicalTiming::handSetBeatsWinOverAFoundTempoTheyContradict()
{
    // Two beats placed by hand half a second apart (120 a minute); the beat
    // found again at 40 a minute would put both on one beat.
    TimingMap current = grid(120, 0);
    QVERIFY(setBeatTime(current, 20, 10000, nullptr));
    QVERIFY(setBeatTime(current, 21, 10500, nullptr));
    const TimingMap found = grid(40, 0);
    const TimingMap merged = mergedTiming(found, current);
    int manual = 0;
    for (const BeatAnchor& a : merged.anchors) {
        if (a.manual) {
            ++manual;
            QVERIFY(a.ms == 10000 || a.ms == 10500);
        }
    }
    QCOMPARE(manual, 2);
    QCOMPARE(qRound(merged.bpmAt(10200)), 120);
    // In a 3:1 agreement (the found beat three times as fast) both fit, each
    // on its own beat, and the found grid is used.
    TimingMap slow = grid(40, 0);
    QVERIFY(setBeatTime(slow, 6, 9000, nullptr));
    QVERIFY(setBeatTime(slow, 7, 10500, nullptr));
    const TimingMap fast = mergedTiming(grid(120, 0), slow);
    QCOMPARE(fast.msAt(std::round(fast.beatAt(9000))), qint64(9000));
    QCOMPARE(fast.msAt(std::round(fast.beatAt(10500))), qint64(10500));
    QCOMPARE(qRound(fast.bpmAt(9700)), 120);
}

void TestMusicalTiming::damagedGridSetByHandIsFoundAgain()
{
    KaraokeProject p;
    QString error;
    QVERIFY2(projectFromJson(projectJson(QStringLiteral(R"({"tempoManual": true, "anchors": [{"beat": 4, "ms": 5000}, {"beat": 2, "ms": 6000}]})")),
                             &p, &error),
             qPrintable(error));
    QVERIFY(!p.timing.hasGrid());
    QVERIFY(!p.timing.tempoManual);
    QVERIFY(mergedTiming(grid(120, 0), p.timing).hasGrid());
    // A grid that says it was set by hand but has none is found again too.
    TimingMap empty;
    empty.tempoManual = true;
    QVERIFY(mergedTiming(grid(120, 0), empty).hasGrid());
}

void TestMusicalTiming::hostileTimingInAProjectIsLeftOut()
{
    KaraokeProject p;
    QString error;
    // Beats a thousand million years away (a plausible tempo between them),
    // a count-in at an ordinary time: the grid is dropped, nothing breaks.
    QVERIFY(projectFromJson(projectJson(QStringLiteral(R"({"downbeat": 2000000000, "anchors": [{"beat": 0, "ms": 1000000000000000}, {"beat": 1, "ms": 1000000000000500}]})"),
                                        QStringLiteral(R"(, "countIns": [{"entranceMs": 5000, "dots": 4, "manual": true, "enabled": true}, {"entranceMs": 99000000000}])")),
                            &p, &error));
    QVERIFY(!p.timing.hasGrid());
    QCOMPARE(p.timing.downbeat, 0);
    QCOMPARE(p.countIns.size(), 1);
    QVERIFY(countInDotTimes(p.countIns[0], p.timing).isEmpty());
    // Beat numbers no song has: dropped.
    QVERIFY(projectFromJson(projectJson(QStringLiteral(R"({"anchors": [{"beat": 2000000000, "ms": 1000}, {"beat": 2000000001, "ms": 1500}]})")),
                            &p, &error));
    QVERIFY(!p.timing.hasGrid());
    // Even with a grid that is far off, a count-in never asks for a beat
    // number that cannot be.
    TimingMap far;
    far.anchors = {BeatAnchor{0, 0}, BeatAnchor{1, 3}};  // 20000 a minute (not plausible: not loaded)
    QVERIFY(countInDotTimes(CountIn{std::numeric_limits<qint64>::max() / 4, 4}, far).isEmpty());
    // Lyrics times far past the end: the file is damaged.
    QVERIFY(!projectFromJson(projectJson(QStringLiteral("{}"), {}, QStringLiteral("1000, \"end\": 99000000000")), &p, &error));
    // Many count-ins, sections and voice spans: only as many as a song can
    // have are kept.
    QString many;
    for (int i = 0; i < 2000; ++i)
        many += QStringLiteral("{\"entranceMs\": %1, \"manual\": true},").arg(i * 10);
    many.chop(1);
    QVERIFY(projectFromJson(projectJson(QStringLiteral("{}"), QStringLiteral(", \"countIns\": [%1]").arg(many)), &p, &error));
    QCOMPARE(p.countIns.size(), kMaxProjectCountIns);
    // A file larger than any project is not read.
    QTemporaryDir dir;
    QFile big(dir.filePath(QStringLiteral("big.fksproj")));
    QVERIFY(big.open(QIODevice::WriteOnly));
    QVERIFY(big.resize(kMaxProjectBytes + 10));
    big.close();
    QVERIFY(!loadProject(big.fileName(), &p, &error));
    QVERIFY(error.contains(QStringLiteral("too large")));
}

void TestMusicalTiming::countInDotsNeverShowOverSinging()
{
    KaraokeProject p;
    p.timing = grid(120, 0);
    p.lyrics = lyricsWith({{0, 5000}, {8000, 10000}});
    // Set by hand: one leading into the middle of the first line (dots over
    // its words), and eight dots before the second (the first ones over the
    // end of the first line).
    p.countIns = {CountIn{4000, 4, true, true}, CountIn{8000, 8, true, true}};
    QVERIFY(clearCountInDotTimes(p.countIns[0], p.timing, p.lyrics).isEmpty());
    const QList<qint64> second = clearCountInDotTimes(p.countIns[1], p.timing, p.lyrics);
    QCOMPARE(second, (QList<qint64>{6000, 6500, 7000, 7500, 8000}));
    QVERIFY(countInShownFromMs(second) >= 5000 + kCountInClearMs);
    // What the song is written with; the count-ins themselves are unchanged.
    const QList<PlaybackCountIn> played = countInsForPlayback(p);
    QCOMPARE(played.size(), 1);
    QCOMPARE(played[0].dotsMs.size(), 5);
    QCOMPARE(played[0].dotsMs.first(), 6000 + kMp3LyricsOffsetMs);
    QCOMPARE(p.countIns[1].dots, 8);
    QVERIFY(countInOverlapsSinging(p.countIns[1], p.timing, p.lyrics));
}

QTEST_MAIN(TestMusicalTiming)
#include "tst_musicaltiming.moc"
