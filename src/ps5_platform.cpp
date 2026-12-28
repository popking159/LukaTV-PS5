#include "ps5_platform.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

extern "C"
{
    std::size_t sceKernelGetDirectMemorySize();
    int sceKernelAllocateDirectMemory(std::int64_t search_start, std::int64_t search_end,
                                      std::size_t length, std::size_t alignment, int memory_type,
                                      std::int64_t *physical_address);
    int sceKernelMapDirectMemory(void **address, std::size_t length, int protection, int flags,
                                 std::int64_t physical_address, std::size_t alignment);
    int sceKernelSendNotificationRequest(std::uint32_t device, void *request, std::size_t size,
                                         int blocking);
    int sceKernelUsleep(std::uint32_t microseconds);
    int sceSystemServiceHideSplashScreen();
    int sceSystemServiceLoadExec(const char *path, char *const argv[]);

    int sceVideoOutOpen(std::int32_t user_id, std::int32_t bus_type, std::int32_t index,
                        const void *param);
    int sceVideoOutSetFlipRate(std::int32_t handle, std::int32_t rate);
    int sceVideoOutSubmitFlip(std::int32_t handle, std::int32_t buffer_index,
                              std::uint32_t flip_mode, std::int64_t flip_argument);
    int sceVideoOutWaitVblank(std::int32_t handle);

    struct SceVideoOutBuffer
    {
        void *data;
        void *metadata;
        void *reserved0;
        void *reserved1;
    };
    struct SceVideoOutAttribute
    {
        std::uint8_t reserved[80];
    };
    void sceVideoOutSetBufferAttribute2(SceVideoOutAttribute *attribute,
                                        std::uint64_t pixel_format, std::uint32_t tiling_mode,
                                        std::uint32_t width, std::uint32_t height,
                                        std::uint64_t option, std::uint32_t dcc_control,
                                        std::uint64_t dcc_clear_color);
    int sceVideoOutRegisterBuffers2(std::int32_t handle, std::int32_t set_index,
                                    std::int32_t buffer_index_start, SceVideoOutBuffer *buffers,
                                    std::int32_t buffer_count, SceVideoOutAttribute *attribute,
                                    std::int32_t category, void *option);

    int sceUserServiceInitialize(void *params);
    int sceUserServiceGetInitialUser(std::int32_t *user_id);
    int sceUserServiceGetForegroundUser(std::int32_t *user_id);

    int scePadInit();
    int scePadOpen(std::int32_t user_id, std::int32_t type, std::int32_t index, const void *param);
    int scePadClose(std::int32_t handle);
    int scePadReadState(std::int32_t handle, void *data);
    int scePadRead(std::int32_t handle, void *data, std::int32_t count);

    int sceAudioOutInit();
    int sceAudioOutOpen(std::int32_t user_id, std::int32_t type, std::int32_t index,
                        std::uint32_t len, std::uint32_t freq, std::uint32_t param);
    int sceAudioOutOutput(std::int32_t handle, const void *ptr);
    int sceAudioOutClose(std::int32_t handle);
    int sceAudioOutSetVolume(std::int32_t handle, std::uint32_t flag, std::int32_t *vol);

    struct SceNetEtherAddr
    {
        std::uint8_t data[6];
    };
    int sceNetInit();
    int sceNetGetMacAddress(SceNetEtherAddr *addr, int flags);
}

