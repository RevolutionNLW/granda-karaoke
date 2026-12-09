#include "lyrics/FksIntro.h"

#include <QFont>
#include <QGuiApplication>
#include <QLinearGradient>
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

void paintFksIntro(QPainter& p, const QRectF& area, qint64 positionMs, qint64 lengthMs)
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
    if (!logo.isNull() && s.logo > 0) {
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

} // namespace lyrics
