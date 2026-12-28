#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace luka
{

struct HttpResponse
{
    int status{0};
    std::string body;
    std::int64_t server_date_sec{0}; // Parsed HTTP Date header (epoch seconds, 0 if missing)
    std::string error;
    bool network_error{false};
};

struct HttpRequestOpts
{
    std::string user_agent;
    std::string referer;
    std::vector<std::string> headers; // "Key: Value"
    int connect_timeout_sec{5};
    int timeout_sec{12};
    std::size_t max_bytes{16 * 1024 * 1024};
};

namespace http
{
void init_global();
void cleanup_global();
HttpResponse get(const std::string &url, const HttpRequestOpts &opts = {});
HttpResponse stalker_get(const std::string &url, const std::string &mac,
                         const std::string &token, const std::string &referer,
                         const std::string &ua, int timeout_sec = 8);
std::string url_encode(const std::string &s);
} // namespace http

} // namespace luka