namespace luka::ps5
{
namespace
{

constexpr std::size_t kFrameBytes = 0x1000000;
constexpr std::size_t kMemoryBytes = kFrameBytes * 2;
constexpr std::size_t kMemoryAlignment = 0x200000;
constexpr int kMemoryTypeWcGarlic = 3;
constexpr int kMapProtection = 0x33;
constexpr std::uint64_t kPixelFormatRgba8Srgb = UINT64_C(0x8000000022000000);
constexpr unsigned kTileBlocksX = (kScreenWidth + 127U) >> 7;
constexpr unsigned kTileBlocksY = (kScreenHeight + 127U) >> 7;
constexpr std::size_t kTiledSurfaceBytes =
    static_cast<std::size_t>(kTileBlocksX) * kTileBlocksY * 65536U;

// Exact PS5 ScePadData layout (0x78 bytes, verified against working PPSA99000)
struct PadData
{
    std::uint32_t buttons;      // 0x00
    std::uint8_t left_stick_x;  // 0x04
    std::uint8_t left_stick_y;  // 0x05
    std::uint8_t right_stick_x; // 0x06
    std::uint8_t right_stick_y; // 0x07
    std::uint8_t analog_l2;     // 0x08
    std::uint8_t analog_r2;     // 0x09
    std::uint8_t pad_a[0x42];   // 0x0A..0x4B
    std::uint32_t connected;    // 0x4C
    std::uint64_t timestamp;    // 0x50
    std::uint8_t pad_b[0x20];   // 0x58..0x77
};
static_assert(sizeof(PadData) == 0x78, "ScePadData must be 0x78 bytes");

struct NotificationRequest
{
    std::uint8_t reserved[45];
    char message[3075];
};

inline void flush_range(void *address, std::size_t length) noexcept
{
    auto *at = static_cast<std::uint8_t *>(address);
    const auto *end = at + length;
    for (; at < end; at += 64)
        __asm__ volatile("clflush (%0)" : : "r"(at) : "memory");
    __asm__ volatile("mfence" ::: "memory");
}

struct TileLut
{
    std::uint32_t y_px[128];
    std::uint32_t x4_px[32];
    TileLut() noexcept
    {
        for (unsigned ly = 0; ly < 128; ++ly)
        {
            std::uint32_t b = ((ly << 4) & 0x70U) ^ ((ly << 5) & 0xf00U) ^
                              ((ly << 9) & 0x1000U) ^ ((ly << 8) & 0x4000U);
            y_px[ly] = b >> 2;
        }
        for (unsigned lx4 = 0; lx4 < 32; ++lx4)
        {
            unsigned lx = lx4 << 2;
            std::uint32_t b = ((lx << 5) & 0x380U) ^ ((lx << 4) & 0x400U) ^
                              ((lx << 6) & 0x800U) ^ ((lx << 9) & 0xa000U);
            x4_px[lx4] = b >> 2;
        }
    }
};

inline void blit_frame(std::uint32_t *dst, const std::uint32_t *src) noexcept
{
    static const TileLut lut{};
    for (unsigned by = 0; by < kTileBlocksY; ++by)
    {
        const unsigned y_base = by << 7;
        const unsigned y_max = (y_base + 128U <= static_cast<unsigned>(kScreenHeight))
                                   ? 128U
                                   : (static_cast<unsigned>(kScreenHeight) - y_base);
        for (unsigned bx = 0; bx < kTileBlocksX; ++bx)
        {
            std::uint32_t *tile_dst = dst + (static_cast<std::size_t>(by * kTileBlocksX + bx) << 14);
            const unsigned x_base = bx << 7;
            for (unsigned ly = 0; ly < y_max; ++ly)
            {
                const std::uint32_t *row_src =
                    src + static_cast<std::size_t>(y_base + ly) * kScreenWidth + x_base;
                const std::uint32_t y_off = lut.y_px[ly];
                for (unsigned lx4 = 0; lx4 < 32; ++lx4)
                {
                    std::memcpy(tile_dst + (y_off ^ lut.x4_px[lx4]), row_src + (lx4 << 2), 16);
                }
            }
        }
    }
    flush_range(dst, kTiledSurfaceBytes);
}

bool ensure_dir(const std::string &path) noexcept
{
    struct stat st{};
    if (stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) return true;
    return mkdir(path.c_str(), 0777) == 0;
}

} // namespace

Platform::~Platform()
{
    if (audio_handle_ >= 0)
    {
        sceAudioOutClose(audio_handle_);
        audio_handle_ = -1;
    }
    if (pad_handle_ >= 0)
    {
        scePadClose(pad_handle_);
        pad_handle_ = -1;
    }
    if (backbuf_)
    {
        std::free(backbuf_);
        backbuf_ = nullptr;
    }
}

bool Platform::init_video()
{
    (void)sceSystemServiceHideSplashScreen();
    video_handle_ = sceVideoOutOpen(0xFF, 0, 0, nullptr);
    if (video_handle_ < 0) return false;

    const std::size_t pool_size = sceKernelGetDirectMemorySize();
    if (pool_size < kMemoryBytes) return false;

    std::int64_t phys = 0;
    if (sceKernelAllocateDirectMemory(0, static_cast<std::int64_t>(pool_size), kMemoryBytes,
                                      kMemoryAlignment, kMemoryTypeWcGarlic, &phys) != 0)
    {
        return false;
    }
    void *mapped = nullptr;
    if (sceKernelMapDirectMemory(&mapped, kMemoryBytes, kMapProtection, 0, phys, kMemoryAlignment) != 0 ||
        !mapped)
    {
        return false;
    }
    fb_mem_[0] = reinterpret_cast<std::uint32_t *>(mapped);
    fb_mem_[1] = reinterpret_cast<std::uint32_t *>(static_cast<std::uint8_t *>(mapped) + kFrameBytes);
    std::memset(fb_mem_[0], 0, kFrameBytes);
    std::memset(fb_mem_[1], 0, kFrameBytes);
    flush_range(mapped, kMemoryBytes);

    SceVideoOutAttribute attr{};
    (void)sceVideoOutSetFlipRate(video_handle_, 0);
    sceVideoOutSetBufferAttribute2(&attr, kPixelFormatRgba8Srgb, 0, kScreenWidth,
                                   kScreenHeight, 0, 0, 0);
    SceVideoOutBuffer bufs[2]{};
    bufs[0].data = fb_mem_[0];
    bufs[1].data = fb_mem_[1];
    if (sceVideoOutRegisterBuffers2(video_handle_, 0, 0, bufs, 2, &attr, 0, nullptr) != 0)
    {
        return false;
    }

    backbuf_ = static_cast<std::uint32_t *>(
        std::calloc(static_cast<std::size_t>(kScreenWidth) * kScreenHeight, sizeof(std::uint32_t)));
    return backbuf_ != nullptr;
}

bool Platform::init_pad()
{
    (void)sceUserServiceInitialize(nullptr);
    std::int32_t user_id = 0;
    if (sceUserServiceGetInitialUser(&user_id) != 0)
    {
        if (sceUserServiceGetForegroundUser(&user_id) != 0)
            user_id = 0x10000000;
    }
    (void)scePadInit();
    for (int attempt = 0; attempt < 20; ++attempt)
    {
        pad_handle_ = scePadOpen(user_id, 0, 0, nullptr);
        if (pad_handle_ >= 0) break;
        sceKernelUsleep(50000);
    }
    return pad_handle_ >= 0;
}

bool Platform::init_audio()
{
    sceAudioOutInit();
    // 48kHz Stereo S16LE (param=1 = SCE_AUDIO_OUT_PARAM_FORMAT_S16_STEREO), 1024 samples
    audio_handle_ = sceAudioOutOpen(0xFF, 0 /* MAIN */, 0, 1024, 48000, 1);
    if (audio_handle_ >= 0)
    {
        std::int32_t vols[8] = {32768, 32768, 0, 0, 0, 0, 0, 0};
        sceAudioOutSetVolume(audio_handle_, 0x3, vols);
        return true;
    }
    return false;
}

bool Platform::init_network()
{
    sceNetInit();
    SceNetEtherAddr eth{};
    if (sceNetGetMacAddress(&eth, 0) == 0)
    {
        bool nonzero = false;
        for (int i = 0; i < 6; ++i)
            if (eth.data[i] != 0) nonzero = true;
        if (nonzero)
        {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X",
                          eth.data[0], eth.data[1], eth.data[2],
                          eth.data[3], eth.data[4], eth.data[5]);
            mac_ = buf;
            return true;
        }
    }
    return false;
}

