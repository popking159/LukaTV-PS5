#include "renderer.hpp"
#include "http_client.hpp"
#include "ps5_platform.hpp"

#include <ft2build.h>
#include FT_FREETYPE_H

#include <jpeglib.h>
#include <png.h>
#include <csetjmp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>

namespace luka
{
namespace
{

inline std::uint32_t blend_px(std::uint32_t dst, std::uint32_t src) noexcept
{
    std::uint32_t sa = (src >> 24) & 0xFFu;
    if (sa == 0) return dst;
    if (sa == 255) return src;
    std::uint32_t inv = 255u - sa;
    std::uint32_t sr = src & 0xFFu;
    std::uint32_t sg = (src >> 8) & 0xFFu;
    std::uint32_t sb = (src >> 16) & 0xFFu;
    std::uint32_t dr = dst & 0xFFu;
    std::uint32_t dg = (dst >> 8) & 0xFFu;
    std::uint32_t db = (dst >> 16) & 0xFFu;
    std::uint32_t r = (sr * sa + dr * inv + 127u) / 255u;
    std::uint32_t g = (sg * sa + dg * inv + 127u) / 255u;
    std::uint32_t b = (sb * sa + db * inv + 127u) / 255u;
    return rgba(static_cast<std::uint8_t>(r), static_cast<std::uint8_t>(g),
                static_cast<std::uint8_t>(b), 255u);
}

inline std::uint32_t blend_px_alpha(std::uint32_t dst, std::uint32_t src, std::uint32_t extra_a) noexcept
{
    std::uint32_t sa = (((src >> 24) & 0xFFu) * extra_a + 127u) / 255u;
    if (sa == 0) return dst;
    std::uint32_t c = (src & 0x00FFFFFFu) | (sa << 24);
    return blend_px(dst, c);
}

std::vector<std::uint32_t> utf8_to_cp(const std::string &s)
{
    std::vector<std::uint32_t> out;
    out.reserve(s.size());
    std::size_t i = 0;
    while (i < s.size())
    {
        unsigned char c = static_cast<unsigned char>(s[i]);
        std::uint32_t cp = 0;
        if (c < 0x80u)
        {
            cp = c;
            ++i;
        }
        else if ((c & 0xE0u) == 0xC0u && i + 1 < s.size())
        {
            cp = ((c & 0x1Fu) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3Fu);
            i += 2;
        }
        else if ((c & 0xF0u) == 0xE0u && i + 2 < s.size())
        {
            cp = ((c & 0x0Fu) << 12) |
                 ((static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 6) |
                 (static_cast<unsigned char>(s[i + 2]) & 0x3Fu);
            i += 3;
        }
        else if ((c & 0xF8u) == 0xF0u && i + 3 < s.size())
        {
            cp = ((c & 0x07u) << 18) |
                 ((static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 12) |
                 ((static_cast<unsigned char>(s[i + 2]) & 0x3Fu) << 6) |
                 (static_cast<unsigned char>(s[i + 3]) & 0x3Fu);
            i += 4;
        }
        else
        {
            cp = '?';
            ++i;
        }
        out.push_back(cp);
    }
    return out;
}

bool is_arabic_cp(std::uint32_t cp) noexcept
{
    return (cp >= 0x0600u && cp <= 0x06FFu) ||
           (cp >= 0x0750u && cp <= 0x077Fu) ||
           (cp >= 0xFB50u && cp <= 0xFDFFu) ||
           (cp >= 0xFE70u && cp <= 0xFEFFu);
}

// Arabic presentation forms-B table: {isolated, final, initial, medial}
struct ArForm
{
    std::uint32_t base;
    std::uint32_t iso, fin, ini, med;
};

constexpr ArForm kArForms[] = {
    {0x0621, 0xFE80, 0x0000, 0x0000, 0x0000}, // hamza
    {0x0622, 0xFE81, 0xFE82, 0x0000, 0x0000}, // alef madda
    {0x0623, 0xFE83, 0xFE84, 0x0000, 0x0000}, // alef hamza above
    {0x0624, 0xFE85, 0xFE86, 0x0000, 0x0000}, // waw hamza
    {0x0625, 0xFE87, 0xFE88, 0x0000, 0x0000}, // alef hamza below
    {0x0626, 0xFE89, 0xFE8A, 0xFE8B, 0xFE8C}, // yeh hamza
    {0x0627, 0xFE8D, 0xFE8E, 0x0000, 0x0000}, // alef
    {0x0628, 0xFE8F, 0xFE90, 0xFE91, 0xFE92}, // beh
    {0x0629, 0xFE93, 0xFE94, 0x0000, 0x0000}, // teh marbuta
    {0x062A, 0xFE95, 0xFE96, 0xFE97, 0xFE98}, // teh
    {0x062B, 0xFE99, 0xFE9A, 0xFE9B, 0xFE9C}, // theh
    {0x062C, 0xFE9D, 0xFE9E, 0xFE9F, 0xFEA0}, // jeem
    {0x062D, 0xFEA1, 0xFEA2, 0xFEA3, 0xFEA4}, // hah
    {0x062E, 0xFEA5, 0xFEA6, 0xFEA7, 0xFEA8}, // khah
    {0x062F, 0xFEA9, 0xFEAA, 0x0000, 0x0000}, // dal
    {0x0630, 0xFEAB, 0xFEAC, 0x0000, 0x0000}, // thal
    {0x0631, 0xFEAD, 0xFEAE, 0x0000, 0x0000}, // reh
    {0x0632, 0xFEAF, 0xFEB0, 0x0000, 0x0000}, // zain
    {0x0633, 0xFEB1, 0xFEB2, 0xFEB3, 0xFEB4}, // seen
    {0x0634, 0xFEB5, 0xFEB6, 0xFEB7, 0xFEB8}, // sheen
    {0x0635, 0xFEB9, 0xFEBA, 0xFEBB, 0xFEBC}, // sad
    {0x0636, 0xFEBD, 0xFEBE, 0xFEBF, 0xFEC0}, // dad
    {0x0637, 0xFEC1, 0xFEC2, 0xFEC3, 0xFEC4}, // tah
    {0x0638, 0xFEC5, 0xFEC6, 0xFEC7, 0xFEC8}, // zah
    {0x0639, 0xFEC9, 0xFECA, 0xFECB, 0xFECC}, // ain
    {0x063A, 0xFECD, 0xFECE, 0xFECF, 0xFED0}, // ghain
    {0x0641, 0xFED1, 0xFED2, 0xFED3, 0xFED4}, // feh
    {0x0642, 0xFED5, 0xFED6, 0xFED7, 0xFED8}, // qaf
    {0x0643, 0xFED9, 0xFEDA, 0xFEDB, 0xFEDC}, // kaf
    {0x0644, 0xFEDD, 0xFEDE, 0xFEDF, 0xFEE0}, // lam
    {0x0645, 0xFEE1, 0xFEE2, 0xFEE3, 0xFEE4}, // meem
    {0x0646, 0xFEE5, 0xFEE6, 0xFEE7, 0xFEE8}, // noon
    {0x0647, 0xFEE9, 0xFEEA, 0xFEEB, 0xFEEC}, // heh
    {0x0648, 0xFEED, 0xFEEE, 0x0000, 0x0000}, // waw
    {0x0649, 0xFEEF, 0xFEF0, 0x0000, 0x0000}, // alef maksura
    {0x064A, 0xFEF1, 0xFEF2, 0xFEF3, 0xFEF4}, // yeh
};

const ArForm *find_ar_form(std::uint32_t cp) noexcept
{
    for (const auto &f : kArForms)
        if (f.base == cp) return &f;
    return nullptr;
}

std::vector<std::uint32_t> shape_and_bidi(const std::vector<std::uint32_t> &cps)
{
    bool has_ar = false;
    for (std::uint32_t cp : cps)
    {
        if (is_arabic_cp(cp))
        {
            has_ar = true;
            break;
        }
    }
    if (!has_ar) return cps;

    // Shape Arabic letters contextually (with Lam-Alef ligatures)
    std::vector<std::uint32_t> shaped;
    shaped.reserve(cps.size());
    for (std::size_t i = 0; i < cps.size(); ++i)
    {
        std::uint32_t c = cps[i];
        if (c == 0x0644u && i + 1 < cps.size())
        {
            std::uint32_t nxt = cps[i + 1];
            std::uint32_t lig_iso = 0, lig_fin = 0;
            if (nxt == 0x0622u) { lig_iso = 0xFEF5u; lig_fin = 0xFEF6u; }
            else if (nxt == 0x0623u) { lig_iso = 0xFEF7u; lig_fin = 0xFEF8u; }
            else if (nxt == 0x0625u) { lig_iso = 0xFEF9u; lig_fin = 0xFEFAu; }
            else if (nxt == 0x0627u) { lig_iso = 0xFEFBu; lig_fin = 0xFEFCu; }
            if (lig_iso != 0)
            {
                bool prev_conn = false;
                if (i > 0)
                {
                    const ArForm *pf = find_ar_form(cps[i - 1]);
                    prev_conn = pf && (pf->ini != 0 || pf->med != 0);
                }
                shaped.push_back(prev_conn ? lig_fin : lig_iso);
                ++i;
                continue;
            }
        }
        const ArForm *f = find_ar_form(c);
        if (!f)
        {
            shaped.push_back(c);
            continue;
        }
        bool prev_conn = false;
        if (i > 0)
        {
            const ArForm *pf = find_ar_form(cps[i - 1]);
            prev_conn = pf && pf->ini != 0;
        }
        bool next_conn = false;
        if (i + 1 < cps.size())
        {
            const ArForm *nf = find_ar_form(cps[i + 1]);
            next_conn = nf && nf->fin != 0;
        }
        if (prev_conn && next_conn && f->med) shaped.push_back(f->med);
        else if (prev_conn && f->fin) shaped.push_back(f->fin);
        else if (next_conn && f->ini) shaped.push_back(f->ini);
        else shaped.push_back(f->iso);
    }

    // Reverse whole line for RTL visual order, while keeping embedded LTR runs (Latin/digits) forward
    std::vector<std::uint32_t> rev(shaped.rbegin(), shaped.rend());
    auto is_ltr = [](std::uint32_t cp) {
        return (cp >= '0' && cp <= '9') || (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z');
    };
    std::size_t i = 0;
    while (i < rev.size())
    {
        if (is_ltr(rev[i]))
        {
            std::size_t j = i;
            while (j < rev.size() && (is_ltr(rev[j]) || rev[j] == '.' || rev[j] == ':' || rev[j] == '-' || rev[j] == '/'))
                ++j;
            std::reverse(rev.begin() + static_cast<std::ptrdiff_t>(i),
                         rev.begin() + static_cast<std::ptrdiff_t>(j));
            i = j;
        }
        else
        {
            ++i;
        }
    }
    return rev;
}

struct PngMemReader
{
    const std::uint8_t *data;
    std::size_t size;
    std::size_t pos;
};

void png_read_mem(png_structp png, png_bytep out, png_size_t len)
{
    auto *r = static_cast<PngMemReader *>(png_get_io_ptr(png));
    if (r->pos + len > r->size)
    {
        std::memset(out, 0, len);
        return;
    }
    std::memcpy(out, r->data + r->pos, len);
    r->pos += len;
}

struct JpegErrMgr
{
    jpeg_error_mgr pub;
    jmp_buf env;
};

void jpeg_err_exit(j_common_ptr cinfo)
{
    auto *err = reinterpret_cast<JpegErrMgr *>(cinfo->err);
    longjmp(err->env, 1);
}

} // namespace

Renderer::~Renderer()
{
    shutdown();
}

bool Renderer::init(std::uint32_t *framebuffer, int w, int h,
                    const std::string &regular_font_path,
                    const std::string &bold_font_path)
{
    fb_ = framebuffer;
    w_ = w;
    h_ = h;

    FT_Library lib = nullptr;
    if (FT_Init_FreeType(&lib) != 0) return false;
    ft_lib_ = lib;

    FT_Face reg = nullptr;
    if (FT_New_Face(lib, regular_font_path.c_str(), 0, &reg) == 0)
        ft_regular_ = reg;

    FT_Face bold = nullptr;
    if (FT_New_Face(lib, bold_font_path.c_str(), 0, &bold) == 0)
        ft_bold_ = bold;
    else
        ft_bold_ = ft_regular_;

    stop_worker_.store(false);
    fetch_thread_ = std::thread(&Renderer::image_worker_loop, this);
    return ft_regular_ != nullptr;
}

void Renderer::shutdown()
{
    stop_worker_.store(true);
    fetch_cv_.notify_all();
    if (fetch_thread_.joinable()) fetch_thread_.join();

    if (ft_bold_ && ft_bold_ != ft_regular_) FT_Done_Face(static_cast<FT_Face>(ft_bold_));
    if (ft_regular_) FT_Done_Face(static_cast<FT_Face>(ft_regular_));
    if (ft_lib_) FT_Done_FreeType(static_cast<FT_Library>(ft_lib_));
    ft_bold_ = nullptr;
    ft_regular_ = nullptr;
    ft_lib_ = nullptr;
}

void Renderer::clear(std::uint32_t color) noexcept
{
    if (!fb_) return;
    std::size_t n = static_cast<std::size_t>(w_) * static_cast<std::size_t>(h_);
    std::fill_n(fb_, n, color);
}

void Renderer::fill_rect(int x, int y, int w, int h, std::uint32_t color) noexcept
{
    if (!fb_ || w <= 0 || h <= 0) return;
    int x0 = std::max(0, x);
    int y0 = std::max(0, y);
    int x1 = std::min(w_, x + w);
    int y1 = std::min(h_, y + h);
    if (x0 >= x1 || y0 >= y1) return;

    std::uint32_t a = (color >> 24) & 0xFFu;
    if (a == 0) return;
    if (a == 255)
    {
        for (int py = y0; py < y1; ++py)
        {
            std::fill_n(fb_ + static_cast<std::size_t>(py) * w_ + x0, x1 - x0, color);
        }
    }
    else
    {
        for (int py = y0; py < y1; ++py)
        {
            std::uint32_t *row = fb_ + static_cast<std::size_t>(py) * w_;
            for (int px = x0; px < x1; ++px) row[px] = blend_px(row[px], color);
        }
    }
}

void Renderer::fill_round_rect(int x, int y, int w, int h, int radius, std::uint32_t color) noexcept
{
    if (!fb_ || w <= 0 || h <= 0) return;
    int r = std::max(0, std::min(radius, std::min(w, h) / 2));
    if (r == 0)
    {
        fill_rect(x, y, w, h, color);
        return;
    }
    int r2 = r * r;
    int y0 = std::max(0, y);
    int y1 = std::min(h_, y + h);
    for (int py = y0; py < y1; ++py)
    {
        int dy = 0;
        if (py < y + r) dy = (y + r) - py;
        else if (py >= y + h - r) dy = py - (y + h - r - 1);
        int inset = 0;
        if (dy > 0)
        {
            int sq = r2 - dy * dy;
            int dx = sq > 0 ? static_cast<int>(std::sqrt(static_cast<double>(sq))) : 0;
            inset = r - dx;
        }
        fill_rect(x + inset, py, w - inset * 2, 1, color);
    }
}

void Renderer::stroke_round_rect(int x, int y, int w, int h, int radius, int thickness, std::uint32_t color) noexcept
{
    if (thickness <= 0 || w <= 0 || h <= 0) return;
    int t = thickness;
    int r = std::max(0, std::min(radius, std::min(w, h) / 2));
    int r_out2 = r * r;
    int r_in = std::max(0, r - t);
    int r_in2 = r_in * r_in;

    int x0 = std::max(0, x);
    int y0 = std::max(0, y);
    int x1 = std::min(w_, x + w);
    int y1 = std::min(h_, y + h);
    for (int py = y0; py < y1; ++py)
    {
        int ly = py - y;
        bool edge_y = (ly < t || ly >= h - t);
        std::uint32_t *row = fb_ + static_cast<std::size_t>(py) * w_;
        for (int px = x0; px < x1; ++px)
        {
            int lx = px - x;
            bool in_corner = (lx < r || lx >= w - r) && (ly < r || ly >= h - r);
            if (!in_corner)
            {
                if (edge_y || lx < t || lx >= w - t)
                    row[px] = blend_px(row[px], color);
            }
            else
            {
                int cx = (lx < r) ? r : (w - r - 1);
                int cy = (ly < r) ? r : (h - r - 1);
                int dx = lx - cx;
                int dy = ly - cy;
                int d2 = dx * dx + dy * dy;
                if (d2 <= r_out2 && d2 >= r_in2)
                    row[px] = blend_px(row[px], color);
            }
        }
    }
}

void Renderer::gradient_v(int x, int y, int w, int h, std::uint32_t top, std::uint32_t bottom) noexcept
{
    if (!fb_ || w <= 0 || h <= 0) return;
    int tr = top & 0xFFu, tg = (top >> 8) & 0xFFu, tb = (top >> 16) & 0xFFu, ta = (top >> 24) & 0xFFu;
    int br = bottom & 0xFFu, bg = (bottom >> 8) & 0xFFu, bb = (bottom >> 16) & 0xFFu, ba = (bottom >> 24) & 0xFFu;
    for (int i = 0; i < h; ++i)
    {
        float t = h > 1 ? static_cast<float>(i) / static_cast<float>(h - 1) : 0.0f;
        std::uint32_t c = rgba(
            static_cast<std::uint8_t>(tr + (br - tr) * t),
            static_cast<std::uint8_t>(tg + (bg - tg) * t),
            static_cast<std::uint8_t>(tb + (bb - tb) * t),
            static_cast<std::uint8_t>(ta + (ba - ta) * t));
        fill_rect(x, y + i, w, 1, c);
    }
}

void Renderer::draw_spinner(int cx, int cy, int radius, int thickness, float angle_rad, std::uint32_t color) noexcept
{
    if (!fb_) return;
    const int steps = 48;
    for (int i = 0; i < steps; ++i)
    {
        float frac = static_cast<float>(i) / static_cast<float>(steps);
        float a = angle_rad + frac * 5.2f;
        int px = cx + static_cast<int>(std::cos(a) * radius);
        int py = cy + static_cast<int>(std::sin(a) * radius);
        std::uint32_t ca = (color & 0x00FFFFFFu) | (static_cast<std::uint32_t>(frac * 255.0f) << 24);
        fill_round_rect(px - thickness / 2, py - thickness / 2, thickness, thickness, thickness / 2, ca);
    }
}

void Renderer::draw_qr(int x, int y, int box_size, const QrMatrix &qr, std::uint32_t fg, std::uint32_t bg) noexcept
{
    if (!fb_ || qr.size <= 0 || box_size <= 0) return;
    fill_round_rect(x, y, box_size, box_size, 12, bg);
    int quiet = 2;
    int total_mod = qr.size + quiet * 2;
    int cell = std::max(1, box_size / total_mod);
    int real_size = cell * total_mod;
    int ox = x + (box_size - real_size) / 2;
    int oy = y + (box_size - real_size) / 2;
    for (int my = 0; my < qr.size; ++my)
    {
        for (int mx = 0; mx < qr.size; ++mx)
        {
            if (qr.at(mx, my))
                fill_rect(ox + (mx + quiet) * cell, oy + (my + quiet) * cell, cell, cell, fg);
        }
    }
}

bool Renderer::decode_image_bytes(const std::uint8_t *data, std::size_t size, Image &out)
{
    out = {};
    if (!data || size < 16) return false;

    // PNG signature check
    if (size >= 8 && std::memcmp(data, "\x89PNG\r\n\x1a\n", 8) == 0)
    {
        png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
        if (!png) return false;
        png_infop info = png_create_info_struct(png);
        if (!info)
        {
            png_destroy_read_struct(&png, nullptr, nullptr);
            return false;
        }
        // Zero-exception safe PNG read via setjmp (C ABI from libpng)
        if (setjmp(png_jmpbuf(png)))
        {
            png_destroy_read_struct(&png, &info, nullptr);
            return false;
        }
        PngMemReader reader{data, size, 0};
        png_set_read_fn(png, &reader, png_read_mem);
        png_read_info(png, info);

        int w = static_cast<int>(png_get_image_width(png, info));
        int h = static_cast<int>(png_get_image_height(png, info));
        int color_type = png_get_color_type(png, info);
        int bit_depth = png_get_bit_depth(png, info);
        if (w <= 0 || h <= 0 || w > 4096 || h > 4096)
        {
            png_destroy_read_struct(&png, &info, nullptr);
            return false;
        }
        if (bit_depth == 16) png_set_strip_16(png);
        if (color_type == PNG_COLOR_TYPE_PALETTE) png_set_palette_to_rgb(png);
        if (color_type == PNG_COLOR_TYPE_GRAY && bit_depth < 8) png_set_expand_gray_1_2_4_to_8(png);
        if (png_get_valid(png, info, PNG_INFO_tRNS)) png_set_tRNS_to_alpha(png);
        if (color_type == PNG_COLOR_TYPE_RGB || color_type == PNG_COLOR_TYPE_GRAY ||
            color_type == PNG_COLOR_TYPE_PALETTE)
            png_set_filler(png, 0xFF, PNG_FILLER_AFTER);
        if (color_type == PNG_COLOR_TYPE_GRAY || color_type == PNG_COLOR_TYPE_GRAY_ALPHA)
            png_set_gray_to_rgb(png);
        png_read_update_info(png, info);

        out.width = w;
        out.height = h;
        out.pixels.resize(static_cast<std::size_t>(w) * h);
        std::vector<png_bytep> rows(static_cast<std::size_t>(h));
        for (int y = 0; y < h; ++y)
            rows[static_cast<std::size_t>(y)] = reinterpret_cast<png_bytep>(
                out.pixels.data() + static_cast<std::size_t>(y) * w);
        png_read_image(png, rows.data());
        png_destroy_read_struct(&png, &info, nullptr);
        return true;
    }

    // JPEG signature check
    if (data[0] == 0xFF && data[1] == 0xD8)
    {
        jpeg_decompress_struct cinfo{};
        JpegErrMgr jerr{};
        cinfo.err = jpeg_std_error(&jerr.pub);
        jerr.pub.error_exit = jpeg_err_exit;
        if (setjmp(jerr.env))
        {
            jpeg_destroy_decompress(&cinfo);
            out = {};
            return false;
        }
        jpeg_create_decompress(&cinfo);
        jpeg_mem_src(&cinfo, const_cast<unsigned char *>(data), static_cast<unsigned long>(size));
        if (jpeg_read_header(&cinfo, TRUE) != JPEG_HEADER_OK)
        {
            jpeg_destroy_decompress(&cinfo);
            return false;
        }
        cinfo.out_color_space = JCS_RGB;
        jpeg_start_decompress(&cinfo);
        int w = static_cast<int>(cinfo.output_width);
        int h = static_cast<int>(cinfo.output_height);
        if (w <= 0 || h <= 0 || w > 4096 || h > 4096)
        {
            jpeg_destroy_decompress(&cinfo);
            return false;
        }
        out.width = w;
        out.height = h;
        out.pixels.resize(static_cast<std::size_t>(w) * h);
        std::vector<std::uint8_t> line(static_cast<std::size_t>(w) * 3);
        while (cinfo.output_scanline < cinfo.output_height)
        {
            int y = static_cast<int>(cinfo.output_scanline);
            unsigned char *ptr = line.data();
            jpeg_read_scanlines(&cinfo, &ptr, 1);
            std::uint32_t *dst = out.pixels.data() + static_cast<std::size_t>(y) * w;
            for (int x = 0; x < w; ++x)
            {
                dst[x] = rgba(line[x * 3], line[x * 3 + 1], line[x * 3 + 2], 255);
            }
        }
        jpeg_finish_decompress(&cinfo);
        jpeg_destroy_decompress(&cinfo);
        return true;
    }

    return false;
}

bool Renderer::load_local_icon(const std::string &key, const std::string &path)
{
    std::vector<std::uint8_t> raw;
    if (!ps5::Platform::read_binary_file(path, raw)) return false;
    Image img;
    if (!decode_image_bytes(raw.data(), raw.size(), img)) return false;
    icons_[key] = std::move(img);
    return true;
}

const Image *Renderer::get_icon(const std::string &key) const
{
    auto it = icons_.find(key);
    return it != icons_.end() ? &it->second : nullptr;
}

void Renderer::enqueue_image(const std::string &url)
{
    if (url.empty() || url.rfind("http", 0) != 0) return;
    std::lock_guard<std::mutex> lk(img_mutex_);
    if (remote_cache_.count(url) || remote_pending_.count(url) || remote_failed_.count(url))
        return;
    if (fetch_queue_.size() > 64) return;
    remote_pending_.insert(url);
    fetch_queue_.push(url);
    fetch_cv_.notify_one();
}

const Image *Renderer::get_remote_image(const std::string &url)
{
    if (url.empty()) return nullptr;
    {
        std::lock_guard<std::mutex> lk(img_mutex_);
        auto it = remote_cache_.find(url);
        if (it != remote_cache_.end())
        {
            return &it->second;
        }
    }
    enqueue_image(url);
    return nullptr;
}

void Renderer::image_worker_loop()
{
    while (!stop_worker_.load())
    {
        std::string url;
        {
            std::unique_lock<std::mutex> lk(img_mutex_);
            fetch_cv_.wait(lk, [&] { return stop_worker_.load() || !fetch_queue_.empty(); });
            if (stop_worker_.load()) break;
            url = std::move(fetch_queue_.front());
            fetch_queue_.pop();
        }
        HttpRequestOpts opts;
        opts.connect_timeout_sec = 4;
        opts.timeout_sec = 8;
        opts.max_bytes = 4 * 1024 * 1024;
        HttpResponse resp = http::get(url, opts);
        Image img;
        bool ok = resp.status >= 200 && resp.status < 300 && !resp.body.empty() &&
                  decode_image_bytes(reinterpret_cast<const std::uint8_t *>(resp.body.data()),
                                     resp.body.size(), img);
        std::lock_guard<std::mutex> lk(img_mutex_);
        remote_pending_.erase(url);
        if (ok)
        {
            constexpr std::size_t kMaxCached = 96;
            while (remote_cache_.size() >= kMaxCached && !remote_lru_.empty())
            {
                std::string oldest = remote_lru_.back();
                remote_lru_.pop_back();
                remote_pos_.erase(oldest);
                remote_cache_.erase(oldest);
            }
            remote_lru_.push_front(url);
            remote_pos_[url] = remote_lru_.begin();
            remote_cache_[url] = std::move(img);
        }
        else
        {
            if (remote_failed_.size() < 256) remote_failed_.insert(url);
        }
    }
}

void Renderer::blit_image(const Image &img, int x, int y, int dst_w, int dst_h, bool cover, std::uint8_t alpha) noexcept
{
    if (!fb_ || !img.valid() || dst_w <= 0 || dst_h <= 0) return;
    int rx = x, ry = y, rw = dst_w, rh = dst_h;
    float src_sx = 0.0f, src_sy = 0.0f;
    float src_sw = static_cast<float>(img.width);
    float src_sh = static_cast<float>(img.height);

    float src_ar = src_sw / src_sh;
    float dst_ar = static_cast<float>(dst_w) / static_cast<float>(dst_h);
    if (cover)
    {
        if (src_ar > dst_ar)
        {
            float nw = src_sh * dst_ar;
            src_sx = (src_sw - nw) * 0.5f;
            src_sw = nw;
        }
        else
        {
            float nh = src_sw / dst_ar;
            src_sy = (src_sh - nh) * 0.5f;
            src_sh = nh;
        }
    }
    else
    {
        if (src_ar > dst_ar)
        {
            rh = std::max(1, static_cast<int>(dst_w / src_ar));
            ry = y + (dst_h - rh) / 2;
        }
        else
        {
            rw = std::max(1, static_cast<int>(dst_h * src_ar));
            rx = x + (dst_w - rw) / 2;
        }
    }

    int y0 = std::max(0, ry);
    int y1 = std::min(h_, ry + rh);
    int x0 = std::max(0, rx);
    int x1 = std::min(w_, rx + rw);
    for (int py = y0; py < y1; ++py)
    {
        int sy = static_cast<int>(src_sy + ((py - ry) * src_sh) / static_cast<float>(rh));
        sy = std::max(0, std::min(img.height - 1, sy));
        const std::uint32_t *srow = img.pixels.data() + static_cast<std::size_t>(sy) * img.width;
        std::uint32_t *drow = fb_ + static_cast<std::size_t>(py) * w_;
        for (int px = x0; px < x1; ++px)
        {
            int sx = static_cast<int>(src_sx + ((px - rx) * src_sw) / static_cast<float>(rw));
            sx = std::max(0, std::min(img.width - 1, sx));
            std::uint32_t sp = srow[sx];
            drow[px] = (alpha == 255) ? blend_px(drow[px], sp) : blend_px_alpha(drow[px], sp, alpha);
        }
    }
}

void Renderer::blit_rgba_frame(const std::uint32_t *src, int src_w, int src_h, int dst_x, int dst_y, int dst_w, int dst_h) noexcept
{
    if (!fb_ || !src || src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0) return;
    if (src_w == dst_w && src_h == dst_h && dst_x == 0 && dst_y == 0 && dst_w == w_ && dst_h == h_)
    {
        std::memcpy(fb_, src, static_cast<std::size_t>(w_) * h_ * sizeof(std::uint32_t));
        return;
    }
    int y0 = std::max(0, dst_y);
    int y1 = std::min(h_, dst_y + dst_h);
    int x0 = std::max(0, dst_x);
    int x1 = std::min(w_, dst_x + dst_w);
    for (int py = y0; py < y1; ++py)
    {
        int sy = ((py - dst_y) * src_h) / dst_h;
        sy = std::max(0, std::min(src_h - 1, sy));
        const std::uint32_t *srow = src + static_cast<std::size_t>(sy) * src_w;
        std::uint32_t *drow = fb_ + static_cast<std::size_t>(py) * w_;
        for (int px = x0; px < x1; ++px)
        {
            int sx = ((px - dst_x) * src_w) / dst_w;
            sx = std::max(0, std::min(src_w - 1, sx));
            drow[px] = srow[sx] | 0xFF000000u;
        }
    }
}

const GlyphEntry *Renderer::get_glyph(std::uint32_t cp, int size_px, bool bold)
{
    std::uint64_t key = (static_cast<std::uint64_t>(cp) << 17) |
                        (static_cast<std::uint64_t>(size_px & 0xFF) << 1) |
                        (bold ? 1ULL : 0ULL);
    auto it = glyph_cache_.find(key);
    if (it != glyph_cache_.end()) return &it->second;

    FT_Face face = static_cast<FT_Face>(bold ? ft_bold_ : ft_regular_);
    if (!face) return nullptr;
    FT_Set_Pixel_Sizes(face, 0, static_cast<FT_UInt>(std::max(8, size_px)));
    if (FT_Load_Char(face, cp, FT_LOAD_RENDER) != 0) return nullptr;

    FT_GlyphSlot g = face->glyph;
    GlyphEntry e;
    e.width = static_cast<int>(g->bitmap.width);
    e.height = static_cast<int>(g->bitmap.rows);
    e.bearing_x = g->bitmap_left;
    e.bearing_y = g->bitmap_top;
    e.advance = static_cast<int>(g->advance.x >> 6);
    if (e.width > 0 && e.height > 0 && g->bitmap.buffer)
    {
        e.alpha.resize(static_cast<std::size_t>(e.width) * e.height);
        for (int row = 0; row < e.height; ++row)
        {
            std::memcpy(e.alpha.data() + static_cast<std::size_t>(row) * e.width,
                        g->bitmap.buffer + static_cast<std::size_t>(row) * g->bitmap.pitch,
                        static_cast<std::size_t>(e.width));
        }
    }
    if (glyph_cache_.size() > 4096) glyph_cache_.clear();
    auto [ins, _] = glyph_cache_.emplace(key, std::move(e));
    return &ins->second;
}

bool Renderer::has_arabic(const std::string &utf8)
{
    auto cps = utf8_to_cp(utf8);
    for (std::uint32_t cp : cps)
        if (is_arabic_cp(cp)) return true;
    return false;
}

int Renderer::measure_text(const std::string &utf8, int size_px, bool bold)
{
    auto cps = shape_and_bidi(utf8_to_cp(utf8));
    int w = 0;
    for (std::uint32_t cp : cps)
    {
        const GlyphEntry *g = get_glyph(cp, size_px, bold);
        w += g ? g->advance : (size_px / 2);
    }
    return w;
}

void Renderer::draw_text(int x, int y, const std::string &utf8, int size_px, std::uint32_t color,
                         bool bold, int max_width, Align align)
{
    if (!fb_ || utf8.empty()) return;
    auto cps = shape_and_bidi(utf8_to_cp(utf8));

    // Measure & optionally truncate with ellipsis
    int total_w = 0;
    std::size_t draw_count = cps.size();
    bool truncated = false;
    if (max_width > 0)
    {
        const GlyphEntry *ell = get_glyph(0x2026, size_px, bold);
        int ell_w = ell ? ell->advance : size_px / 2;
        for (std::size_t i = 0; i < cps.size(); ++i)
        {
            const GlyphEntry *g = get_glyph(cps[i], size_px, bold);
            int adv = g ? g->advance : size_px / 2;
            if (total_w + adv > max_width)
            {
                truncated = true;
                while (i > 0 && total_w + ell_w > max_width)
                {
                    --i;
                    const GlyphEntry *pg = get_glyph(cps[i], size_px, bold);
                    total_w -= pg ? pg->advance : size_px / 2;
                }
                draw_count = i;
                total_w += ell_w;
                break;
            }
            total_w += adv;
        }
    }
    else
    {
        for (std::uint32_t cp : cps)
        {
            const GlyphEntry *g = get_glyph(cp, size_px, bold);
            total_w += g ? g->advance : size_px / 2;
        }
    }

    int pen_x = x;
    if (align == Align::Center) pen_x = x - total_w / 2;
    else if (align == Align::Right) pen_x = x - total_w;
    int baseline = y + static_cast<int>(size_px * 0.85f);

    auto draw_one = [&](std::uint32_t cp) {
        const GlyphEntry *g = get_glyph(cp, size_px, bold);
        if (!g) { pen_x += size_px / 2; return; }
        int gx = pen_x + g->bearing_x;
        int gy = baseline - g->bearing_y;
        for (int row = 0; row < g->height; ++row)
        {
            int py = gy + row;
            if (py < 0 || py >= h_) continue;
            std::uint32_t *drow = fb_ + static_cast<std::size_t>(py) * w_;
            for (int col = 0; col < g->width; ++col)
            {
                int px = gx + col;
                if (px < 0 || px >= w_) continue;
                std::uint8_t a = g->alpha[static_cast<std::size_t>(row) * g->width + col];
                if (a > 0) drow[px] = blend_px_alpha(drow[px], color, a);
            }
        }
        pen_x += g->advance;
    };

    for (std::size_t i = 0; i < draw_count; ++i) draw_one(cps[i]);
    if (truncated) draw_one(0x2026);
}

void Renderer::draw_text_wrapped(int x, int y, int max_width, int line_height, int max_lines,
                                 const std::string &utf8, int size_px, std::uint32_t color, bool bold)
{
    if (!fb_ || utf8.empty() || max_width <= 0 || max_lines <= 0) return;
    bool rtl = has_arabic(utf8);
    std::istringstream iss(utf8);
    std::string word;
    std::string line;
    int cur_line = 0;
    while (iss >> word)
    {
        std::string cand = line.empty() ? word : (line + " " + word);
        if (!line.empty() && measure_text(cand, size_px, bold) > max_width)
        {
            int tx = rtl ? (x + max_width) : x;
            Align al = rtl ? Align::Right : Align::Left;
            draw_text(tx, y + cur_line * line_height, line, size_px, color, bold, max_width, al);
            ++cur_line;
            if (cur_line >= max_lines) return;
            line = word;
        }
        else
        {
            line = std::move(cand);
        }
    }
    if (!line.empty() && cur_line < max_lines)
    {
        int tx = rtl ? (x + max_width) : x;
        Align al = rtl ? Align::Right : Align::Left;
        draw_text(tx, y + cur_line * line_height, line, size_px, color, bold, max_width, al);
    }
}

} // namespace luka
