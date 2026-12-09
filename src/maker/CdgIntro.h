#pragma once

#include <QImage>
#include <QtGlobal>

#include <array>
#include <cstdint>

namespace cdg {
class CdgEncoder;
}

// The FKS opening on a CD+G screen (the CD+G half of a song made by the Song
// Maker with the opening on): the approved microphone logo, "FKS" and
// "FRANKIE'S KARAOKE STUDIO" in black and gold, made only of the instructions
// every CD+G player knows (memory preset, colour tables, tile blocks).
//
// The picture is drawn while its colours are still black, then brought up by
// changing only the colour table (two packets a step, so the fades cost
// almost nothing of the stream's 300 packets a second): first the logo, then
// the name; at the end everything fades to black. All of it is finished
// before lengthMs, when the song's own screen begins.
namespace maker {

// Writes the opening into an encoder that has nothing in it yet. It starts
// at 0 and ends before lengthMs (lyrics::kFksIntroMs).
void drawFksIntro(cdg::CdgEncoder& encoder, qint64 lengthMs);

// For tests and the design document.
struct CdgIntroPicture {
    QImage indices;                       // 300 x 216, Format_Indexed8, colour indices 0..15
    std::array<std::uint32_t, 16> colours{};  // as shown once faded in (0xRRGGBB)
};
CdgIntroPicture cdgIntroPicture();

} // namespace maker
