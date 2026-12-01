// CdgEncoder: everything it writes is read back with the player's own
// CdgDecoder, the same code that shows lyrics during playback.
#include "cdg/CdgDecoder.h"
#include "cdg/CdgEncoder.h"

#include <QTest>

#include <random>

using cdg::CdgDecoder;
using cdg::CdgEncoder;

namespace {

CdgEncoder::Screen blank(std::uint8_t color = 0)
{
    return CdgEncoder::Screen(static_cast<std::size_t>(CdgEncoder::kWidth) * CdgEncoder::kHeight, color);
}

CdgDecoder decoderFor(const CdgEncoder& encoder, std::int64_t durationMs)
{
    CdgDecoder decoder;
    decoder.setData(encoder.finish(durationMs));
    return decoder;
}

bool sameScreen(const CdgDecoder& decoder, const CdgEncoder::Screen& screen)
{
    for (int y = 0; y < CdgEncoder::kHeight; ++y) {
        for (int x = 0; x < CdgEncoder::kWidth; ++x) {
            if (decoder.pixel(x, y) != screen[static_cast<std::size_t>(y) * CdgEncoder::kWidth + x])
                return false;
        }
    }
    return true;
}

} // namespace

class TestCdgEncoder : public QObject {
    Q_OBJECT

private slots:
    void packetTimesAreNeverEarly();
    void paletteIsReadBack();
    void anyScreenIsDrawnExactly();
    void recolourHappensAtItsTimeNotBefore();
    void busyMomentsAreLateNeverEarly();
    void changesInOneTileKeepTheirOrder();
    void clearComesAfterEverythingBefore();
};

void TestCdgEncoder::packetTimesAreNeverEarly()
{
    for (std::int64_t t = 0; t < 20000; ++t) {
        const std::size_t n = CdgEncoder::firstPacketAt(t);
        QVERIFY2(CdgEncoder::packetTimeMs(n) >= t, qPrintable(QString::number(t)));
        if (n > 0)
            QVERIFY2(CdgEncoder::packetTimeMs(n - 1) < t, qPrintable(QString::number(t)));
        // The decoder agrees: packet n is applied at packetTimeMs(n), not before.
        QVERIFY(CdgDecoder::packetsDueAt(CdgEncoder::packetTimeMs(n)) >= n + 1);
        QVERIFY(CdgDecoder::packetsDueAt(CdgEncoder::packetTimeMs(n) - 1) <= n);
    }
}

void TestCdgEncoder::paletteIsReadBack()
{
    CdgEncoder encoder;
    std::array<std::uint32_t, 16> colours{};
    for (int i = 0; i < 16; ++i)
        colours[i] = static_cast<std::uint32_t>((i * 0x11) << 16 | ((15 - i) * 0x11) << 8 | 0x80);
    encoder.setPalette(0, colours);
    CdgDecoder decoder = decoderFor(encoder, 1000);
    decoder.advanceTo(1000);
    for (int i = 0; i < 16; ++i) {
        const std::uint32_t want = 0xFF000000u | ((colours[i] >> 20) & 0xF) * 17 << 16
                                   | ((colours[i] >> 12) & 0xF) * 17 << 8 | ((colours[i] >> 4) & 0xF) * 17;
        QCOMPARE(decoder.paletteColor(i), want);
    }
}

void TestCdgEncoder::anyScreenIsDrawnExactly()
{
    // Up to four colours inside one tile (one plain block + XOR blocks).
    std::mt19937 random(42);
    CdgEncoder encoder;
    encoder.clear(0, 0);
    auto screen = blank();
    for (int y = 12; y < 204; ++y) {
        for (int x = 6; x < 294; ++x)
            screen[static_cast<std::size_t>(y) * CdgEncoder::kWidth + x] = static_cast<std::uint8_t>(random() % 4);
    }
    const std::int64_t firstDone = CdgEncoder::packetTimeMs(encoder.drawScreen(100, screen));
    QVERIFY(firstDone > 5000);  // ~2300 packets: a full busy screen takes seconds
    // A second, different picture over the first: only changed tiles redrawn.
    auto second = screen;
    for (int y = 60; y < 120; ++y) {
        for (int x = 60; x < 200; ++x)
            second[static_cast<std::size_t>(y) * CdgEncoder::kWidth + x] = 7;
    }
    const std::size_t before = encoder.packetCount();
    encoder.drawScreen(firstDone, second);
    QVERIFY(encoder.packetCount() - before < 400);  // not the whole screen again
    CdgDecoder decoder = decoderFor(encoder, 30000);
    decoder.advanceTo(firstDone);
    QVERIFY(sameScreen(decoder, screen));
    decoder.advanceTo(30000);
    QVERIFY(sameScreen(decoder, second));
    QCOMPARE(decoder.skippedInstructions(), std::size_t(0));
}

