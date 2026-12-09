#include "maker/CdgIntro.h"

#include "cdg/CdgEncoder.h"
#include "lyrics/FksIntro.h"

#include <QFont>
#include <QFontMetrics>
#include <QPainter>

#include <algorithm>
#include <cmath>

namespace maker {

namespace {

using cdg::CdgEncoder;

// Colour indices of the opening.
constexpr std::uint8_t kBlack = 0;
constexpr int kLogoFirst = 1;   // 1..kLogoShades: the logo, darkest to lightest
constexpr int kLogoShades = 6;
constexpr std::uint8_t kGold = 9;     // "FKS" and the fine rules
constexpr std::uint8_t kCaption = 10; // "FRANKIE'S KARAOKE STUDIO"

// The logo's own golds, darkest to lightest (sampled from the approved
// artwork; a CD+G colour has 4 bits per component).
constexpr std::array<std::uint32_t, kLogoShades> kLogoRamp{0x3a2a16, 0x6a4a20, 0x9a6c2c, 0xc8923e, 0xe6b862, 0xf6dc9c};
constexpr std::uint32_t kGoldColour = 0xeaa244;
constexpr std::uint32_t kCaptionColour = 0xe6d2a8;

// The part of the logo's tile that holds the microphone, its glow and its
// sound wave (the rest of the tile is near-black, as the screen is).
constexpr double kCropLeft = 0.17, kCropTop = 0.17, kCropSide = 0.66;
constexpr int kLogoSide = 78;      // pixels on the CD+G screen
constexpr int kLogoTop = 24;

double luminance(QRgb c) { return (0.2126 * qRed(c) + 0.7152 * qGreen(c) + 0.0722 * qBlue(c)) / 255.0; }

QFont introFont(int pixels, bool bold)
{
    QFont font;
    font.setFamilies({QStringLiteral("Arial"), QStringLiteral("Helvetica")});
    font.setPixelSize(pixels);
    font.setBold(bold);
    font.setStyleStrategy(QFont::NoAntialias);
    font.setHintingPreference(QFont::PreferFullHinting);
    return font;
}

// Draws text centred at baseline y in a mask, with letter spacing.
void drawCentred(QImage& mask, const QString& text, const QFont& baseFont, double spacing, int baseline)
{
    QFont font = baseFont;
    font.setLetterSpacing(QFont::AbsoluteSpacing, spacing);
    const QFontMetrics metrics(font);
    const int width = metrics.horizontalAdvance(text) - int(std::lround(spacing));
    QPainter p(&mask);
    p.setRenderHint(QPainter::Antialiasing, false);
    p.setRenderHint(QPainter::TextAntialiasing, false);
    p.setFont(font);
    p.setPen(Qt::white);
    p.drawText(QPoint((CdgEncoder::kWidth - width) / 2, baseline), text);
}

std::array<std::uint32_t, 16> scaled(const std::array<std::uint32_t, 16>& colours, double logo, double name)
{
    std::array<std::uint32_t, 16> out{};
    for (int i = 0; i < 16; ++i) {
        const double f = (i >= kLogoFirst && i < kLogoFirst + kLogoShades) ? logo
                         : (i == kGold || i == kCaption)                  ? name
                                                                          : 0.0;
        const std::uint32_t c = colours[static_cast<std::size_t>(i)];
        const auto part = [f](std::uint32_t v) { return static_cast<std::uint32_t>(std::lround(double(v) * f)); };
        out[static_cast<std::size_t>(i)] =
            (part((c >> 16) & 0xFF) << 16) | (part((c >> 8) & 0xFF) << 8) | part(c & 0xFF);
    }
    return out;
}

} // namespace

CdgIntroPicture cdgIntroPicture()
{
    CdgIntroPicture picture;
    picture.colours.fill(0);
    for (int i = 0; i < kLogoShades; ++i)
        picture.colours[static_cast<std::size_t>(kLogoFirst + i)] = kLogoRamp[static_cast<std::size_t>(i)];
    picture.colours[kGold] = kGoldColour;
    picture.colours[kCaption] = kCaptionColour;

    QImage indices(CdgEncoder::kWidth, CdgEncoder::kHeight, QImage::Format_Indexed8);
    QList<QRgb> table;
    for (const std::uint32_t c : picture.colours)
        table.append(qRgb(int((c >> 16) & 0xFF), int((c >> 8) & 0xFF), int(c & 0xFF)));
    indices.setColorTable(table);
    indices.fill(kBlack);

    // The logo: its golds, in kLogoShades steps by brightness; the dark tile
    // and the faintest glow are left as the black of the screen.
    const QImage logo = lyrics::fksLogo();
    if (!logo.isNull()) {
        const QRect crop(int(logo.width() * kCropLeft), int(logo.height() * kCropTop), int(logo.width() * kCropSide),
                         int(logo.height() * kCropSide));
        QImage small(kLogoSide, kLogoSide, QImage::Format_ARGB32_Premultiplied);
        small.fill(Qt::black);
        {
            QPainter p(&small);
            p.setRenderHint(QPainter::SmoothPixmapTransform, true);
            p.drawImage(QRect(0, 0, kLogoSide, kLogoSide), logo, crop);
        }
        const int left = (CdgEncoder::kWidth - kLogoSide) / 2;
        for (int y = 0; y < kLogoSide; ++y) {
            for (int x = 0; x < kLogoSide; ++x) {
                const double l = luminance(small.pixel(x, y));
                // Below this the glow is too faint to keep (it would cost a
                // tile block for every shade).
                if (l < 0.22)
                    continue;
                const int shade = std::clamp(int((l - 0.22) / (0.95 - 0.22) * kLogoShades), 0, kLogoShades - 1);
                indices.setPixel(left + x, kLogoTop + y, uint(kLogoFirst + shade));
            }
        }
    }

    // "FKS" and the full name, in plain (one-colour) letters.
    QImage fks(CdgEncoder::kWidth, CdgEncoder::kHeight, QImage::Format_Grayscale8);
    fks.fill(0);
    drawCentred(fks, QStringLiteral("FKS"), introFont(30, true), 7, kLogoTop + kLogoSide + 40);
    QImage caption(CdgEncoder::kWidth, CdgEncoder::kHeight, QImage::Format_Grayscale8);
    caption.fill(0);
    const int captionBaseline = kLogoTop + kLogoSide + 66;
    drawCentred(caption, QStringLiteral("FRANKIE’S KARAOKE STUDIO"), introFont(11, true), 1.5, captionBaseline);
    for (int y = 0; y < CdgEncoder::kHeight; ++y) {
        const uchar* f = fks.constScanLine(y);
        const uchar* c = caption.constScanLine(y);
        for (int x = 0; x < CdgEncoder::kWidth; ++x) {
            if (f[x] > 127)
                indices.setPixel(x, y, kGold);
            else if (c[x] > 127)
                indices.setPixel(x, y, kCaption);
        }
    }
    picture.indices = indices;
    return picture;
}

void drawFksIntro(CdgEncoder& encoder, qint64 lengthMs)
{
    const CdgIntroPicture picture = cdgIntroPicture();
    const std::array<std::uint32_t, 16> black{};
    encoder.setPalette(0, black);
    encoder.clear(0, kBlack);

    // Drawn in black, the logo first (so it can come up while the name is
    // still being drawn underneath).
    CdgEncoder::Screen logo(static_cast<std::size_t>(CdgEncoder::kWidth) * CdgEncoder::kHeight, kBlack);
    CdgEncoder::Screen all = logo;
    for (int y = 0; y < CdgEncoder::kHeight; ++y) {
        for (int x = 0; x < CdgEncoder::kWidth; ++x) {
            const auto index = static_cast<std::uint8_t>(picture.indices.pixelIndex(x, y));
            const std::size_t at = static_cast<std::size_t>(y) * CdgEncoder::kWidth + static_cast<std::size_t>(x);
            all[at] = index;
            if (index >= kLogoFirst && index < kLogoFirst + kLogoShades)
                logo[at] = index;
        }
    }
    const std::size_t logoDrawn = encoder.drawScreen(0, logo);

    // The logo comes up (colour table only), then the name is drawn and
    // comes up; the fade to black ends a little before lengthMs.
    constexpr int kSteps = 6;
    constexpr qint64 kStepMs = 70;
    qint64 at = CdgEncoder::packetTimeMs(logoDrawn);
    for (int i = 1; i <= kSteps; ++i) {
        at += kStepMs;
        encoder.setPalette(at, scaled(picture.colours, double(i) / kSteps, 0.0));
    }
    const std::size_t nameDrawn = encoder.drawScreen(at, all);
    at = std::max(at, CdgEncoder::packetTimeMs(nameDrawn));
    for (int i = 1; i <= kSteps; ++i) {
        at += kStepMs;
        encoder.setPalette(at, scaled(picture.colours, 1.0, double(i) / kSteps));
    }
    const qint64 fadeEnd = lengthMs - 60;
    const qint64 fadeStart = std::max(at + 200, fadeEnd - kSteps * kStepMs);
    for (int i = 1; i <= kSteps; ++i) {
        const double f = 1.0 - double(i) / kSteps;
        encoder.setPalette(fadeStart + (fadeEnd - fadeStart) * i / kSteps, scaled(picture.colours, f, f));
    }
}

} // namespace maker
