#pragma once

#include "qr.hpp"

#include <cstdint>
#include <list>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <atomic>
#include <condition_variable>
#include <queue>

namespace luka
{

// Little-endian RGBA8 packed uint32_t matching PS5 VideoOut RGBA8_SRGB & AV_PIX_FMT_RGBA
constexpr std::uint32_t rgba(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a = 255) noexcept
{
    return static_cast<std::uint32_t>(r) |
           (static_cast<std::uint32_t>(g) << 8) |
           (static_cast<std::uint32_t>(b) << 16) |
           (static_cast<std::uint32_t>(a) << 24);
}

constexpr std::uint32_t hex_color(std::uint32_t rgb, std::uint8_t a = 255) noexcept
{
    return rgba(static_cast<std::uint8_t>((rgb >> 16) & 0xFFu),
                static_cast<std::uint8_t>((rgb >> 8) & 0xFFu),
                static_cast<std::uint8_t>(rgb & 0xFFu), a);
}

struct Image
{
    int width{0};
    int height{0};
    std::vector<std::uint32_t> pixels; // RGBA8
    bool valid() const noexcept { return width > 0 && height > 0 && !pixels.empty(); }
};

struct GlyphEntry
{
    int width{0};
    int height{0};
    int bearing_x{0};
    int bearing_y{0};
    int advance{0};
    std::vector<std::uint8_t> alpha;
};

class Renderer
{
  public:
    Renderer() = default;
    ~Renderer();

    Renderer(const Renderer &) = delete;
    Renderer &operator=(const Renderer &) = delete;

    bool init(std::uint32_t *framebuffer, int w, int h,
              const std::string &regular_font_path,
              const std::string &bold_font_path);
    void shutdown();

    void set_framebuffer(std::uint32_t *fb) noexcept { fb_ = fb; }
    int width() const noexcept { return w_; }
    int height() const noexcept { return h_; }

    // Primitives
    void clear(std::uint32_t color) noexcept;
    void fill_rect(int x, int y, int w, int h, std::uint32_t color) noexcept;
    void fill_round_rect(int x, int y, int w, int h, int radius, std::uint32_t color) noexcept;
    void stroke_round_rect(int x, int y, int w, int h, int radius, int thickness, std::uint32_t color) noexcept;
    void gradient_v(int x, int y, int w, int h, std::uint32_t top, std::uint32_t bottom) noexcept;
    void draw_spinner(int cx, int cy, int radius, int thickness, float angle_rad, std::uint32_t color) noexcept;
    void draw_qr(int x, int y, int box_size, const QrMatrix &qr,
                 std::uint32_t fg = rgba(0, 0, 0), std::uint32_t bg = rgba(255, 255, 255)) noexcept;

    // Images
    bool load_local_icon(const std::string &key, const std::string &path);
    const Image *get_icon(const std::string &key) const;
    const Image *get_remote_image(const std::string &url); // returns nullptr & queues async fetch if uncached
    void blit_image(const Image &img, int x, int y, int dst_w, int dst_h, bool cover = false, std::uint8_t alpha = 255) noexcept;
    void blit_rgba_frame(const std::uint32_t *src, int src_w, int src_h, int dst_x, int dst_y, int dst_w, int dst_h) noexcept;

    // Text (FreeType2 + UTF-8 + Arabic contextual shaping & BiDi RTL)
    enum class Align : std::uint8_t { Left, Center, Right };
    int measure_text(const std::string &utf8, int size_px, bool bold = false);
    void draw_text(int x, int y, const std::string &utf8, int size_px, std::uint32_t color,
                   bool bold = false, int max_width = 0, Align align = Align::Left);
    void draw_text_wrapped(int x, int y, int max_width, int line_height, int max_lines,
                           const std::string &utf8, int size_px, std::uint32_t color, bool bold = false);

    // Decode PNG or JPEG bytes in memory
    static bool decode_image_bytes(const std::uint8_t *data, std::size_t size, Image &out);
    static bool has_arabic(const std::string &utf8);

  private:
    const GlyphEntry *get_glyph(std::uint32_t cp, int size_px, bool bold);
    void image_worker_loop();
    void enqueue_image(const std::string &url);

    std::uint32_t *fb_{nullptr};
    int w_{1920};
    int h_{1080};

    void *ft_lib_{nullptr};
    void *ft_regular_{nullptr};
    void *ft_bold_{nullptr};
    std::unordered_map<std::uint64_t, GlyphEntry> glyph_cache_;

    std::unordered_map<std::string, Image> icons_;

    // Async remote image cache (LRU max 96 textures)
    std::mutex img_mutex_;
    std::unordered_map<std::string, Image> remote_cache_;
    std::list<std::string> remote_lru_;
    std::unordered_map<std::string, std::list<std::string>::iterator> remote_pos_;
    std::unordered_set<std::string> remote_pending_;
    std::unordered_set<std::string> remote_failed_;
    std::queue<std::string> fetch_queue_;
    std::condition_variable fetch_cv_;
    std::thread fetch_thread_;
    std::atomic<bool> stop_worker_{false};
};

} // namespace luka
