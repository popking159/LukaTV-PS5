#pragma once

#include "iptv.hpp"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace luka
{

struct PlayerInfo
{
    bool active{false};
    bool playing{false};
    bool paused{false};
    bool buffering{false};
    bool error{false};
    bool ended{false};
    int buffer_pct{0};
    double cur_sec{0.0};
    double dur_sec{0.0};
    int video_w{0};
    int video_h{0};
    int audio_channels{0};
    std::string vcodec;
    std::string acodec;
    std::string status_msg;
    std::string error_msg;
};

// Native FFmpeg video + audio player feeding RGBA video frames and S16LE 48kHz stereo audio.
class Player
{
  public:
    using AudioCallback = void (*)(const std::int16_t *stereo, int frames, void *user);

    Player() = default;
    ~Player();

    Player(const Player &) = delete;
    Player &operator=(const Player &) = delete;

    void set_audio_callback(AudioCallback cb, void *user) noexcept
    {
        audio_cb_ = cb;
        audio_user_ = user;
    }

    bool start(const std::string &url, const std::string &ua, const std::string &referer,
               const std::string &cookie, const std::string &buffer_mode,
               bool is_live, double start_sec = 0.0);
    void stop();

    void toggle_pause();
    void set_paused(bool p);
    void seek_relative(double delta_sec);
    void seek_to(double target_sec);
    void toggle_mute();
    bool is_muted() const noexcept { return muted_.load(); }

    PlayerInfo info() const;

    // Copies the latest decoded RGBA frame into dst (resized inside player thread or returned dimensions)
    bool copy_video_frame(std::vector<std::uint32_t> &dst, int &out_w, int &out_h);

  private:
    void decode_loop();
    void audio_loop();
    void push_audio(const std::int16_t *samples, int frames);
    int pop_audio(std::int16_t *out, int max_frames);

    AudioCallback audio_cb_{nullptr};
    void *audio_user_{nullptr};

    std::string url_;
    std::string ua_;
    std::string referer_;
    std::string cookie_;
    std::string buffer_mode_;
    bool is_live_{true};
    double start_sec_{0.0};

    std::atomic<bool> stop_req_{false};
    std::atomic<bool> active_{false};
    std::atomic<bool> paused_{false};
    std::atomic<bool> muted_{false};
    std::atomic<double> pending_seek_{-1.0};

    std::thread decode_thread_;
    std::thread audio_thread_;

    mutable std::mutex info_mutex_;
    PlayerInfo info_;

    mutable std::mutex frame_mutex_;
    std::vector<std::uint32_t> frame_buf_;
    int frame_w_{0};
    int frame_h_{0};
    std::uint64_t frame_seq_{0};
    std::uint64_t last_read_seq_{0};

    // Stereo S16LE ring buffer (48kHz * ~2s)
    static constexpr std::size_t kRingFrames = 96000;
    std::mutex audio_mutex_;
    std::vector<std::int16_t> audio_ring_;
    std::size_t ring_read_{0};
    std::size_t ring_write_{0};
    std::size_t ring_count_{0};
};

} // namespace luka
