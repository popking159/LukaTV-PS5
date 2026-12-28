#include "player.hpp"
#include "ps5_platform.hpp"

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <cstring>

namespace luka
{
namespace
{

int interrupt_cb(void *opaque)
{
    auto *stop = static_cast<std::atomic<bool> *>(opaque);
    return stop->load() ? 1 : 0;
}

} // namespace

Player::~Player()
{
    stop();
}

bool Player::start(const std::string &url, const std::string &ua, const std::string &referer,
                   const std::string &cookie, const std::string &buffer_mode,
                   bool is_live, double start_sec)
{
    stop();

    url_ = url;
    ua_ = ua;
    referer_ = referer;
    cookie_ = cookie;
    buffer_mode_ = buffer_mode;
    is_live_ = is_live;
    start_sec_ = start_sec;

    stop_req_.store(false);
    paused_.store(false);
    pending_seek_.store(start_sec >= 5.0 && !is_live ? start_sec : -1.0);
    active_.store(true);

    {
        std::lock_guard<std::mutex> lk(info_mutex_);
        info_ = {};
        info_.active = true;
        info_.buffering = true;
        info_.buffer_pct = 5;
        info_.status_msg = "Connecting…";
    }
    {
        std::lock_guard<std::mutex> lk(audio_mutex_);
        audio_ring_.assign(kRingFrames * 2, 0);
        ring_read_ = 0;
        ring_write_ = 0;
        ring_count_ = 0;
    }

    decode_thread_ = std::thread(&Player::decode_loop, this);
    audio_thread_ = std::thread(&Player::audio_loop, this);
    return true;
}

void Player::stop()
{
    stop_req_.store(true);
    paused_.store(false);
    if (decode_thread_.joinable()) decode_thread_.join();
    if (audio_thread_.joinable()) audio_thread_.join();
    active_.store(false);
    {
        std::lock_guard<std::mutex> lk(info_mutex_);
        info_.active = false;
        info_.playing = false;
        info_.buffering = false;
    }
    {
        std::lock_guard<std::mutex> lk(frame_mutex_);
        frame_buf_.clear();
        frame_w_ = 0;
        frame_h_ = 0;
    }
}

void Player::toggle_pause()
{
    set_paused(!paused_.load());
}

void Player::set_paused(bool p)
{
    paused_.store(p);
    std::lock_guard<std::mutex> lk(info_mutex_);
    info_.paused = p;
}

void Player::seek_relative(double delta_sec)
{
    if (is_live_) return;
    double cur = 0.0, dur = 0.0;
    {
        std::lock_guard<std::mutex> lk(info_mutex_);
        cur = info_.cur_sec;
        dur = info_.dur_sec;
    }
    double target = std::max(0.0, cur + delta_sec);
    if (dur > 0.0) target = std::min(dur - 1.0, target);
    pending_seek_.store(target);
}

void Player::seek_to(double target_sec)
{
    if (is_live_) return;
    pending_seek_.store(std::max(0.0, target_sec));
}

void Player::toggle_mute()
{
    muted_.store(!muted_.load());
}

PlayerInfo Player::info() const
{
    std::lock_guard<std::mutex> lk(info_mutex_);
    return info_;
}

bool Player::copy_video_frame(std::vector<std::uint32_t> &dst, int &out_w, int &out_h)
{
    std::lock_guard<std::mutex> lk(frame_mutex_);
    if (frame_buf_.empty() || frame_w_ <= 0 || frame_h_ <= 0) return false;
    if (frame_seq_ != last_read_seq_ || dst.empty())
    {
        dst = frame_buf_;
        out_w = frame_w_;
        out_h = frame_h_;
        last_read_seq_ = frame_seq_;
    }
    return true;
}

void Player::push_audio(const std::int16_t *samples, int frames)
{
    std::lock_guard<std::mutex> lk(audio_mutex_);
    for (int i = 0; i < frames; ++i)
    {
        if (ring_count_ >= kRingFrames)
        {
            ring_read_ = (ring_read_ + 1) % kRingFrames;
            --ring_count_;
        }
        audio_ring_[ring_write_ * 2] = samples[i * 2];
        audio_ring_[ring_write_ * 2 + 1] = samples[i * 2 + 1];
        ring_write_ = (ring_write_ + 1) % kRingFrames;
        ++ring_count_;
    }
}

int Player::pop_audio(std::int16_t *out, int max_frames)
{
    std::lock_guard<std::mutex> lk(audio_mutex_);
    int got = 0;
    while (got < max_frames && ring_count_ > 0)
    {
        out[got * 2] = audio_ring_[ring_read_ * 2];
        out[got * 2 + 1] = audio_ring_[ring_read_ * 2 + 1];
        ring_read_ = (ring_read_ + 1) % kRingFrames;
        --ring_count_;
        ++got;
    }
    return got;
}

void Player::audio_loop()
{
    constexpr int kChunk = 1024;
    std::int16_t buf[kChunk * 2];
    while (!stop_req_.load())
    {
        if (paused_.load() || muted_.load())
        {
            std::memset(buf, 0, sizeof(buf));
            if (audio_cb_) audio_cb_(buf, kChunk, audio_user_);
            else ps5::Platform::sleep_us(20000);
            continue;
        }
        int got = pop_audio(buf, kChunk);
        if (got < kChunk)
        {
            std::memset(buf + got * 2, 0, static_cast<std::size_t>(kChunk - got) * 2 * sizeof(std::int16_t));
        }
        if (audio_cb_) audio_cb_(buf, kChunk, audio_user_);
        else ps5::Platform::sleep_us(20000);
    }
}

void Player::decode_loop()
{
    AVFormatContext *fmt = avformat_alloc_context();
    if (!fmt)
    {
        std::lock_guard<std::mutex> lk(info_mutex_);
        info_.error = true;
        info_.buffering = false;
        info_.error_msg = "avformat_alloc_context failed";
        return;
    }
    fmt->interrupt_callback.callback = interrupt_cb;
    fmt->interrupt_callback.opaque = &stop_req_;

    AVDictionary *opts = nullptr;
    if (!ua_.empty()) av_dict_set(&opts, "user_agent", ua_.c_str(), 0);
    std::string hdrs;
    if (!referer_.empty()) hdrs += "Referer: " + referer_ + "\r\n";
    if (!cookie_.empty()) hdrs += "Cookie: " + cookie_ + "\r\n";
    if (!hdrs.empty()) av_dict_set(&opts, "headers", hdrs.c_str(), 0);
    av_dict_set(&opts, "reconnect", "1", 0);
    av_dict_set(&opts, "reconnect_streamed", "1", 0);
    av_dict_set(&opts, "reconnect_delay_max", "3", 0);
    av_dict_set(&opts, "rw_timeout", "10000000", 0);

    std::string probe_size = (buffer_mode_ == "small") ? "500000"
                           : (buffer_mode_ == "large") ? "4000000"
                           : "1500000";
    std::string analyze_us = (buffer_mode_ == "small") ? "1000000"
                           : (buffer_mode_ == "large") ? "4000000"
                           : "2000000";
    av_dict_set(&opts, "probesize", probe_size.c_str(), 0);
    av_dict_set(&opts, "analyzeduration", analyze_us.c_str(), 0);

    int rc = avformat_open_input(&fmt, url_.c_str(), nullptr, &opts);
    av_dict_free(&opts);
    if (rc < 0 || stop_req_.load())
    {
        if (fmt) avformat_close_input(&fmt);
        if (!stop_req_.load())
        {
            std::lock_guard<std::mutex> lk(info_mutex_);
            info_.error = true;
            info_.buffering = false;
            info_.error_msg = "Could not open stream (try switching HLS/TS)";
        }
        return;
    }

    {
        std::lock_guard<std::mutex> lk(info_mutex_);
        info_.buffer_pct = 35;
        info_.status_msg = "Analyzing stream…";
    }

    if (avformat_find_stream_info(fmt, nullptr) < 0 || stop_req_.load())
    {
        avformat_close_input(&fmt);
        if (!stop_req_.load())
        {
            std::lock_guard<std::mutex> lk(info_mutex_);
            info_.error = true;
            info_.buffering = false;
            info_.error_msg = "Stream info failed";
        }
        return;
    }

    int v_idx = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    int a_idx = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (v_idx < 0 && a_idx < 0)
    {
        avformat_close_input(&fmt);
        std::lock_guard<std::mutex> lk(info_mutex_);
        info_.error = true;
        info_.buffering = false;
        info_.error_msg = "No playable video/audio stream";
        return;
    }

    AVCodecContext *vctx = nullptr;
    AVCodecContext *actx = nullptr;
    SwsContext *sws = nullptr;
    SwrContext *swr = nullptr;

    if (v_idx >= 0)
    {
        const AVCodec *vc = avcodec_find_decoder(fmt->streams[v_idx]->codecpar->codec_id);
        if (vc)
        {
            vctx = avcodec_alloc_context3(vc);
            avcodec_parameters_to_context(vctx, fmt->streams[v_idx]->codecpar);
            vctx->thread_count = 4;
            if (avcodec_open2(vctx, vc, nullptr) < 0)
            {
                avcodec_free_context(&vctx);
                v_idx = -1;
            }
        }
    }
    if (a_idx >= 0)
    {
        const AVCodec *ac = avcodec_find_decoder(fmt->streams[a_idx]->codecpar->codec_id);
        if (ac)
        {
            actx = avcodec_alloc_context3(ac);
            avcodec_parameters_to_context(actx, fmt->streams[a_idx]->codecpar);
            if (avcodec_open2(actx, ac, nullptr) < 0)
            {
                avcodec_free_context(&actx);
                a_idx = -1;
            }
            else
            {
                AVChannelLayout out_ch = AV_CHANNEL_LAYOUT_STEREO;
                if (swr_alloc_set_opts2(&swr, &out_ch, AV_SAMPLE_FMT_S16, 48000,
                                        &actx->ch_layout, actx->sample_fmt, actx->sample_rate,
                                        0, nullptr) == 0 && swr)
                {
                    if (swr_init(swr) < 0) swr_free(&swr);
                }
            }
        }
    }

    {
        std::lock_guard<std::mutex> lk(info_mutex_);
        info_.buffering = false;
        info_.playing = true;
        info_.buffer_pct = 100;
        info_.dur_sec = (fmt->duration > 0 && !is_live_) ? (static_cast<double>(fmt->duration) / AV_TIME_BASE) : 0.0;
        if (vctx)
        {
            info_.video_w = vctx->width;
            info_.video_h = vctx->height;
            info_.vcodec = avcodec_get_name(vctx->codec_id);
        }
        if (actx)
        {
            info_.audio_channels = actx->ch_layout.nb_channels;
            info_.acodec = avcodec_get_name(actx->codec_id);
        }
    }

    AVPacket *pkt = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    AVRational v_tb = (v_idx >= 0) ? fmt->streams[v_idx]->time_base : AVRational{1, 1000};
    AVRational a_tb = (a_idx >= 0) ? fmt->streams[a_idx]->time_base : AVRational{1, 1000};

    std::uint64_t wall_start = ps5::Platform::monotonic_ms();
    double pts_origin = -1.0;

    while (!stop_req_.load())
    {
        if (paused_.load())
        {
            ps5::Platform::sleep_us(20000);
            continue;
        }

        double want_seek = pending_seek_.exchange(-1.0);
        if (want_seek >= 0.0 && !is_live_)
        {
            int64_t ts = static_cast<int64_t>(want_seek * AV_TIME_BASE);
            av_seek_frame(fmt, -1, ts, AVSEEK_FLAG_BACKWARD);
            if (vctx) avcodec_flush_buffers(vctx);
            if (actx) avcodec_flush_buffers(actx);
            pts_origin = -1.0;
            std::lock_guard<std::mutex> lk(audio_mutex_);
            ring_read_ = 0;
            ring_write_ = 0;
            ring_count_ = 0;
        }

        int rd = av_read_frame(fmt, pkt);
        if (rd < 0)
        {
            if (rd == AVERROR_EOF)
            {
                std::lock_guard<std::mutex> lk(info_mutex_);
                info_.ended = true;
                info_.playing = false;
                break;
            }
            ps5::Platform::sleep_us(10000);
            continue;
        }

        if (pkt->stream_index == v_idx && vctx)
        {
            if (avcodec_send_packet(vctx, pkt) == 0)
            {
                while (!stop_req_.load() && avcodec_receive_frame(vctx, frame) == 0)
                {
                    int sw = frame->width;
                    int sh = frame->height;
                    if (sw <= 0 || sh <= 0) continue;

                    // Downscale to max 1920x1080 preserving aspect ratio for crisp 60fps presentation
                    int dw = sw;
                    int dh = sh;
                    if (dw > ps5::kScreenWidth || dh > ps5::kScreenHeight)
                    {
                        float ar = static_cast<float>(sw) / static_cast<float>(sh);
                        if (ar > 16.0f / 9.0f)
                        {
                            dw = ps5::kScreenWidth;
                            dh = std::max(2, static_cast<int>(dw / ar));
                        }
                        else
                        {
                            dh = ps5::kScreenHeight;
                            dw = std::max(2, static_cast<int>(dh * ar));
                        }
                    }

                    sws = sws_getCachedContext(
                        sws, sw, sh, static_cast<AVPixelFormat>(frame->format),
                        dw, dh, AV_PIX_FMT_RGBA, SWS_FAST_BILINEAR,
                        nullptr, nullptr, nullptr);
                    if (sws)
                    {
                        std::lock_guard<std::mutex> lk(frame_mutex_);
                        frame_buf_.resize(static_cast<std::size_t>(dw) * dh);
                        uint8_t *dst_planes[1] = {reinterpret_cast<uint8_t *>(frame_buf_.data())};
                        int dst_stride[1] = {dw * 4};
                        sws_scale(sws, frame->data, frame->linesize, 0, sh, dst_planes, dst_stride);
                        frame_w_ = dw;
                        frame_h_ = dh;
                        ++frame_seq_;
                    }

                    int64_t pts = frame->best_effort_timestamp;
                    if (pts != AV_NOPTS_VALUE)
                    {
                        double sec = pts * av_q2d(v_tb);
                        {
                            std::lock_guard<std::mutex> lk(info_mutex_);
                            info_.cur_sec = sec;
                            info_.video_w = sw;
                            info_.video_h = sh;
                        }
                        if (pts_origin < 0.0)
                        {
                            pts_origin = sec;
                            wall_start = ps5::Platform::monotonic_ms();
                        }
                        else
                        {
                            double target_ms = (sec - pts_origin) * 1000.0;
                            double elapsed_ms = static_cast<double>(ps5::Platform::monotonic_ms() - wall_start);
                            double diff = target_ms - elapsed_ms;
                            if (diff > 5.0 && diff < 200.0)
                                ps5::Platform::sleep_us(static_cast<std::uint32_t>(diff * 1000.0));
                            else if (diff < -250.0 || diff > 500.0)
                            {
                                pts_origin = sec;
                                wall_start = ps5::Platform::monotonic_ms();
                            }
                        }
                    }
                }
            }
        }
        else if (pkt->stream_index == a_idx && actx && swr)
        {
            if (avcodec_send_packet(actx, pkt) == 0)
            {
                while (!stop_req_.load() && avcodec_receive_frame(actx, frame) == 0)
                {
                    int out_samples = static_cast<int>(
                        av_rescale_rnd(swr_get_delay(swr, actx->sample_rate) + frame->nb_samples,
                                       48000, actx->sample_rate, AV_ROUND_UP));
                    if (out_samples <= 0) continue;
                    std::vector<std::int16_t> out_pcm(static_cast<std::size_t>(out_samples) * 2);
                    uint8_t *out_ptr = reinterpret_cast<uint8_t *>(out_pcm.data());
                    int converted = swr_convert(swr, &out_ptr, out_samples,
                                                const_cast<const uint8_t **>(frame->data),
                                                frame->nb_samples);
                    if (converted > 0) push_audio(out_pcm.data(), converted);
                    if (v_idx < 0 && frame->best_effort_timestamp != AV_NOPTS_VALUE)
                    {
                        std::lock_guard<std::mutex> lk(info_mutex_);
                        info_.cur_sec = frame->best_effort_timestamp * av_q2d(a_tb);
                    }
                }
            }
        }
        av_packet_unref(pkt);
    }

    av_frame_free(&frame);
    av_packet_free(&pkt);
    if (sws) sws_freeContext(sws);
    if (swr) swr_free(&swr);
    if (vctx) avcodec_free_context(&vctx);
    if (actx) avcodec_free_context(&actx);
    avformat_close_input(&fmt);
}

} // namespace luka
