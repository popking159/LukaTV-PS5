#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace luka::ps5
{

constexpr int kScreenWidth = 1920;
constexpr int kScreenHeight = 1080;

enum class PadBtn : std::uint32_t
{
    None = 0,
    L3 = 1u << 1,
    R3 = 1u << 2,
    Options = 1u << 3,
    Up = 1u << 4,
    Right = 1u << 5,
    Down = 1u << 6,
    Left = 1u << 7,
    L2 = 1u << 8,
    R2 = 1u << 9,
    L1 = 1u << 10,
    R1 = 1u << 11,
    Triangle = 1u << 12,
    Circle = 1u << 13,
    Cross = 1u << 14,
    Square = 1u << 15,
    TouchPad = 1u << 20
};

inline bool has_btn(std::uint32_t mask, PadBtn b) noexcept
{
    return (mask & static_cast<std::uint32_t>(b)) != 0;
}

class Platform
{
  public:
    Platform() = default;
    ~Platform();

    Platform(const Platform &) = delete;
    Platform &operator=(const Platform &) = delete;

    bool init_video();
    bool init_pad();
    bool init_network();
    bool init_audio();

    // Framebuffer access (1920x1080 ABGR/RGBA8 packed uint32_t = 0xAABBGGRR)
    std::uint32_t *backbuffer() noexcept { return backbuf_; }
    void present();

    // Input polling (returns edge-triggered pressed bits + directional repeat)
    std::uint32_t poll_pad();
    std::uint32_t held_pad() const noexcept { return prev_buttons_; }
    int right_stick_x() const noexcept { return right_stick_x_; }
    int right_stick_y() const noexcept { return right_stick_y_; }

    // Audio output (48kHz Stereo S16LE, 1024 samples per call)
    void audio_output_s16(const std::int16_t *stereo_samples, int sample_count);

    // Network & System Info
    const std::string &mac_address() const noexcept { return mac_; }
    std::string local_ip() const;
    static void notify(const std::string &msg);
    static void sleep_us(std::uint32_t us);
    static std::uint64_t monotonic_ms();
    [[noreturn]] void exit_app();

    // Persistent storage (/data/lukatv fallback /tmp/lukatv)
    static std::string storage_dir();
    static bool read_file(const std::string &path, std::string &out);
    static bool read_binary_file(const std::string &path, std::vector<std::uint8_t> &out);
    static bool write_file(const std::string &path, const std::string &content);

  private:
    int video_handle_{-1};
    std::uint32_t *fb_mem_[2]{nullptr, nullptr};
    int cur_buf_{0};
    std::uint32_t *backbuf_{nullptr};

    int pad_handle_{-1};
    std::uint32_t prev_buttons_{0};
    std::uint64_t repeat_next_ms_{0};
    std::uint32_t repeat_btn_{0};
    int right_stick_x_{128};
    int right_stick_y_{128};

    int audio_handle_{-1};
    std::string mac_{"02:50:53:35:00:01"};
};

} // namespace luka::ps5
