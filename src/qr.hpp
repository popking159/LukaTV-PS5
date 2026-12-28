#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

namespace luka
{

// Self-contained QR Code encoder (Byte mode, ECC level M, versions 1-10)
struct QrMatrix
{
    int size{0};
    std::vector<std::uint8_t> modules; // 1 = dark, 0 = light

    bool at(int x, int y) const noexcept
    {
        if (x < 0 || y < 0 || x >= size || y >= size) return false;
        return modules[static_cast<std::size_t>(y * size + x)] != 0;
    }
};

QrMatrix generate_qr_code(std::string_view text);

} // namespace luka
