#include "cdg/CdgEncoder.h"

#include <algorithm>
#include <map>

namespace cdg {

namespace {

constexpr std::uint8_t kCommandCdg = 0x09;
constexpr std::uint8_t kMemoryPreset = 1;
constexpr std::uint8_t kTileBlockNormal = 6;
constexpr std::uint8_t kLoadColorsLow = 30;
constexpr std::uint8_t kLoadColorsHigh = 31;
constexpr std::uint8_t kTileBlockXor = 38;

std::array<std::uint8_t, 24> instruction(std::uint8_t code)
{
    std::array<std::uint8_t, 24> p{};
    p[0] = kCommandCdg;
    p[1] = code;
    return p;
}

std::array<std::uint8_t, 24> tilePacket(bool xorMode, std::uint8_t color0, std::uint8_t color1, int row, int column,
                                        const std::array<std::uint8_t, 12>& bits)
{
    auto p = instruction(xorMode ? kTileBlockXor : kTileBlockNormal);
    p[4] = color0 & 0x0F;
    p[5] = color1 & 0x0F;
    p[6] = static_cast<std::uint8_t>(row & 0x1F);
    p[7] = static_cast<std::uint8_t>(column & 0x3F);
    for (int i = 0; i < 12; ++i)
        p[8 + i] = bits[i] & 0x3F;
    return p;
}

} // namespace

CdgEncoder::CdgEncoder()
    : m_screen(static_cast<std::size_t>(kWidth) * kHeight, 0)
{
}

std::int64_t CdgEncoder::packetTimeMs(std::size_t index)
{
    // CdgDecoder applies packet n once floor(t * 300 / 1000) >= n + 1.
    return (static_cast<std::int64_t>(index + 1) * 1000 + kPacketsPerSecond - 1) / kPacketsPerSecond;
}

std::size_t CdgEncoder::firstPacketAt(std::int64_t timeMs)
{
    if (timeMs <= 0)
        return 0;
    std::size_t n = static_cast<std::size_t>(timeMs * kPacketsPerSecond / 1000);
    while (n > 0 && packetTimeMs(n - 1) >= timeMs)
        --n;
    while (packetTimeMs(n) < timeMs)
        ++n;
    return n;
}

std::size_t CdgEncoder::place(std::int64_t notBeforeMs, const Packet& packet, int tileRow, int tileColumn)
{
    const int tile = tileRow * kTileColumns + tileColumn;
    std::size_t index = firstPacketAt(notBeforeMs);
    if (m_anyGlobal)
        index = std::max(index, m_globalAfter + 1);
    if (m_tileUsed[tile])
        index = std::max(index, m_tileAfter[tile] + 1);
    while (index < m_used.size() && m_used[index])
        ++index;
    if (index >= m_packets.size()) {
        m_packets.resize(index + 1);
        m_used.resize(index + 1, false);
    }
    m_packets[index] = packet;
    m_used[index] = true;
    m_tileAfter[tile] = index;
    m_tileUsed[tile] = true;
    return index;
}

std::size_t CdgEncoder::placeGlobal(std::int64_t notBeforeMs, const Packet& packet)
{
    // After every packet so far, so it changes nothing that comes before it.
    std::size_t index = std::max(firstPacketAt(notBeforeMs), m_packets.empty() ? 0 : m_packets.size());
    if (index >= m_packets.size()) {
        m_packets.resize(index + 1);
        m_used.resize(index + 1, false);
    }
    m_packets[index] = packet;
    m_used[index] = true;
    m_globalAfter = index;
    m_anyGlobal = true;
    return index;
}

std::size_t CdgEncoder::setPalette(std::int64_t notBeforeMs, const std::array<std::uint32_t, 16>& rgb)
{
    std::size_t last = 0;
    for (int half = 0; half < 2; ++half) {
        auto p = instruction(half == 0 ? kLoadColorsLow : kLoadColorsHigh);
        for (int i = 0; i < 8; ++i) {
            const std::uint32_t c = rgb[half * 8 + i];
            const std::uint8_t r = (c >> 20) & 0xF;
            const std::uint8_t g = (c >> 12) & 0xF;
            const std::uint8_t b = (c >> 4) & 0xF;
            p[4 + 2 * i] = static_cast<std::uint8_t>((r << 2) | (g >> 2));
            p[5 + 2 * i] = static_cast<std::uint8_t>(((g & 0x3) << 4) | b);
        }
        last = placeGlobal(notBeforeMs, p);
    }
    return last;
}

std::size_t CdgEncoder::clear(std::int64_t notBeforeMs, std::uint8_t color)
{
    auto p = instruction(kMemoryPreset);
    p[4] = color & 0x0F;
    std::fill(m_screen.begin(), m_screen.end(), static_cast<std::uint8_t>(color & 0x0F));
    return placeGlobal(notBeforeMs, p);
}

void CdgEncoder::drawTile(std::int64_t notBeforeMs, int row, int column, const Screen& screen)
{
    const int left = column * kTileWidth;
    const int top = row * kTileHeight;
    bool same = true;
    std::map<std::uint8_t, int> counts;
    for (int y = 0; y < kTileHeight; ++y) {
        for (int x = 0; x < kTileWidth; ++x) {
            const std::size_t at = static_cast<std::size_t>(top + y) * kWidth + left + x;
            const std::uint8_t want = screen[at] & 0x0F;
            same = same && want == m_screen[at];
            ++counts[want];
        }
    }
    if (same)
        return;
    std::vector<std::pair<int, std::uint8_t>> byCount;
    for (const auto& [color, n] : counts)
        byCount.emplace_back(-n, color);
    std::sort(byCount.begin(), byCount.end());
    const std::uint8_t base = byCount[0].second;
    const std::uint8_t second = byCount.size() > 1 ? byCount[1].second : base;
    const auto mask = [&](std::uint8_t color) {
        std::array<std::uint8_t, 12> bits{};
        for (int y = 0; y < kTileHeight; ++y) {
            for (int x = 0; x < kTileWidth; ++x) {
                if ((screen[static_cast<std::size_t>(top + y) * kWidth + left + x] & 0x0F) == color)
                    bits[y] |= static_cast<std::uint8_t>(1 << (kTileWidth - 1 - x));
            }
        }
        return bits;
    };
    // One plain block with the two commonest colours, then one XOR block for
    // each further colour (those pixels hold `base` after the plain block).
    place(notBeforeMs, tilePacket(false, base, second, row, column, mask(second)), row, column);
    for (std::size_t i = 2; i < byCount.size(); ++i) {
        const std::uint8_t color = byCount[i].second;
        place(notBeforeMs, tilePacket(true, 0, color ^ base, row, column, mask(color)), row, column);
    }
    for (int y = 0; y < kTileHeight; ++y) {
        for (int x = 0; x < kTileWidth; ++x) {
            const std::size_t at = static_cast<std::size_t>(top + y) * kWidth + left + x;
            m_screen[at] = screen[at] & 0x0F;
        }
    }
}

std::size_t CdgEncoder::drawScreen(std::int64_t notBeforeMs, const Screen& screen)
{
    if (screen.size() != m_screen.size())
        return m_packets.empty() ? 0 : m_packets.size() - 1;
    for (int row = 0; row < kTileRows; ++row) {
        for (int column = 0; column < kTileColumns; ++column)
            drawTile(notBeforeMs, row, column, screen);
    }
    std::size_t last = m_anyGlobal ? m_globalAfter : 0;
    for (int tile = 0; tile < kTileRows * kTileColumns; ++tile) {
        if (m_tileUsed[tile])
            last = std::max(last, m_tileAfter[tile]);
    }
    return last;
}

int CdgEncoder::recolour(std::int64_t notBeforeMs, int tileColumn, int firstRow, int lastRow, std::uint8_t from,
                         std::uint8_t to)
{
    const int left = tileColumn * kTileWidth;
    return recolourSpan(notBeforeMs, tileColumn, firstRow, lastRow, left, left + kTileWidth, from, to);
}

int CdgEncoder::recolourSpan(std::int64_t notBeforeMs, int tileColumn, int firstRow, int lastRow, int firstX,
                             int endX, std::uint8_t from, std::uint8_t to)
{
    if (tileColumn < 0 || tileColumn >= kTileColumns || from == to)
        return 0;
    const int left = tileColumn * kTileWidth;
    firstX = std::max(firstX, left);
    endX = std::min(endX, left + kTileWidth);
    int written = 0;
    for (int row = std::max(0, firstRow); row <= std::min(lastRow, kTileRows - 1); ++row) {
        const int top = row * kTileHeight;
        std::array<std::uint8_t, 12> bits{};
        bool any = false;
        for (int y = 0; y < kTileHeight; ++y) {
            for (int x = firstX; x < endX; ++x) {
                std::uint8_t& pixel = m_screen[static_cast<std::size_t>(top + y) * kWidth + x];
                if (pixel == (from & 0x0F)) {
                    bits[y] |= static_cast<std::uint8_t>(1 << (kTileWidth - 1 - (x - left)));
                    pixel = to & 0x0F;
                    any = true;
                }
            }
        }
        if (!any)
            continue;
        const std::size_t index = place(notBeforeMs, tilePacket(true, 0, (from ^ to) & 0x0F, row, tileColumn, bits),
                                        row, tileColumn);
        m_latenessMs = std::max(m_latenessMs, packetTimeMs(index) - notBeforeMs);
        ++written;
    }
    return written;
}

std::vector<std::uint8_t> CdgEncoder::finish(std::int64_t durationMs) const
{
    const std::size_t total = std::max(m_packets.size(), firstPacketAt(durationMs) + 1);
    std::vector<std::uint8_t> out(total * 24, 0);
    for (std::size_t i = 0; i < m_packets.size(); ++i) {
        if (m_used[i])
            std::copy(m_packets[i].begin(), m_packets[i].end(), out.begin() + static_cast<std::ptrdiff_t>(i * 24));
    }
    return out;
}

} // namespace cdg