void Platform::present()
{
    if (video_handle_ < 0 || !backbuf_) return;
    static std::int64_t flip_arg = 1;
    std::uint32_t *dst = fb_mem_[cur_buf_];
    if (dst) blit_frame(dst, backbuf_);
    sceVideoOutSubmitFlip(video_handle_, cur_buf_, 1 /* VSYNC */, flip_arg++);
    sceVideoOutWaitVblank(video_handle_);
    cur_buf_ ^= 1;
}

std::uint32_t Platform::poll_pad()
{
    std::uint64_t now = monotonic_ms();
    if (pad_handle_ < 0)
    {
        static std::uint64_t last_retry = 0;
        if (now - last_retry >= 500)
        {
            last_retry = now;
            (void)init_pad();
        }
        if (pad_handle_ < 0)
        {
            right_stick_x_ = 128;
            right_stick_y_ = 128;
            return 0;
        }
    }

    PadData samples[64]{};
    PadData sample{};
    int n = scePadRead(pad_handle_, samples, 64);
    if (n > 0)
    {
        sample = samples[n - 1];
    }
    else if (scePadReadState(pad_handle_, &sample) != 0)
    {
        right_stick_x_ = 128;
        right_stick_y_ = 128;
        return 0;
    }
    if (sample.connected == 0)
    {
        right_stick_x_ = 128;
        right_stick_y_ = 128;
        return 0;
    }

    right_stick_x_ = sample.right_stick_x;
    right_stick_y_ = sample.right_stick_y;
    std::uint32_t cur = sample.buttons;
    // Map left stick to D-pad directions with deadzone
    if (sample.left_stick_x < 64) cur |= static_cast<std::uint32_t>(PadBtn::Left);
    else if (sample.left_stick_x > 192) cur |= static_cast<std::uint32_t>(PadBtn::Right);
    if (sample.left_stick_y < 64) cur |= static_cast<std::uint32_t>(PadBtn::Up);
    else if (sample.left_stick_y > 192) cur |= static_cast<std::uint32_t>(PadBtn::Down);

    std::uint32_t pressed = cur & ~prev_buttons_;

    constexpr std::uint32_t kRepeatMask =
        static_cast<std::uint32_t>(PadBtn::Up) |
        static_cast<std::uint32_t>(PadBtn::Down) |
        static_cast<std::uint32_t>(PadBtn::Left) |
        static_cast<std::uint32_t>(PadBtn::Right);

    std::uint32_t dir_held = cur & kRepeatMask;
    if (dir_held != 0)
    {
        if ((pressed & kRepeatMask) != 0)
        {
            repeat_btn_ = pressed & kRepeatMask;
            repeat_next_ms_ = now + 380;
        }
        else if ((dir_held & repeat_btn_) != 0 && now >= repeat_next_ms_)
        {
            pressed |= repeat_btn_;
            repeat_next_ms_ = now + 115;
        }
    }
    else
    {
        repeat_btn_ = 0;
    }

    prev_buttons_ = cur;
    return pressed;
}

