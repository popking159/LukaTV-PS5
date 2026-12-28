#include "qr.hpp"

#include <algorithm>
#include <array>
#include <cstring>

namespace luka
{
namespace
{

// ECC Level M parameters for QR versions 1..10 (ISO/IEC 18004)
struct VersionInfo
{
    int total_codewords;
    int ec_per_block;
    int g1_blocks;
    int g1_data;
    int g2_blocks;
    int g2_data;
};

constexpr std::array<VersionInfo, 11> kVerM{{
    {0, 0, 0, 0, 0, 0},          // 0 unused
    {26, 10, 1, 16, 0, 0},       // V1: max 14 bytes
    {44, 16, 1, 28, 0, 0},       // V2: max 26 bytes
    {70, 26, 1, 44, 0, 0},       // V3: max 42 bytes
    {100, 18, 2, 32, 0, 0},      // V4: max 62 bytes
    {134, 24, 2, 43, 0, 0},      // V5: max 84 bytes
    {172, 16, 4, 27, 0, 0},      // V6: max 106 bytes
    {196, 18, 4, 31, 0, 0},      // V7: max 122 bytes
    {242, 22, 2, 38, 2, 39},     // V8: max 152 bytes
    {292, 22, 3, 36, 2, 37},     // V9: max 180 bytes
    {346, 26, 4, 43, 1, 44},     // V10: max 213 bytes
}};

constexpr std::array<std::array<int, 3>, 11> kAlignPos{{
    {{0, 0, 0}},
    {{0, 0, 0}},
    {{6, 18, 0}},
    {{6, 22, 0}},
    {{6, 26, 0}},
    {{6, 30, 0}},
    {{6, 34, 0}},
    {{6, 22, 38}},
    {{6, 24, 42}},
    {{6, 26, 46}},
    {{6, 28, 50}},
}};

std::uint8_t gf_mul(std::uint8_t a, std::uint8_t b) noexcept
{
    std::uint8_t r = 0;
    for (int i = 0; i < 8; ++i)
    {
        if (b & 1u) r ^= a;
        bool hi = (a & 0x80u) != 0;
        a <<= 1;
        if (hi) a ^= 0x1Du;
        b >>= 1;
    }
    return r;
}

std::vector<std::uint8_t> rs_divisor(int degree)
{
    std::vector<std::uint8_t> result(static_cast<std::size_t>(degree), 0);
    result.back() = 1;
    std::uint8_t root = 1;
    for (int i = 0; i < degree; ++i)
    {
        for (int j = 0; j < degree; ++j)
        {
            result[static_cast<std::size_t>(j)] = gf_mul(result[static_cast<std::size_t>(j)], root);
            if (j + 1 < degree)
                result[static_cast<std::size_t>(j)] ^= result[static_cast<std::size_t>(j + 1)];
        }
        root = gf_mul(root, 2);
    }
    return result;
}

std::vector<std::uint8_t> rs_remainder(const std::vector<std::uint8_t> &data,
                                       const std::vector<std::uint8_t> &div)
{
    std::vector<std::uint8_t> rem(div.size(), 0);
    for (std::uint8_t b : data)
    {
        std::uint8_t factor = static_cast<std::uint8_t>(b ^ rem[0]);
        rem.erase(rem.begin());
        rem.push_back(0);
        for (std::size_t i = 0; i < div.size(); ++i)
        {
            rem[i] ^= gf_mul(div[i], factor);
        }
    }
    return rem;
}

void push_bits(std::vector<std::uint8_t> &bits, std::uint32_t val, int len)
{
    for (int i = len - 1; i >= 0; --i)
    {
        bits.push_back(static_cast<std::uint8_t>((val >> i) & 1u));
    }
}

void set_func(QrMatrix &qr, std::vector<std::uint8_t> &is_func, int x, int y, bool dark)
{
    if (x < 0 || y < 0 || x >= qr.size || y >= qr.size) return;
    std::size_t idx = static_cast<std::size_t>(y * qr.size + x);
    qr.modules[idx] = dark ? 1u : 0u;
    is_func[idx] = 1u;
}

void draw_finder(QrMatrix &qr, std::vector<std::uint8_t> &is_func, int cx, int cy)
{
    for (int dy = -4; dy <= 4; ++dy)
    {
        for (int dx = -4; dx <= 4; ++dx)
        {
            int dist = std::max(std::abs(dx), std::abs(dy));
            bool dark = (dist != 2 && dist != 4);
            set_func(qr, is_func, cx + dx, cy + dy, dark);
        }
    }
}

void draw_alignment(QrMatrix &qr, std::vector<std::uint8_t> &is_func, int cx, int cy)
{
    for (int dy = -2; dy <= 2; ++dy)
    {
        for (int dx = -2; dx <= 2; ++dx)
        {
            int dist = std::max(std::abs(dx), std::abs(dy));
            set_func(qr, is_func, cx + dx, cy + dy, dist != 1);
        }
    }
}

void draw_format(QrMatrix &qr, std::vector<std::uint8_t> &is_func, int mask)
{
    // ECC Level M = 0b00
    int data = (0 << 3) | mask;
    int rem = data;
    for (int i = 0; i < 10; ++i)
        rem = (rem << 1) ^ ((rem >> 9) * 0x537);
    int bits = ((data << 10) | rem) ^ 0x5412;

    auto bit = [&](int i) { return ((bits >> i) & 1) != 0; };

    for (int i = 0; i <= 5; ++i) set_func(qr, is_func, 8, i, bit(i));
    set_func(qr, is_func, 8, 7, bit(6));
    set_func(qr, is_func, 8, 8, bit(7));
    set_func(qr, is_func, 7, 8, bit(8));
    for (int i = 9; i < 15; ++i) set_func(qr, is_func, 14 - i, 8, bit(i));

    for (int i = 0; i < 8; ++i) set_func(qr, is_func, qr.size - 1 - i, 8, bit(i));
    for (int i = 8; i < 15; ++i) set_func(qr, is_func, 8, qr.size - 15 + i, bit(i));
    set_func(qr, is_func, 8, qr.size - 8, true); // dark module
}

void draw_version(QrMatrix &qr, std::vector<std::uint8_t> &is_func, int ver)
{
    if (ver < 7) return;
    int rem = ver;
    for (int i = 0; i < 12; ++i)
        rem = (rem << 1) ^ ((rem >> 11) * 0x1F25);
    int bits = (ver << 12) | rem;
    for (int i = 0; i < 18; ++i)
    {
        bool dark = ((bits >> i) & 1) != 0;
        int a = qr.size - 11 + i % 3;
        int b = i / 3;
        set_func(qr, is_func, a, b, dark);
        set_func(qr, is_func, b, a, dark);
    }
}

void apply_mask(QrMatrix &qr, const std::vector<std::uint8_t> &is_func, int mask)
{
    for (int y = 0; y < qr.size; ++y)
    {
        for (int x = 0; x < qr.size; ++x)
        {
            std::size_t idx = static_cast<std::size_t>(y * qr.size + x);
            if (is_func[idx]) continue;
            bool inv = false;
            switch (mask)
            {
            case 0: inv = ((x + y) % 2) == 0; break;
            case 1: inv = (y % 2) == 0; break;
            case 2: inv = (x % 3) == 0; break;
            case 3: inv = ((x + y) % 3) == 0; break;
            case 4: inv = ((x / 3 + y / 2) % 2) == 0; break;
            case 5: inv = ((x * y) % 2 + (x * y) % 3) == 0; break;
            case 6: inv = (((x * y) % 2 + (x * y) % 3) % 2) == 0; break;
            case 7: inv = (((x + y) % 2 + (x * y) % 3) % 2) == 0; break;
            }
            if (inv) qr.modules[idx] ^= 1u;
        }
    }
}

int penalty_score(const QrMatrix &qr)
{
    int pen = 0;
    int s = qr.size;
    // Rule 1: runs of 5+
    for (int y = 0; y < s; ++y)
    {
        int run = 1;
        for (int x = 1; x < s; ++x)
        {
            if (qr.at(x, y) == qr.at(x - 1, y))
            {
                ++run;
                if (run == 5) pen += 3;
                else if (run > 5) pen += 1;
            }
            else
                run = 1;
        }
    }
    for (int x = 0; x < s; ++x)
    {
        int run = 1;
        for (int y = 1; y < s; ++y)
        {
            if (qr.at(x, y) == qr.at(x, y - 1))
            {
                ++run;
                if (run == 5) pen += 3;
                else if (run > 5) pen += 1;
            }
            else
                run = 1;
        }
    }
    // Rule 2: 2x2 blocks
    for (int y = 0; y < s - 1; ++y)
    {
        for (int x = 0; x < s - 1; ++x)
        {
            bool c = qr.at(x, y);
            if (qr.at(x + 1, y) == c && qr.at(x, y + 1) == c && qr.at(x + 1, y + 1) == c)
                pen += 3;
        }
    }
    // Rule 4: dark ratio
    int dark = 0;
    for (std::uint8_t m : qr.modules) dark += m;
    int total = s * s;
    int k = std::abs(dark * 20 - total * 10) / total;
    pen += k * 10;
    return pen;
}

} // namespace

QrMatrix generate_qr_code(std::string_view text)
{
    int ver = 0;
    for (int v = 1; v <= 10; ++v)
    {
        const auto &vi = kVerM[static_cast<std::size_t>(v)];
        int data_cw = vi.g1_blocks * vi.g1_data + vi.g2_blocks * vi.g2_data;
        int hdr_bits = 4 + (v <= 9 ? 8 : 16);
        int cap_bytes = (data_cw * 8 - hdr_bits) / 8;
        if (static_cast<int>(text.size()) <= cap_bytes)
        {
            ver = v;
            break;
        }
    }
    if (ver == 0) return {};

    const auto &vi = kVerM[static_cast<std::size_t>(ver)];
    int data_cw = vi.g1_blocks * vi.g1_data + vi.g2_blocks * vi.g2_data;

    std::vector<std::uint8_t> bits;
    push_bits(bits, 0b0100, 4); // Byte mode
    push_bits(bits, static_cast<std::uint32_t>(text.size()), ver <= 9 ? 8 : 16);
    for (char c : text) push_bits(bits, static_cast<std::uint8_t>(c), 8);

    int max_bits = data_cw * 8;
    int term = std::min(4, max_bits - static_cast<int>(bits.size()));
    for (int i = 0; i < term; ++i) bits.push_back(0);
    while ((bits.size() % 8) != 0) bits.push_back(0);

    std::vector<std::uint8_t> data;
    data.reserve(static_cast<std::size_t>(data_cw));
    for (std::size_t i = 0; i < bits.size(); i += 8)
    {
        std::uint8_t b = 0;
        for (int j = 0; j < 8; ++j) b = static_cast<std::uint8_t>((b << 1) | bits[i + j]);
        data.push_back(b);
    }
    const std::uint8_t pads[2] = {0xEC, 0x11};
    for (std::size_t i = 0; static_cast<int>(data.size()) < data_cw; ++i)
        data.push_back(pads[i & 1u]);

    // Split into blocks & compute RS ECC
    auto div = rs_divisor(vi.ec_per_block);
    std::vector<std::vector<std::uint8_t>> dblocks;
    std::vector<std::vector<std::uint8_t>> eblocks;
    std::size_t off = 0;
    for (int b = 0; b < vi.g1_blocks; ++b)
    {
        std::vector<std::uint8_t> blk(data.begin() + off, data.begin() + off + vi.g1_data);
        off += static_cast<std::size_t>(vi.g1_data);
        eblocks.push_back(rs_remainder(blk, div));
        dblocks.push_back(std::move(blk));
    }
    for (int b = 0; b < vi.g2_blocks; ++b)
    {
        std::vector<std::uint8_t> blk(data.begin() + off, data.begin() + off + vi.g2_data);
        off += static_cast<std::size_t>(vi.g2_data);
        eblocks.push_back(rs_remainder(blk, div));
        dblocks.push_back(std::move(blk));
    }

    // Interleave data then ECC
    std::vector<std::uint8_t> stream;
    std::size_t max_dlen = static_cast<std::size_t>(std::max(vi.g1_data, vi.g2_data));
    for (std::size_t i = 0; i < max_dlen; ++i)
        for (const auto &blk : dblocks)
            if (i < blk.size()) stream.push_back(blk[i]);
    for (int i = 0; i < vi.ec_per_block; ++i)
        for (const auto &blk : eblocks)
            stream.push_back(blk[static_cast<std::size_t>(i)]);

    QrMatrix qr;
    qr.size = ver * 4 + 17;
    qr.modules.assign(static_cast<std::size_t>(qr.size * qr.size), 0);
    std::vector<std::uint8_t> is_func(static_cast<std::size_t>(qr.size * qr.size), 0);

    // Timing patterns
    for (int i = 0; i < qr.size; ++i)
    {
        set_func(qr, is_func, 6, i, (i % 2) == 0);
        set_func(qr, is_func, i, 6, (i % 2) == 0);
    }
    // Finder patterns
    draw_finder(qr, is_func, 3, 3);
    draw_finder(qr, is_func, qr.size - 4, 3);
    draw_finder(qr, is_func, 3, qr.size - 4);
    // Alignment patterns
    const auto &ap = kAlignPos[static_cast<std::size_t>(ver)];
    for (int ay : ap)
    {
        if (ay == 0) continue;
        for (int ax : ap)
        {
            if (ax == 0) continue;
            if ((ax == 6 && ay == 6) || (ax == 6 && ay == qr.size - 7) ||
                (ax == qr.size - 7 && ay == 6))
                continue;
            draw_alignment(qr, is_func, ax, ay);
        }
    }
    draw_format(qr, is_func, 0);
    draw_version(qr, is_func, ver);

    // Zig-zag codeword placement
    std::size_t bit_idx = 0;
    std::size_t total_bits = stream.size() * 8;
    for (int right = qr.size - 1; right >= 1; right -= 2)
    {
        if (right == 6) right = 5;
        for (int vert = 0; vert < qr.size; ++vert)
        {
            for (int j = 0; j < 2; ++j)
            {
                int x = right - j;
                bool upward = ((right + 1) & 2) == 0;
                int y = upward ? (qr.size - 1 - vert) : vert;
                std::size_t idx = static_cast<std::size_t>(y * qr.size + x);
                if (!is_func[idx] && bit_idx < total_bits)
                {
                    bool dark = ((stream[bit_idx >> 3] >> (7 - (bit_idx & 7))) & 1u) != 0;
                    qr.modules[idx] = dark ? 1u : 0u;
                    ++bit_idx;
                }
            }
        }
    }

    // Choose best mask 0..7
    int best_mask = 0;
    int best_pen = 1 << 30;
    QrMatrix best_qr = qr;
    for (int m = 0; m < 8; ++m)
    {
        QrMatrix cand = qr;
        apply_mask(cand, is_func, m);
        draw_format(cand, is_func, m);
        int pen = penalty_score(cand);
        if (pen < best_pen)
        {
            best_pen = pen;
            best_mask = m;
            best_qr = std::move(cand);
        }
    }
    (void)best_mask;
    return best_qr;
}

} // namespace luka