void TestCdgEncoder::recolourHappensAtItsTimeNotBefore()
{
    CdgEncoder encoder;
    encoder.clear(0, 0);
    auto screen = blank();
    for (int y = 48; y < 72; ++y) {
        for (int x = 30; x < 90; x += 2)
            screen[static_cast<std::size_t>(y) * CdgEncoder::kWidth + x] = 1;  // "text" in colour 1
    }
    encoder.drawScreen(0, screen);
    const int column = 7;  // x 42..47
    const std::int64_t when = 2345;
    QCOMPARE(encoder.recolour(when, column, 4, 5, 1, 2), 2);
    CdgDecoder decoder = decoderFor(encoder, 4000);
    decoder.advanceTo(when - 1);
    QCOMPARE(decoder.pixel(42, 50), std::uint8_t(1));
    decoder.advanceTo(CdgEncoder::packetTimeMs(CdgEncoder::firstPacketAt(when)) + 4);
    QCOMPARE(decoder.pixel(42, 50), std::uint8_t(2));
    QCOMPARE(decoder.pixel(43, 50), std::uint8_t(0));  // background untouched
    QCOMPARE(decoder.pixel(48, 50), std::uint8_t(1));  // next column not yet
    QVERIFY(sameScreen(decoder, encoder.screen()));
    QVERIFY(encoder.latenessMs() <= 7);  // two stacked tiles: two consecutive packets
}

void TestCdgEncoder::busyMomentsAreLateNeverEarly()
{
    CdgEncoder encoder;
    encoder.clear(0, 0);
    auto screen = blank();
    for (int y = 12; y < 204; ++y) {
        for (int x = 6; x < 294; x += 3)
            screen[static_cast<std::size_t>(y) * CdgEncoder::kWidth + x] = 1;
    }
    encoder.drawScreen(0, screen);
    // Every tile of the screen asked to change at the same moment.
    const std::int64_t when = 10000;
    for (int column = 1; column < 49; ++column)
        encoder.recolour(when, column, 1, 16, 1, 2);
    QVERIFY(encoder.latenessMs() > 1000);  // 768 packets cannot all go at once
    CdgDecoder decoder = decoderFor(encoder, 20000);
    decoder.advanceTo(when - 1);
    for (int y = 12; y < 204; ++y) {
        for (int x = 6; x < 294; x += 3)
            QCOMPARE(decoder.pixel(x, y), std::uint8_t(1));  // nothing early
    }
    decoder.advanceTo(when + encoder.latenessMs());
    QVERIFY(sameScreen(decoder, encoder.screen()));
}

void TestCdgEncoder::changesInOneTileKeepTheirOrder()
{
    // A later request for an earlier time in the same tile still comes after.
    CdgEncoder encoder;
    encoder.clear(0, 0);
    auto screen = blank();
    for (int y = 24; y < 36; ++y) {
        for (int x = 12; x < 18; ++x)
            screen[static_cast<std::size_t>(y) * CdgEncoder::kWidth + x] = 1;
    }
    encoder.drawScreen(3000, screen);           // tile (2, 2) drawn at 3 s
    encoder.recolour(1000, 2, 2, 2, 1, 2);      // asked for 1 s: must follow the draw
    CdgDecoder decoder = decoderFor(encoder, 5000);
    decoder.advanceTo(5000);
    QCOMPARE(decoder.pixel(12, 24), std::uint8_t(2));
    QVERIFY(sameScreen(decoder, encoder.screen()));
}

void TestCdgEncoder::clearComesAfterEverythingBefore()
{
    CdgEncoder encoder;
    encoder.clear(0, 0);
    auto screen = blank();
    screen[static_cast<std::size_t>(100) * CdgEncoder::kWidth + 100] = 3;
    encoder.drawScreen(8000, screen);
    encoder.clear(2000, 5);  // asked earlier, but placed after the draw
    CdgDecoder decoder = decoderFor(encoder, 12000);
    decoder.advanceTo(12000);
    QCOMPARE(decoder.pixel(100, 100), std::uint8_t(5));
    QVERIFY(sameScreen(decoder, encoder.screen()));
}

QTEST_GUILESS_MAIN(TestCdgEncoder)
#include "tst_cdgencoder.moc"
