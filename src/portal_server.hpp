#pragma once

#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <atomic>

namespace luka
{

struct PairingAccount
{
    std::string type; // XTREAM | STALKER | M3U
    std::string name;
    std::string host;
    std::string username;
    std::string password;
    std::string mac;
};

struct PairingKeys
{
    std::string tmdb_api_key;
    std::string subdl_api_key;
};

// Lightweight POSIX socket HTTP server serving the LukaTV mobile QR pairing page.
class PortalServer
{
  public:
    PortalServer() = default;
    ~PortalServer();

    PortalServer(const PortalServer &) = delete;
    PortalServer &operator=(const PortalServer &) = delete;

    bool start();
    void stop();

    bool is_running() const noexcept { return running_.load(); }
    int port() const noexcept { return port_; }

    bool pop_account(PairingAccount &out);
    bool pop_keys(PairingKeys &out);

  private:
    void accept_loop();
    void handle_client(int fd);

    int listen_fd_{-1};
    int port_{8787};
    std::atomic<bool> running_{false};
    std::thread accept_thread_;

    std::mutex mutex_;
    std::queue<PairingAccount> accounts_;
    std::queue<PairingKeys> keys_;
};

} // namespace luka
