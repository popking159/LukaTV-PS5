#include "http_client.hpp"

#include <curl/curl.h>
#include <sys/socket.h>

#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace luka::http
{
namespace
{

constexpr const char *kMagUa =
    "Mozilla/5.0 (QtEmbedded; U; Linux; C) AppleWebKit/533.3 (KHTML, like Gecko) MAG200 stbapp ver: 2 rev: 250 Safari/533.3";

struct WriteCtx
{
    std::string *body;
    std::size_t max_bytes;
    bool overflow{false};
};

std::size_t write_cb(void *ptr, std::size_t size, std::size_t nmemb, void *userdata)
{
    auto *ctx = static_cast<WriteCtx *>(userdata);
    std::size_t total = size * nmemb;
    if (ctx->body->size() + total > ctx->max_bytes)
    {
        ctx->overflow = true;
        return 0;
    }
    ctx->body->append(static_cast<const char *>(ptr), total);
    return total;
}

std::size_t header_cb(char *buffer, std::size_t size, std::size_t nitems, void *userdata)
{
    std::size_t total = size * nitems;
    auto *date_out = static_cast<std::int64_t *>(userdata);
    if (total > 6 && strncasecmp(buffer, "Date:", 5) == 0)
    {
        std::string val(buffer + 5, total - 5);
        while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) val.erase(val.begin());
        while (!val.empty() && (val.back() == '\r' || val.back() == '\n' || val.back() == ' '))
            val.pop_back();
        time_t t = curl_getdate(val.c_str(), nullptr);
        if (t > 0) *date_out = static_cast<std::int64_t>(t);
    }
    return total;
}

int ps5_sockopt_cb(void * /*clientp*/, curl_socket_t curlfd, curlsocktype /*purpose*/)
{
    int one = 1;
    (void)setsockopt(static_cast<int>(curlfd), SOL_SOCKET, 0x1200 /* SO_NBIO */, &one, sizeof(one));
    return CURL_SOCKOPT_OK;
}

} // namespace

void init_global()
{
    curl_global_init(CURL_GLOBAL_ALL);
}

void cleanup_global()
{
    curl_global_cleanup();
}

HttpResponse get(const std::string &url, const HttpRequestOpts &opts)
{
    HttpResponse res;
    if (url.empty())
    {
        res.error = "Empty URL";
        res.network_error = true;
        return res;
    }
    CURL *c = curl_easy_init();
    if (!c)
    {
        res.error = "curl_easy_init failed";
        res.network_error = true;
        return res;
    }

    WriteCtx wctx{&res.body, opts.max_bytes, false};
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_MAXREDIRS, 6L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, static_cast<long>(opts.connect_timeout_sec));
    curl_easy_setopt(c, CURLOPT_TIMEOUT, static_cast<long>(opts.timeout_sec));
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_IPRESOLVE, CURL_IPRESOLVE_V4);
    curl_easy_setopt(c, CURLOPT_SOCKOPTFUNCTION, ps5_sockopt_cb);
    curl_easy_setopt(c, CURLOPT_ACCEPT_ENCODING, "");
    // PS5 homebrew sandbox has no system CA bundle
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, write_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &wctx);
    curl_easy_setopt(c, CURLOPT_HEADERFUNCTION, header_cb);
    curl_easy_setopt(c, CURLOPT_HEADERDATA, &res.server_date_sec);

    if (!opts.user_agent.empty())
        curl_easy_setopt(c, CURLOPT_USERAGENT, opts.user_agent.c_str());
    else
        curl_easy_setopt(c, CURLOPT_USERAGENT, "LukaTV-PS5/1.0");

    if (!opts.referer.empty())
        curl_easy_setopt(c, CURLOPT_REFERER, opts.referer.c_str());

    struct curl_slist *hdr_list = nullptr;
    for (const auto &h : opts.headers)
        hdr_list = curl_slist_append(hdr_list, h.c_str());
    if (hdr_list) curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdr_list);

    char errbuf[CURL_ERROR_SIZE] = {};
    curl_easy_setopt(c, CURLOPT_ERRORBUFFER, errbuf);

    CURLcode rc = curl_easy_perform(c);
    long code = 0;
    long os_err = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_getinfo(c, CURLINFO_OS_ERRNO, &os_err);
    res.status = static_cast<int>(code);

    if (hdr_list) curl_slist_free_all(hdr_list);
    curl_easy_cleanup(c);

    if (wctx.overflow)
    {
        res.error = "Response exceeded limit";
        res.network_error = false;
        return res;
    }
    if (rc != CURLE_OK)
    {
        res.network_error = true;
        res.error = (errbuf[0] != '\0') ? std::string(errbuf) : std::string(curl_easy_strerror(rc));
        if (os_err != 0)
            res.error += " [errno=" + std::to_string(os_err) + "]";
    }
    return res;
}

HttpResponse stalker_get(const std::string &url, const std::string &mac,
                         const std::string &token, const std::string &referer,
                         const std::string &ua, int timeout_sec)
{
    HttpRequestOpts opts;
    opts.user_agent = ua.empty() ? kMagUa : ua;
    opts.referer = referer;
    opts.connect_timeout_sec = 5;
    opts.timeout_sec = timeout_sec;
    opts.headers.push_back("X-User-Agent: Model: MAG250; Link: WiFi");
    if (!mac.empty())
        opts.headers.push_back("Cookie: mac=" + mac + "; stb_lang=en; timezone=GMT");
    if (!token.empty())
        opts.headers.push_back("Authorization: Bearer " + token);
    return get(url, opts);
}

std::string url_encode(const std::string &s)
{
    std::string out;
    out.reserve(s.size() * 2);
    static const char *hex = "0123456789ABCDEF";
    for (unsigned char c : s)
    {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~')
        {
            out.push_back(static_cast<char>(c));
        }
        else
        {
            out.push_back('%');
            out.push_back(hex[(c >> 4) & 0xFu]);
            out.push_back(hex[c & 0xFu]);
        }
    }
    return out;
}

int ps5_sockopt_cb(void * /*clientp*/, curl_socket_t curlfd, curlsocktype /*purpose*/)
{
    int one = 1;
    (void)setsockopt(static_cast<int>(curlfd), SOL_SOCKET, 0x1200 /* SO_NBIO */, &one, sizeof(one));
    return CURL_SOCKOPT_OK;
}

} // namespace luka::http
