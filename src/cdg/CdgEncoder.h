#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace cdg {

// Writes a CD+G subcode stream (the .cdg half of an MP3+CDG pair) from screen
// changes, for songs made by the Karaoke Song Maker.
//
// Timing: the stream has 300 packets a second and CdgDecoder applies packet n
// once the audio position reaches (n + 1) / 300 s. Every change is placed in
// the first free packet that is not earlier than the time asked for, so what
// is drawn never appears before its moment; it may appear slightly later when
// many changes are due together (lateness() says by how much at worst).
//
// Order: packets touching the same tile keep the order in which they were
// asked for, and a clear comes after everything before it, so changes in
// different parts of the screen may interleave without changing the result.
//
// The encoder keeps its own copy of the screen (what the decoder will show
// once every packet so far has been applied), which is what recolour() and
// drawScreen() compare against.
class CdgEncoder {
public:
    static constexpr int kWidth = 300;
    static constexpr int kHeight = 216;
    static constexpr int kTileWidth = 6;
    static constexpr int kTileHeight = 12;
    static constexpr int kTileColumns = kWidth / kTileWidth;  // 50
    static constexpr int kTileRows = kHeight / kTileHeight;   // 18
    static constexpr int kPacketsPerSecond = 300;

    using Screen = std::vector<std::uint8_t>;  // kWidth * kHeight colour indices

    CdgEncoder();

    // The first packet at which a change asked for at timeMs may be placed:
    // the decoder applies it no earlier than timeMs.
    static std::size_t firstPacketAt(std::int64_t timeMs);
    // When the decoder applies packet `index`.
    static std::int64_t packetTimeMs(std::size_t index);

    // Sets the 16 colours (0xRRGGBB; 4 bits per component are kept).
    // Returns the index of the last packet written.
    std::size_t setPalette(std::int64_t notBeforeMs, const std::array<std::uint32_t, 16>& rgb);

    // Fills the whole screen (border included) with one colour.
    std::size_t clear(std::int64_t notBeforeMs, std::uint8_t color);

    // Draws every tile of `screen` that differs from the current screen.
    // Returns the index of the last packet this call wrote (when nothing
    // differed: the first packet allowed at notBeforeMs).
    std::size_t drawScreen(std::int64_t notBeforeMs, const Screen& screen);

    // In the tiles of column `tileColumn`, rows firstRow..lastRow, turns every
    // pixel of colour `from` into `to` (one XOR packet per tile that has any).
    // Returns the number of packets written.
    int recolour(std::int64_t notBeforeMs, int tileColumn, int firstRow, int lastRow, std::uint8_t from,
                 std::uint8_t to);

    // Like recolour() but only the pixels from x = firstX up to (not
    // including) endX inside that tile column.
    int recolourSpan(std::int64_t notBeforeMs, int tileColumn, int firstRow, int lastRow, int firstX, int endX,
                     std::uint8_t from, std::uint8_t to);

    const Screen& screen() const { return m_screen; }
    // Worst delay between a change's requested time and the packet it got.
    std::int64_t latenessMs() const { return m_latenessMs; }
    std::size_t packetCount() const { return m_packets.size(); }

    // The stream, at least durationMs long (padded with empty packets).
    std::vector<std::uint8_t> finish(std::int64_t durationMs) const;

private:
    using Packet = std::array<std::uint8_t, 24>;
    std::size_t place(std::int64_t notBeforeMs, const Packet& packet, int tileRow, int tileColumn);
    std::size_t placeGlobal(std::int64_t notBeforeMs, const Packet& packet);
    void drawTile(std::int64_t notBeforeMs, int row, int column, const Screen& screen);

    std::vector<Packet> m_packets;
    std::vector<bool> m_used;
    // Index after which a packet for this tile may go (order per tile).
    std::array<std::size_t, kTileRows * kTileColumns> m_tileAfter{};
    std::size_t m_globalAfter = 0;  // after the last clear/palette: everything goes later
    bool m_anyGlobal = false;
    std::array<bool, kTileRows * kTileColumns> m_tileUsed{};
    Screen m_screen;
    std::int64_t m_latenessMs = 0;
    std::size_t m_callLast = 0;  // last packet placed by the current drawScreen()
};

} // namespace cdg
