#include "lyrics/FksIntro.h"

#include <QFont>
#include <QGuiApplication>
#include <QHash>
#include <QLinearGradient>
#include <QPaintDevice>
#include <QPainter>
#include <QPainterPath>
#include <QRadialGradient>

#include <algorithm>
#include <cmath>
#include <numbers>

namespace lyrics {

namespace {

double clamp01(double v) { return std::clamp(v, 0.0, 1.0); }

// Smooth start and end (as the opening splash).
double ease(double v)
{
    v = clamp01(v);
    return v * v * (3.0 - 2.0 * v);
}

double between(double t, double from, double to) { return ease((t - from) / std::max(1e-9, to - from)); }

const QColor kGoldLight{0xf6, 0xd9, 0x8a};
const QColor kGold{0xea, 0xa2, 0x44};
const QColor kGoldDeep{0xb9, 0x7a, 0x2c};
const QColor kCaption{0xe0, 0xcf, 0xae};

QPainterPath spacedText(const QString& text, const QFont& font)
{
    QPainterPath path;
    path.setFillRule(Qt::WindingFill);  // overlapping strokes in a letter must not cancel out
    path.addText(0, 0, font, text);
    return path;
}

} // namespace

QImage fksLogo()
{
    static const QImage logo = [] {
        QImage image(QStringLiteral(":/branding/fks-logo-512.png"));
        return image.isNull() ? image : image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    }();
    return logo;
}

FksIntroState fksIntroStateAt(qint64 positionMs, qint64 lengthMs)
{
    const double t = lengthMs > 0 ? double(positionMs) / double(lengthMs) : 1.0;
    FksIntroState s;
    s.logo = between(t, 0.04, 0.32);
    s.name = between(t, 0.22, 0.50);
    s.fade = 1.0 - between(t, 0.85, 0.98);
    return s;
}

void paintFksIntro(QPainter& p, const QRectF& area, qint64 positionMs, qint64 lengthMs, bool withLogo)
{
    const FksIntroState s = fksIntroStateAt(positionMs, lengthMs);
    const double t = lengthMs > 0 ? double(positionMs) / double(lengthMs) : 1.0;
    p.save();
    p.setClipRect(area);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    p.fillRect(area, QColor(0x06, 0x06, 0x08));

    // One unit of a 16 x 9 grid that fits the screen.
    const double u = std::min(area.width() / 16.0, area.height() / 9.0);
    const QPointF centre = area.center();
    const double logoSide = 3.3 * u;
    const QPointF logoCentre(centre.x(), centre.y() - 1.05 * u - (1.0 - s.logo) * 0.08 * u);

    // A warm glow behind the logo comes up first.
    p.setOpacity(s.fade);
    QRadialGradient glow(logoCentre, 4.2 * u);
    QColor warm = kGold;
    warm.setAlphaF(0.20 * s.logo);
    glow.setColorAt(0, warm);
    warm.setAlphaF(0.07 * s.logo);
    glow.setColorAt(0.45, warm);
    glow.setColorAt(1, Qt::transparent);
    p.fillRect(area, glow);

    // The approved logo.
    const QImage logo = fksLogo();
    if (withLogo && !logo.isNull() && s.logo > 0) {
        p.setOpacity(s.fade * s.logo);
        p.drawImage(QRectF(logoCentre.x() - logoSide / 2, logoCentre.y() - logoSide / 2, logoSide, logoSide), logo);
    }

    // "FKS" in gold, then the full name beneath it.
    if (s.name > 0) {
        const double rise = (1.0 - s.name) * 0.12 * u;
        QFont big = QGuiApplication::font();
        big.setPixelSize(std::max(8, int(std::lround(1.0 * u))));
        big.setWeight(QFont::Bold);
        big.setLetterSpacing(QFont::AbsoluteSpacing, 0.22 * u);
        QPainterPath fks = spacedText(QStringLiteral("FKS"), big);
        const QRectF fksBox = fks.boundingRect();
        const double fksTop = logoCentre.y() + logoSide / 2 + 0.42 * u + rise;
        // Centre the letters themselves (the spacing after the last one is not part of them).
        fks.translate(centre.x() - fksBox.center().x(), fksTop - fksBox.top());

        QFont small = QGuiApplication::font();
        small.setPixelSize(std::max(6, int(std::lround(0.34 * u))));
        small.setWeight(QFont::DemiBold);
        small.setLetterSpacing(QFont::AbsoluteSpacing, 0.11 * u);
        QPainterPath name = spacedText(QStringLiteral("FRANKIE’S KARAOKE STUDIO"), small);
        const QRectF nameBox = name.boundingRect();
        name.translate(centre.x() - nameBox.center().x(), fks.boundingRect().bottom() + 0.42 * u - nameBox.top());

        p.setOpacity(s.fade * s.name);
        p.setPen(Qt::NoPen);
        const QRectF fksArea = fks.boundingRect();
        QLinearGradient goldFill(fksArea.topLeft(), fksArea.bottomLeft());
        goldFill.setColorAt(0, kGoldLight);
        goldFill.setColorAt(0.55, kGold);
        goldFill.setColorAt(1, kGoldDeep);
        p.setBrush(goldFill);
        p.drawPath(fks);

        // One slow highlight across "FKS".
        const double sweep = (t - 0.50) / 0.28;
        if (sweep > 0 && sweep < 1) {
            const double x = fksArea.left() - fksArea.width() * 0.3 + sweep * fksArea.width() * 1.6;
            QLinearGradient shine(QPointF(x - 0.6 * u, 0), QPointF(x + 0.6 * u, 0));
            QColor light(255, 248, 225);
            light.setAlphaF(0);
            shine.setColorAt(0, light);
            light.setAlphaF(0.55 * std::sin(sweep * std::numbers::pi));
            shine.setColorAt(0.5, light);
            light.setAlphaF(0);
            shine.setColorAt(1, light);
            p.setBrush(shine);
            p.drawPath(fks);
        }

        p.setBrush(kCaption);
        p.drawPath(name);
        // A fine gold rule either side of the name.
        const QRectF nb = name.boundingRect();
        const double ruleY = nb.center().y();
        const double ruleLength = 1.1 * u * s.name;
        p.setPen(QPen(kGold, std::max(1.0, 0.03 * u)));
        p.drawLine(QPointF(nb.left() - 0.35 * u - ruleLength, ruleY), QPointF(nb.left() - 0.35 * u, ruleY));
        p.drawLine(QPointF(nb.right() + 0.35 * u, ruleY), QPointF(nb.right() + 0.35 * u + ruleLength, ruleY));
    }
    p.restore();
}

QRectF fksIntroLogoRect(const QRectF& area)
{
    // As paintFksIntro places it once it has come up (s.logo == 1).
    const double u = std::min(area.width() / 16.0, area.height() / 9.0);
    const double side = 3.3 * u;
    const QPointF centre(area.center().x(), area.center().y() - 1.05 * u);
    return QRectF(centre.x() - side / 2, centre.y() - side / 2, side, side);
}

QRectF fksCornerRect(const QRectF& area, int corner)
{
    // Small enough to sit in the margin the lyrics and the title page leave
    // (both keep at least 5 % of the height above them and 5 % of the width
    // beside them): 5.5 % of the shorter side, 1.3 % from the edges.
    const double shorter = std::min(area.width(), area.height());
    const double side = std::max(12.0, 0.055 * shorter);
    const double inset = std::max(4.0, 0.013 * shorter);
    const bool right = corner == 0 || corner == 2;
    const bool bottom = corner >= 2;
    const double x = right ? area.right() - inset - side : area.left() + inset;
    const double y = bottom ? area.bottom() - inset - side : area.top() + inset;
    return QRectF(x, y, side, side);
}

FksCornerLogo fksCornerLogoAt(const QRectF& area, qint64 positionMs, qint64 introMs, const QList<QRectF>& avoid)
{
    FksCornerLogo out;
    const qint64 moveMs = std::min(kFksCornerMoveMs, introMs);
    const qint64 moveFrom = introMs - moveMs;
    if (positionMs < moveFrom || area.isEmpty())
        return out;
    for (int corner = 0; corner < 4; ++corner) {
        const QRectF r = fksCornerRect(area, corner);
        // A little room around it, so it never touches a letter.
        const double pad = r.width() * 0.25;
        const QRectF kept = r.adjusted(-pad, -pad, pad, pad);
        if (std::none_of(avoid.begin(), avoid.end(), [&kept](const QRectF& a) { return kept.intersects(a); })) {
            out.corner = corner;
            out.rect = r;
            break;
        }
    }
    if (out.corner < 0)
        return out;
    const double move = moveMs > 0 ? double(positionMs - moveFrom) / double(moveMs) : 1.0;
    if (move >= 1.0) {
        out.opacity = kFksCornerOpacity;
        out.settled = true;
        return out;
    }
    // From the card's logo to the corner, eased at both ends. It leaves the
    // card as visible as the card shows it then, and is never dimmer on the
    // way than at either end.
    const double e = ease(move);
    const QRectF from = fksIntroLogoRect(area);
    const auto mix = [e](double a, double b) { return a + (b - a) * e; };
    out.rect = QRectF(mix(from.left(), out.rect.left()), mix(from.top(), out.rect.top()),
                      mix(from.width(), out.rect.width()), mix(from.height(), out.rect.height()));
    const FksIntroState card = fksIntroStateAt(moveFrom, introMs);
    out.opacity = mix(card.fade * card.logo, kFksCornerOpacity);
    return out;
}

void paintFksCornerLogo(QPainter& p, const FksCornerLogo& logo)
{
    const QImage image = fksLogo();
    if (image.isNull() || logo.opacity <= 0 || logo.rect.isEmpty())
        return;
    p.save();
    p.setOpacity(logo.opacity);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);
    const double dpr = p.device() ? p.device()->devicePixelRatioF() : 1.0;
    const int pixels = int(std::lround(logo.rect.width() * dpr));
    if (logo.settled && pixels > 0) {
        // Settled: scaled once, well, for each size it is shown at (the
        // 512-pixel logo drawn straight at a tenth of its size would
        // shimmer). Painting is on the GUI thread alone; a few sizes are
        // kept (the player and the Song Maker's preview, on two screens).
        static QHash<QPair<int, int>, QImage> cache;
        const QPair<int, int> key(pixels, int(std::lround(dpr * 100)));
        auto found = cache.find(key);
        if (found == cache.end()) {
            if (cache.size() >= 8)
                cache.clear();
            QImage scaled = image.scaled(pixels, pixels, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            scaled.setDevicePixelRatio(dpr);
            found = cache.insert(key, scaled);
        }
        const QImage& scaled = *found;
        p.drawImage(QPointF(std::round(logo.rect.left() * dpr) / dpr, std::round(logo.rect.top() * dpr) / dpr),
                    scaled);
    } else {
        p.drawImage(logo.rect, image);
    }
    p.restore();
}

} // namespace lyrics