void Platform::audio_output_s16(const std::int16_t *stereo_samples, int sample_count)
{
    if (audio_handle_ < 0 || !stereo_samples || sample_count <= 0)
    {
        sleep_us(20000);
        return;
    }
    sceAudioOutOutput(audio_handle_, stereo_samples);
}

std::string Platform::local_ip() const
{
    // UDP socket route probe (no libSceNetCtl dependency required)
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd >= 0)
    {
        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_port = htons(53);
        inet_pton(AF_INET, "8.8.8.8", &dst.sin_addr);
        if (connect(fd, reinterpret_cast<sockaddr *>(&dst), sizeof(dst)) == 0)
        {
            sockaddr_in local{};
            socklen_t len = sizeof(local);
            if (getsockname(fd, reinterpret_cast<sockaddr *>(&local), &len) == 0)
            {
                char out[INET_ADDRSTRLEN]{};
                if (inet_ntop(AF_INET, &local.sin_addr, out, sizeof(out)))
                {
                    close(fd);
                    return out;
                }
            }
        }
        close(fd);
    }
    return "127.0.0.1";
}

void Platform::notify(const std::string &msg)
{
    NotificationRequest req{};
    std::snprintf(req.message, sizeof(req.message), "%s", msg.c_str());
    sceKernelSendNotificationRequest(0, &req, sizeof(req), 0);
}

void Platform::sleep_us(std::uint32_t us)
{
    sceKernelUsleep(us);
}

std::uint64_t Platform::monotonic_ms()
{
    auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

std::string Platform::storage_dir()
{
    static std::string cached;
    if (!cached.empty()) return cached;
    if (ensure_dir("/download0"))
    {
        cached = "/download0";
        return cached;
    }
    if (ensure_dir("/data/lukatv"))
    {
        cached = "/data/lukatv";
        return cached;
    }
    ensure_dir("/tmp/lukatv");
    cached = "/tmp/lukatv";
    return cached;
}

bool Platform::read_file(const std::string &path, std::string &out)
{
    out.clear();
    int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0) return false;
    char buf[4096];
    for (;;)
    {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0)
        {
            close(fd);
            return false;
        }
        if (n == 0) break;
        out.append(buf, static_cast<std::size_t>(n));
    }
    close(fd);
    return true;
}

bool Platform::read_binary_file(const std::string &path, std::vector<std::uint8_t> &out)
{
    out.clear();
    int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0) return false;
    std::uint8_t buf[8192];
    for (;;)
    {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0)
        {
            close(fd);
            return false;
        }
        if (n == 0) break;
        out.insert(out.end(), buf, buf + n);
    }
    close(fd);
    return true;
}

bool Platform::write_file(const std::string &path, const std::string &content)
{
    std::string tmp = path + ".tmp";
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return false;
    std::size_t off = 0;
    while (off < content.size())
    {
        ssize_t n = write(fd, content.data() + off, content.size() - off);
        if (n <= 0)
        {
            close(fd);
            unlink(tmp.c_str());
            return false;
        }
        off += static_cast<std::size_t>(n);
    }
    close(fd);
    if (rename(tmp.c_str(), path.c_str()) != 0)
    {
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

[[noreturn]] void Platform::exit_app()
{
    if (audio_handle_ >= 0)
    {
        sceAudioOutClose(audio_handle_);
        audio_handle_ = -1;
    }
    if (pad_handle_ >= 0)
    {
        scePadClose(pad_handle_);
        pad_handle_ = -1;
    }
    (void)sceSystemServiceLoadExec("exit", nullptr);
    for (;;)
    {
        sceKernelUsleep(100000);
    }
}

} // namespace luka::ps5
