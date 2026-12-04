#pragma once

#include "lyrics/ModernLyrics.h"

#include <QColor>
#include <QRectF>

class QPainter;

// Paints the modern lyrics screen (dark background, white lyrics turning gold
// as they are sung, countdown dots before entrances) for one audio position,
// at whatever size and pixel density the painter has: text is drawn, not
// scaled, so it stays crisp. Shows nothing ahead of positionMs: a word turns
// gold only as far as the audio has reached.
namespace lyrics {

struct PaintColours {
    QColor backgroundTop{0x0b, 0x0d, 0x12};
    QColor backgroundBottom{0x17, 0x1a, 0x23};
    QColor upcoming{0xf5, 0xf5, 0xf2};
    QColor sung{0xe8, 0xb8, 0x4a};
    QColor dim{0x9a, 0x9e, 0xa8};
};

// What is on screen at a position (also used by tests).
struct ScreenState {
    int firstLine = -1;      // index of the topmost lyric line shown, -1: none
    int lineCount = 0;       // lyric lines shown
    int countIn = -1;        // count-in whose dots are shown, -1: none
    int dotsLeft = 0;        // dots still shown
    bool titlePage = false;
    bool instrumental = false;
};

ScreenState screenAt(const ModernLyrics& lyrics, qint64 positionMs);

// How far (0..1) a word is sung at positionMs.
double wordProgress(const Word& word, qint64 positionMs);

void paintLyrics(QPainter& painter, const QRectF& area, const ModernLyrics& lyrics, qint64 positionMs,
                 const PaintColours& colours = {});

} // namespace lyrics
