#include "iptv.hpp"
#include "http_client.hpp"
#include "json.hpp"
#include "ps5_platform.hpp"

#include <minizip/unzip.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

namespace luka
{
namespace
{

constexpr const char *kActivationUrl = "https://pastebin.com/raw/hUH2tf0J";

const std::vector<UserAgentPreset> kUaPresets = {
    {"webOS TV (Default)", "Mozilla/5.0 (Web0S; Linux/SmartTV) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/94.0.4606.128 Safari/537.36"},
    {"MAG250 STB", "Mozilla/5.0 (QtEmbedded; U; Linux; C) AppleWebKit/533.3 (KHTML, like Gecko) MAG200 stbapp ver: 2 rev: 250 Safari/533.3"},
    {"VLC Player", "VLC/3.0.20 LibVLC/3.0.20"},
    {"IPTV Smarters", "IPTVSmartersPro"},
    {"TiviMate", "TiviMate/4.7.0"},
    {"ExoPlayer", "ExoPlayerLib/2.19.1"},
    {"Kodi", "Kodi/20.2 (Windows NT 10.0; Win64; x64)"},
    {"Lavf / FFmpeg", "Lavf/60.16.100"},
};

std::string trim(const std::string &s)
{
    std::size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    std::size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string to_lower(std::string s)
{
    for (char &c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string to_upper(std::string s)
{
    for (char &c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

bool ends_with(const std::string &s, const std::string &suf)
{
    return s.size() >= suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0;
}

std::string strip_trailing_slash(std::string s)
{
    s = trim(s);
    while (!s.empty() && s.back() == '/') s.pop_back();
    return s;
}

std::string origin_of(const std::string &url)
{
    std::size_t scheme = url.find("://");
    if (scheme == std::string::npos) return url;
    std::size_t slash = url.find('/', scheme + 3);
    if (slash == std::string::npos) return url;
    return url.substr(0, slash);
}

std::string path_of(const std::string &url)
{
    std::size_t scheme = url.find("://");
    if (scheme == std::string::npos) return "";
    std::size_t slash = url.find('/', scheme + 3);
    if (slash == std::string::npos) return "";
    std::string p = url.substr(slash);
    std::size_t q = p.find('?');
    if (q != std::string::npos) p.resize(q);
    return p;
}

std::string resolve_img(const std::string &raw, const std::string &host)
{
    std::string s = trim(raw);
    if (s.empty()) return "";
    if (s.rfind("http://", 0) == 0 || s.rfind("https://", 0) == 0) return s;
    if (s.rfind("//", 0) == 0) return "http:" + s;
    if (!host.empty())
    {
        std::string orig = origin_of(host);
        if (!s.empty() && s[0] == '/') return orig + s;
        return orig + "/stalker_portal/misc/logos/320/" + s;
    }
    return s;
}

std::int64_t parse_date_iso_or_dmy(const std::string &raw, std::string &iso_out)
{
    std::string s = trim(raw);
    int y = 0, mo = 0, d = 0;
    if (s.size() == 10 && s[4] == '-' && s[7] == '-')
    {
        y = std::atoi(s.substr(0, 4).c_str());
        mo = std::atoi(s.substr(5, 2).c_str());
        d = std::atoi(s.substr(8, 2).c_str());
    }
    else if (s.size() == 10 && (s[2] == '/' || s[2] == '-') && (s[5] == '/' || s[5] == '-'))
    {
        d = std::atoi(s.substr(0, 2).c_str());
        mo = std::atoi(s.substr(3, 2).c_str());
        y = std::atoi(s.substr(6, 4).c_str());
    }
    else
    {
        return 0;
    }
    if (y < 2020 || y > 2100 || mo < 1 || mo > 12 || d < 1 || d > 31) return 0;
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", y, mo, d);
    iso_out = buf;
    // Howard Hinnant civil-from-days formula (pure UTC, no timegm dependency)
    std::int64_t yy = y - (mo <= 2 ? 1 : 0);
    std::int64_t era = (yy >= 0 ? yy : yy - 399) / 400;
    std::int64_t yoe = yy - era * 400;
    std::int64_t mp = mo + (mo > 2 ? -3 : 9);
    std::int64_t doy = (153 * mp + 2) / 5 + d - 1;
    std::int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    std::int64_t days = era * 146097 + doe - 719468;
    return days * 86400 + 23 * 3600 + 59 * 60 + 59;
}

std::string find_mac_in_line(const std::string &line)
{
    if (line.size() < 17) return "";
    auto is_hex = [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    };
    for (std::size_t i = 0; i + 17 <= line.size(); ++i)
    {
        bool ok = true;
        for (int g = 0; g < 6; ++g)
        {
            if (!is_hex(line[i + g * 3]) || !is_hex(line[i + g * 3 + 1])) { ok = false; break; }
            if (g < 5 && line[i + g * 3 + 2] != ':' && line[i + g * 3 + 2] != '-') { ok = false; break; }
        }
        if (ok) return normalize_mac(line.substr(i, 17));
    }
    return "";
}

std::string format_epoch_date(std::int64_t ts)
{
    if (ts <= 0) return "";
    time_t tt = static_cast<time_t>(ts);
    tm utc{};
    gmtime_r(&tt, &utc);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", utc.tm_year + 1900, utc.tm_mon + 1, utc.tm_mday);
    return buf;
}

std::string config_path()
{
    return ps5::Platform::storage_dir() + "/config.json";
}

std::string rewrite_fmt(const std::string &url, const std::string &target_fmt)
{
    if (url.empty() || target_fmt.empty()) return url;
    std::string out = url;
    for (const char *ext : {".m3u8", ".ts"})
    {
        std::size_t p = to_lower(out).find(ext);
        if (p != std::string::npos)
        {
            std::size_t len = std::strlen(ext);
            std::string rep = "." + target_fmt;
            out.replace(p, len, rep);
            return out;
        }
    }
    for (const char *param : {"extension=", "output=", "type="})
    {
        std::size_t p = to_lower(out).find(param);
        if (p != std::string::npos)
        {
            std::size_t vs = p + std::strlen(param);
            if (to_lower(out.substr(vs, 4)) == "m3u8")
            {
                out.replace(vs, 4, target_fmt);
                return out;
            }
            if (to_lower(out.substr(vs, 2)) == "ts")
            {
                out.replace(vs, 2, target_fmt);
                return out;
            }
        }
    }
    return out;
}

double parse_srt_ts(const std::string &s)
{
    int h = 0, m = 0, sec = 0, ms = 0;
    if (std::sscanf(s.c_str(), "%d:%d:%d,%d", &h, &m, &sec, &ms) == 4 ||
        std::sscanf(s.c_str(), "%d:%d:%d.%d", &h, &m, &sec, &ms) == 4)
    {
        return h * 3600.0 + m * 60.0 + sec + ms / 1000.0;
    }
    return 0.0;
}

std::string decode_cp1256_to_utf8(const std::string &raw)
{
    static constexpr std::uint16_t kCp1256[128] = {
        0x20AC,0x067E,0x201A,0x0192,0x201E,0x2026,0x2020,0x2021,0x02C6,0x2030,0x0679,0x2039,0x0152,0x0686,0x0698,0x0688,
        0x06AF,0x2018,0x2019,0x201C,0x201D,0x2022,0x2013,0x2014,0x06A9,0x2122,0x0691,0x203A,0x0153,0x200C,0x200D,0x06BA,
        0x00A0,0x060C,0x00A2,0x00A3,0x00A4,0x00A5,0x00A6,0x00A7,0x00A8,0x00A9,0x06BE,0x00AB,0x00AC,0x00AD,0x00AE,0x00AF,
        0x00B0,0x00B1,0x00B2,0x00B3,0x00B4,0x00B5,0x00B6,0x00B7,0x00B8,0x00B9,0x061B,0x00BB,0x00BC,0x00BD,0x00BE,0x061F,
        0x06C1,0x0621,0x0622,0x0623,0x0624,0x0625,0x0626,0x0627,0x0628,0x0629,0x062A,0x062B,0x062C,0x062D,0x062E,0x062F,
        0x0630,0x0631,0x0632,0x0633,0x0634,0x0635,0x0636,0x00D7,0x0637,0x0638,0x0639,0x063A,0x0640,0x0641,0x0642,0x0643,
        0x00E0,0x0644,0x00E2,0x0645,0x0646,0x0647,0x0648,0x00E7,0x00E8,0x00E9,0x00EA,0x00EB,0x0649,0x064A,0x00EE,0x00EF,
        0x064B,0x064C,0x064D,0x064E,0x00F4,0x064F,0x0650,0x00F7,0x0651,0x00F9,0x0652,0x00FB,0x00FC,0x200E,0x200F,0x06D2
    };
    std::string out;
    out.reserve(raw.size() * 2);
    for (unsigned char c : raw)
    {
        std::uint32_t cp = (c < 0x80u) ? c : kCp1256[c - 0x80u];
        if (cp <= 0x7Fu) out.push_back(static_cast<char>(cp));
        else if (cp <= 0x7FFu)
        {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
        else
        {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }
    return out;
}

bool looks_valid_utf8(const std::string &s) noexcept
{
    std::size_t i = 0;
    while (i < s.size())
    {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if (c < 0x80u) ++i;
        else if ((c & 0xE0u) == 0xC0u)
        {
            if (i + 1 >= s.size() || (static_cast<unsigned char>(s[i + 1]) & 0xC0u) != 0x80u) return false;
            i += 2;
        }
        else if ((c & 0xF0u) == 0xE0u)
        {
            if (i + 2 >= s.size() || (static_cast<unsigned char>(s[i + 1]) & 0xC0u) != 0x80u ||
                (static_cast<unsigned char>(s[i + 2]) & 0xC0u) != 0x80u) return false;
            i += 3;
        }
        else if ((c & 0xF8u) == 0xF0u)
        {
            if (i + 3 >= s.size()) return false;
            i += 4;
        }
        else return false;
    }
    return true;
}

std::string strip_html_tags(const std::string &s)
{
    std::string out;
    out.reserve(s.size());
    bool in_tag = false;
    for (char c : s)
    {
        if (c == '<') { in_tag = true; continue; }
        if (c == '>') { in_tag = false; continue; }
        if (!in_tag) out.push_back(c);
    }
    return out;
}

} // namespace

const std::vector<UserAgentPreset> &ua_presets()
{
    return kUaPresets;
}

std::string normalize_mac(const std::string &raw)
{
    std::string hex;
    for (char c : raw)
    {
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))
            hex.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    }
    if (hex.size() == 12)
    {
        std::string out;
        for (int i = 0; i < 6; ++i)
        {
            if (i > 0) out.push_back(':');
            out.push_back(hex[i * 2]);
            out.push_back(hex[i * 2 + 1]);
        }
        return out;
    }
    return to_upper(trim(raw));
}

std::string item_resume_key(const Account &acc, const MediaItem &item)
{
    return acc.host + "|" + item.kind + "|" + item.id;
}

std::string format_days_left(const Account &acc)
{
    if (acc.exp_ts <= 0) return acc.expiry.empty() ? "" : acc.expiry;
    std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
    std::int64_t diff = acc.exp_ts - now;
    if (diff <= 0) return "Expired";
    int days = static_cast<int>(std::ceil(static_cast<double>(diff) / 86400.0));
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%d Days left", std::max(1, days));
    return buf;
}

bool Config::load()
{
    std::string raw;
    if (!ps5::Platform::read_file(config_path(), raw)) return false;
    Json root;
    if (!Json::parse(raw, root, true) || !root.is_object()) return false;

    theme = root.get_str("theme", "cyan");
    stream_format = root.get_str("streamFormat", "m3u8");
    buffer_mode = root.get_str("bufferMode", "medium");
    ua_index = static_cast<int>(root.get_int("uaIndex", 0));
    if (ua_index < 0 || ua_index >= static_cast<int>(kUaPresets.size())) ua_index = 0;
    tmdb_api_key = root.get_str("tmdbApiKey");
    subdl_api_key = root.get_str("subdlApiKey");
    subdl_lang = root.get_str("subdlLang", "EN");
    sub_color = root.get_str("subColor", "#FFFFFF");
    sub_font_size = static_cast<int>(root.get_int("subFontSize", 34));
    sub_pos_y = std::clamp(static_cast<int>(root.get_int("subPosY", 88)), 64, 96);
    sub_sync_sec = std::clamp(root.get_num("subSyncSec", 0.0), -30.0, 30.0);
    seek_step_sec = static_cast<int>(root.get_int("seekStepSec", 30));
    if (seek_step_sec <= 0) seek_step_sec = 30;
    active_account_idx = static_cast<int>(root.get_int("activeAccountIdx", 0));

    accounts.clear();
    if (const Json *arr = root.find("accounts"); arr && arr->is_array())
    {
        for (const auto &j : arr->as_array())
        {
            Account a;
            a.type = j.get_str("type", "XTREAM");
            a.name = j.get_str("name");
            a.host = j.get_str("host");
            a.username = j.get_str("username");
            a.password = j.get_str("password");
            a.mac = j.get_str("mac");
            a.expiry = j.get_str("expiry");
            a.exp_ts = j.get_int("expTs", 0);
            a.last_status = j.get_str("lastStatus");
            if (!a.host.empty()) accounts.push_back(std::move(a));
        }
    }
    if (active_account_idx >= static_cast<int>(accounts.size())) active_account_idx = 0;

    favorites.clear();
    if (const Json *farr = root.find("favorites"); farr && farr->is_array())
    {
        for (const auto &j : farr->as_array())
        {
            MediaItem m;
            m.kind = j.get_str("kind");
            m.id = j.get_str("id");
            m.name = j.get_str("name");
            m.poster = j.get_str("poster");
            m.url = j.get_str("url");
            m.cmd = j.get_str("cmd");
            favorites.push_back(std::move(m));
        }
    }

    resume.clear();
    if (const Json *rarr = root.find("resume"); rarr && rarr->is_object())
    {
        for (const auto &kv : rarr->as_object())
        {
            ResumePoint rp;
            rp.pos_sec = kv.second.get_num("pos", 0.0);
            rp.dur_sec = kv.second.get_num("dur", 0.0);
            rp.ts = kv.second.get_int("ts", 0);
            if (rp.pos_sec >= 5.0) resume.emplace_back(kv.first, rp);
        }
    }
    return true;
}

bool Config::save() const
{
    Json root = Json::make_object();
    root.set("theme", theme);
    root.set("streamFormat", stream_format);
    root.set("bufferMode", buffer_mode);
    root.set("uaIndex", ua_index);
    root.set("tmdbApiKey", tmdb_api_key);
    root.set("subdlApiKey", subdl_api_key);
    root.set("subdlLang", subdl_lang);
    root.set("subColor", sub_color);
    root.set("subFontSize", sub_font_size);
    root.set("subPosY", sub_pos_y);
    root.set("subSyncSec", sub_sync_sec);
    root.set("seekStepSec", seek_step_sec);
    root.set("activeAccountIdx", active_account_idx);

    Json arr = Json::make_array();
    for (const auto &a : accounts)
    {
        Json j = Json::make_object();
        j.set("type", a.type);
        j.set("name", a.name);
        j.set("host", a.host);
        j.set("username", a.username);
        j.set("password", a.password);
        j.set("mac", a.mac);
        j.set("expiry", a.expiry);
        j.set("expTs", a.exp_ts);
        j.set("lastStatus", a.last_status);
        arr.push(std::move(j));
    }
    root.set("accounts", std::move(arr));

    Json farr = Json::make_array();
    for (const auto &m : favorites)
    {
        Json j = Json::make_object();
        j.set("kind", m.kind);
        j.set("id", m.id);
        j.set("name", m.name);
        j.set("poster", m.poster);
        j.set("url", m.url);
        j.set("cmd", m.cmd);
        farr.push(std::move(j));
    }
    root.set("favorites", std::move(farr));

    Json rmap = Json::make_object();
    for (const auto &kv : resume)
    {
        Json j = Json::make_object();
        j.set("pos", kv.second.pos_sec);
        j.set("dur", kv.second.dur_sec);
        j.set("ts", kv.second.ts);
        rmap.set(kv.first, std::move(j));
    }
    root.set("resume", std::move(rmap));

    return ps5::Platform::write_file(config_path(), root.dump(true));
}

Account *Config::active_account()
{
    if (accounts.empty()) return nullptr;
    if (active_account_idx < 0 || active_account_idx >= static_cast<int>(accounts.size()))
        active_account_idx = 0;
    return &accounts[static_cast<std::size_t>(active_account_idx)];
}

const Account *Config::active_account() const
{
    if (accounts.empty()) return nullptr;
    int idx = active_account_idx;
    if (idx < 0 || idx >= static_cast<int>(accounts.size())) idx = 0;
    return &accounts[static_cast<std::size_t>(idx)];
}

std::string Config::current_ua() const
{
    int idx = (ua_index >= 0 && ua_index < static_cast<int>(kUaPresets.size())) ? ua_index : 0;
    return kUaPresets[static_cast<std::size_t>(idx)].value;
}

bool Config::is_fav(const MediaItem &item) const
{
    for (const auto &f : favorites)
        if (f.kind == item.kind && f.id == item.id) return true;
    return false;
}

void Config::toggle_fav(const MediaItem &item)
{
    for (std::size_t i = 0; i < favorites.size(); ++i)
    {
        if (favorites[i].kind == item.kind && favorites[i].id == item.id)
        {
            favorites.erase(favorites.begin() + static_cast<std::ptrdiff_t>(i));
            save();
            return;
        }
    }
    favorites.push_back(item);
    save();
}

ResumePoint Config::get_resume(const std::string &key) const
{
    for (const auto &kv : resume)
        if (kv.first == key) return kv.second;
    return {};
}

void Config::set_resume(const std::string &key, double pos_sec, double dur_sec)
{
    if (key.empty()) return;
    if (pos_sec < 5.0 || (dur_sec > 0.0 && pos_sec >= dur_sec * 0.96))
    {
        for (std::size_t i = 0; i < resume.size(); ++i)
        {
            if (resume[i].first == key)
            {
                resume.erase(resume.begin() + static_cast<std::ptrdiff_t>(i));
                save();
                return;
            }
        }
        return;
    }
    ResumePoint rp{pos_sec, dur_sec, static_cast<std::int64_t>(std::time(nullptr))};
    for (auto &kv : resume)
    {
        if (kv.first == key)
        {
            kv.second = rp;
            save();
            return;
        }
    }
    resume.emplace_back(key, rp);
    save();
}

ActivationStatus check_activation(const std::string &mac)
{
    ActivationStatus st;
    st.checked = true;
    st.mac = normalize_mac(mac);

    HttpRequestOpts opts;
    opts.connect_timeout_sec = 6;
    opts.timeout_sec = 12;
    std::string url = std::string(kActivationUrl) + "?t=" + std::to_string(std::time(nullptr));
    HttpResponse resp = http::get(url, opts);
    if (resp.network_error || resp.status < 200 || resp.status >= 300)
    {
        st.network_error = true;
        st.error = resp.error.empty() ? ("HTTP " + std::to_string(resp.status)) : resp.error;
        return st;
    }

    std::int64_t now_sec = resp.server_date_sec > 0 ? resp.server_date_sec : static_cast<std::int64_t>(std::time(nullptr));

    std::istringstream iss(resp.body);
    std::string line;
    while (std::getline(iss, line))
    {
        line = trim(line);
        if (line.empty() || line[0] == '#' || line.rfind("//", 0) == 0) continue;
        std::string found = find_mac_in_line(line);
        if (found.empty() || found != st.mac) continue;

        std::size_t after_pos = line.find(found);
        std::string after = (after_pos != std::string::npos) ? trim(line.substr(after_pos + found.size())) : "";
        while (!after.empty() && (after[0] == '|' || after[0] == ',' || after[0] == ';' || after[0] == '-' || std::isspace(static_cast<unsigned char>(after[0]))))
            after.erase(after.begin());

        std::string first = after;
        std::size_t sep = after.find_first_of("|,; \t");
        if (sep != std::string::npos) first = trim(after.substr(0, sep));
        std::string first_up = to_upper(first);

        if (first_up == "REVOKED" || first_up == "BLOCKED" || first_up == "DISABLED" ||
            first_up == "BANNED" || first_up == "EXPIRED")
        {
            st.revoked = true;
            st.activated = false;
            return st;
        }
        std::string iso;
        std::int64_t end_sec = parse_date_iso_or_dmy(first, iso);
        if (end_sec > 0)
        {
            st.expires_at = iso;
            if (end_sec >= now_sec)
            {
                st.activated = true;
                st.days_left = std::max(1, static_cast<int>(std::ceil(static_cast<double>(end_sec - now_sec) / 86400.0)));
            }
            else
            {
                st.expired = true;
                st.days_left = 0;
            }
            return st;
        }
        st.activated = true;
        st.lifetime = true;
        st.expires_at = "Lifetime";
        return st;
    }

    return st;
}

IptvClient::IptvClient(const Account &acc, const std::string &stream_format, const std::string &ua)
    : acc_{acc}, fmt_{stream_format.empty() ? "m3u8" : stream_format}, ua_{ua}
{
    if (acc_.host.rfind("http://", 0) != 0 && acc_.host.rfind("https://", 0) != 0 && !acc_.host.empty())
        acc_.host = "http://" + acc_.host;
    acc_.mac = normalize_mac(acc_.mac);
}

std::string IptvClient::xtream_base() const
{
    std::string h = strip_trailing_slash(acc_.host);
    return h + "/";
}

std::string IptvClient::xtream_api() const
{
    return xtream_base() + "player_api.php?username=" + http::url_encode(acc_.username) +
           "&password=" + http::url_encode(acc_.password);
}

std::vector<std::string> IptvClient::stalker_candidates() const
{
    std::string orig = origin_of(acc_.host);
    std::string p = strip_trailing_slash(path_of(acc_.host));
    if (ends_with(to_lower(p), ".php")) return {orig + p};
    if (ends_with(to_lower(p), "/c")) p = p.substr(0, p.size() - 2);
    return {
        orig + p + "/c/server/load.php",
        orig + p + "/server/load.php",
        orig + p + "/stalker_portal/c/server/load.php",
        orig + p + "/portal.php",
    };
}

std::string IptvClient::stalker_url(const std::string &ep, const std::string &query) const
{
    std::string u = ep + "?" + query + "&mac=" + http::url_encode(acc_.mac);
    if (!stalker_token_.empty()) u += "&token=" + http::url_encode(stalker_token_);
    u += "&JsHttpRequest=1-xml";
    return u;
}

AuthResult IptvClient::authenticate()
{
    AuthResult r;
    if (acc_.type == "XTREAM")
    {
        HttpRequestOpts opts;
        opts.user_agent = ua_;
        opts.connect_timeout_sec = 5;
        opts.timeout_sec = 10;
        HttpResponse resp = http::get(xtream_api(), opts);
        if (resp.network_error || resp.status < 200 || resp.status >= 300)
        {
            r.msg = resp.error.empty() ? ("HTTP " + std::to_string(resp.status)) : resp.error;
            return r;
        }
        Json json;
        if (!Json::parse(resp.body, json, true) || !json.has("user_info"))
        {
            r.msg = "Invalid Xtream response";
            return r;
        }
        const Json *ui = json.find("user_info");
        std::string status = ui->get_str("status", "Unknown");
        std::int64_t exp = ui->get_int("exp_date", 0);
        r.exp_ts = exp;
        r.expiry = exp > 0 ? format_epoch_date(exp) : "Unlimited";
        r.ok = (to_lower(status) == "active" || ui->get_str("auth") == "1");
        r.msg = r.ok ? ("Active (" + r.expiry + ")") : status;
        return r;
    }
    if (acc_.type == "STALKER")
    {
        std::string last_err;
        for (const auto &ep : stalker_candidates())
        {
            std::string url = stalker_url(ep, "type=stb&action=handshake&token=");
            HttpResponse resp = http::stalker_get(url, acc_.mac, "", acc_.host, ua_, 6);
            if (resp.network_error)
            {
                last_err = resp.error;
                r.msg = last_err + " (portal offline)";
                return r; // Fast-fail dead host
            }
            Json json;
            if (resp.status >= 200 && resp.status < 300 && Json::parse(resp.body, json, true))
            {
                if (const Json *js = json.find("js"); js && js->is_object())
                {
                    std::string tok = js->get_str("token");
                    if (!tok.empty())
                    {
                        stalker_ep_ = ep;
                        stalker_token_ = tok;
                        r.ok = true;
                        r.token = tok;
                        r.endpoint = ep;
                        r.expiry = "MAC Portal";
                        r.msg = "Connected";
                        // Best-effort profile expiry check
                        std::string prof_url = stalker_url(ep, "type=stb&action=get_profile&hd=1&stb_type=MAG250&client_type=STB");
                        HttpResponse pr = http::stalker_get(prof_url, acc_.mac, tok, acc_.host, ua_, 5);
                        Json pj;
                        if (pr.status >= 200 && pr.status < 300 && Json::parse(pr.body, pj, true))
                        {
                            if (const Json *pjs = pj.find("js"))
                            {
                                std::string exp_s = pjs->get_str("expire_billing_date");
                                if (exp_s.empty()) exp_s = pjs->get_str("end_date");
                                if (!exp_s.empty())
                                {
                                    r.expiry = exp_s;
                                    r.msg = "Connected (" + exp_s + ")";
                                }
                            }
                        }
                        return r;
                    }
                }
            }
            last_err = resp.status > 0 ? ("HTTP " + std::to_string(resp.status)) : "Invalid response";
        }
        r.msg = last_err.empty() ? "Stalker handshake failed" : last_err;
        return r;
    }
    // M3U
    HttpRequestOpts opts;
    opts.user_agent = ua_;
    opts.connect_timeout_sec = 5;
    opts.timeout_sec = 10;
    opts.max_bytes = 256 * 1024;
    HttpResponse resp = http::get(acc_.host, opts);
    r.ok = (resp.status >= 200 && resp.status < 300 && resp.body.find("#EXTINF") != std::string::npos);
    r.expiry = "M3U Playlist";
    r.msg = r.ok ? "Playlist OK" : (resp.error.empty() ? "Invalid M3U playlist" : resp.error);
    return r;
}

std::vector<Category> IptvClient::get_categories(const std::string &kind)
{
    std::vector<Category> out;
    out.push_back({"all", "All Categories"});

    if (acc_.type == "XTREAM")
    {
        std::string action = (kind == "LIVE") ? "get_live_categories"
                           : (kind == "MOVIE") ? "get_vod_categories"
                           : "get_series_categories";
        HttpRequestOpts opts;
        opts.user_agent = ua_;
        opts.connect_timeout_sec = 5;
        opts.timeout_sec = 15;
        HttpResponse resp = http::get(xtream_api() + "&action=" + action, opts);
        Json json;
        if (resp.status >= 200 && resp.status < 300 && Json::parse(resp.body, json, true) && json.is_array())
        {
            for (const auto &c : json.as_array())
            {
                Category cat;
                cat.id = c.get_str("category_id");
                cat.name = c.get_str("category_name", "Unknown");
                if (!cat.id.empty()) out.push_back(std::move(cat));
            }
        }
        return out;
    }
    if (acc_.type == "STALKER")
    {
        if (stalker_ep_.empty() || stalker_token_.empty()) authenticate();
        if (stalker_ep_.empty()) return out;
        std::string q = (kind == "LIVE") ? "type=itv&action=get_genres"
                      : (kind == "MOVIE") ? "type=vod&action=get_categories"
                      : "type=series&action=get_categories";
        HttpResponse resp = http::stalker_get(stalker_url(stalker_ep_, q), acc_.mac, stalker_token_, acc_.host, ua_, 12);
        Json json;
        if (resp.status >= 200 && resp.status < 300 && Json::parse(resp.body, json, true))
        {
            const Json *js = json.find("js");
            if (js && js->is_array())
            {
                for (const auto &c : js->as_array())
                {
                    Category cat;
                    cat.id = c.get_str("id");
                    cat.name = c.get_str("title", "Unknown");
                    if (!cat.id.empty()) out.push_back(std::move(cat));
                }
            }
        }
        return out;
    }
    return out;
}

std::vector<MediaItem> IptvClient::get_items(const std::string &kind, const std::string &cat_id, int page, int *total_out)
{
    std::vector<MediaItem> out;
    if (total_out) *total_out = 0;

    if (acc_.type == "XTREAM")
    {
        std::string action = (kind == "LIVE") ? "get_live_streams"
                           : (kind == "MOVIE") ? "get_vod_streams"
                           : "get_series";
        std::string url = xtream_api() + "&action=" + action;
        if (!cat_id.empty() && cat_id != "all" && cat_id != "*")
            url += "&category_id=" + http::url_encode(cat_id);
        HttpRequestOpts opts;
        opts.user_agent = ua_;
        opts.connect_timeout_sec = 6;
        opts.timeout_sec = 30;
        opts.max_bytes = 32 * 1024 * 1024;
        HttpResponse resp = http::get(url, opts);
        Json json;
        if (resp.status >= 200 && resp.status < 300 && Json::parse(resp.body, json, true) && json.is_array())
        {
            const auto &arr = json.as_array();
            if (total_out) *total_out = static_cast<int>(arr.size());
            for (const auto &o : arr)
            {
                MediaItem m;
                m.kind = kind;
                if (kind == "LIVE")
                {
                    m.id = o.get_str("stream_id");
                    m.name = o.get_str("name", "Unknown");
                    m.poster = o.get_str("stream_icon");
                    m.url = xtream_base() + "live/" + http::url_encode(acc_.username) + "/" +
                            http::url_encode(acc_.password) + "/" + m.id + "." + fmt_;
                }
                else if (kind == "MOVIE")
                {
                    m.id = o.get_str("stream_id");
                    m.name = o.get_str("name", "Unknown");
                    m.poster = o.get_str("stream_icon");
                    m.rating = o.get_str("rating");
                    m.tmdb_id = o.get_str("tmdb");
                    m.ext = o.get_str("container_extension", "mp4");
                    m.url = xtream_base() + "movie/" + http::url_encode(acc_.username) + "/" +
                            http::url_encode(acc_.password) + "/" + m.id + "." + m.ext;
                }
                else
                {
                    m.id = o.get_str("series_id");
                    m.name = o.get_str("name", "Unknown");
                    m.poster = o.get_str("cover");
                    m.plot = o.get_str("plot");
                    m.genre = o.get_str("genre");
                    m.rating = o.get_str("rating");
                    m.year = o.get_str("releaseDate");
                    m.tmdb_id = o.get_str("tmdb");
                }
                if (!m.id.empty()) out.push_back(std::move(m));
            }
        }
        return out;
    }

    if (acc_.type == "STALKER")
    {
        if (stalker_ep_.empty() || stalker_token_.empty()) authenticate();
        if (stalker_ep_.empty()) return out;
        std::string cat = (cat_id.empty() || cat_id == "all") ? "*" : cat_id;
        std::string type = (kind == "LIVE") ? "itv" : (kind == "MOVIE") ? "vod" : "series";
        std::string param = (kind == "LIVE") ? "genre" : "category";
        std::string q = "type=" + type + "&action=get_ordered_list&" + param + "=" +
                        http::url_encode(cat) + "&p=" + std::to_string(std::max(1, page));
        HttpResponse resp = http::stalker_get(stalker_url(stalker_ep_, q), acc_.mac, stalker_token_, acc_.host, ua_, 12);
        Json json;
        if (resp.status >= 200 && resp.status < 300 && Json::parse(resp.body, json, true))
        {
            const Json *js = json.find("js");
            if (js && js->is_object())
            {
                if (total_out) *total_out = static_cast<int>(js->get_int("total_items", 0));
                const Json *data = js->find("data");
                if (data && data->is_array())
                {
                    for (const auto &o : data->as_array())
                    {
                        MediaItem m;
                        m.kind = kind;
                        m.id = o.get_str("id");
                        m.name = o.get_str("name", "Unknown");
                        std::string pic = o.get_str("screenshot_uri");
                        if (pic.empty()) pic = o.get_str("logo");
                        if (pic.empty()) pic = o.get_str("cover");
                        m.poster = resolve_img(pic, acc_.host);
                        m.plot = o.get_str("description");
                        m.genre = o.get_str("genres_str");
                        m.rating = o.get_str("rating_imdb");
                        m.year = o.get_str("year");
                        m.cmd = o.get_str("cmd");
                        if (!m.id.empty()) out.push_back(std::move(m));
                    }
                }
            }
        }
        return out;
    }

    // M3U
    if (kind != "LIVE") return out;
    HttpRequestOpts opts;
    opts.user_agent = ua_;
    opts.timeout_sec = 20;
    opts.max_bytes = 24 * 1024 * 1024;
    HttpResponse resp = http::get(acc_.host, opts);
    if (resp.status >= 200 && resp.status < 300)
    {
        std::istringstream iss(resp.body);
        std::string line, pending_name, pending_logo;
        int seq = 0;
        while (std::getline(iss, line))
        {
            line = trim(line);
            if (line.rfind("#EXTINF:", 0) == 0)
            {
                std::size_t comma = line.rfind(',');
                pending_name = (comma != std::string::npos) ? trim(line.substr(comma + 1)) : "Channel";
                std::size_t lp = line.find("tvg-logo=\"");
                pending_logo.clear();
                if (lp != std::string::npos)
                {
                    std::size_t le = line.find('"', lp + 10);
                    if (le != std::string::npos) pending_logo = line.substr(lp + 10, le - lp - 10);
                }
            }
            else if (!line.empty() && line[0] != '#' && !pending_name.empty())
            {
                MediaItem m;
                m.kind = "LIVE";
                m.id = std::to_string(++seq);
                m.name = pending_name;
                m.poster = pending_logo;
                m.url = line;
                out.push_back(std::move(m));
                pending_name.clear();
                pending_logo.clear();
            }
        }
        if (total_out) *total_out = static_cast<int>(out.size());
    }
    return out;
}

std::vector<Season> IptvClient::get_series_seasons(const std::string &series_id)
{
    std::vector<Season> out;
    if (acc_.type == "XTREAM")
    {
        HttpRequestOpts opts;
        opts.user_agent = ua_;
        opts.timeout_sec = 18;
        HttpResponse resp = http::get(xtream_api() + "&action=get_series_info&series_id=" + http::url_encode(series_id), opts);
        Json json;
        if (resp.status >= 200 && resp.status < 300 && Json::parse(resp.body, json, true))
        {
            if (const Json *eps_obj = json.find("episodes"); eps_obj && eps_obj->is_object())
            {
                for (const auto &kv : eps_obj->as_object())
                {
                    Season s;
                    s.name = "Season " + kv.first;
                    if (kv.second.is_array())
                    {
                        for (const auto &ep : kv.second.as_array())
                        {
                            MediaItem m;
                            m.kind = "EPISODE";
                            m.id = ep.get_str("id");
                            m.name = ep.get_str("title", "Episode " + ep.get_str("episode_num"));
                            m.ext = ep.get_str("container_extension", "mp4");
                            m.url = xtream_base() + "series/" + http::url_encode(acc_.username) + "/" +
                                    http::url_encode(acc_.password) + "/" + m.id + "." + m.ext;
                            s.episodes.push_back(std::move(m));
                        }
                    }
                    if (!s.episodes.empty()) out.push_back(std::move(s));
                }
            }
        }
        return out;
    }

    if (acc_.type == "STALKER")
    {
        if (stalker_ep_.empty() || stalker_token_.empty()) authenticate();
        if (stalker_ep_.empty()) return out;
        std::string q = "type=series&action=get_ordered_list&movie_id=" + http::url_encode(series_id);
        HttpResponse resp = http::stalker_get(stalker_url(stalker_ep_, q), acc_.mac, stalker_token_, acc_.host, ua_, 12);
        Json json;
        if (resp.status >= 200 && resp.status < 300 && Json::parse(resp.body, json, true))
        {
            const Json *js = json.find("js");
            const Json *data = js ? js->find("data") : nullptr;
            if (data && data->is_array())
            {
                int idx = 0;
                for (const auto &so : data->as_array())
                {
                    ++idx;
                    Season s;
                    s.name = so.get_str("name", "Season " + std::to_string(idx));
                    std::string s_cmd = so.get_str("cmd");
                    if (const Json *s_arr = so.find("series"); s_arr && s_arr->is_array())
                    {
                        for (const auto &en : s_arr->as_array())
                        {
                            MediaItem m;
                            m.kind = "EPISODE";
                            m.id = so.get_str("id") + ":" + en.as_string();
                            m.name = "Episode " + en.as_string();
                            m.cmd = "stalker://series_ep/" + s_cmd + "/" + en.as_string();
                            s.episodes.push_back(std::move(m));
                        }
                    }
                    if (!s.episodes.empty()) out.push_back(std::move(s));
                }
            }
        }
    }
    return out;
}

std::string IptvClient::resolve_stream_url(const MediaItem &item, const std::string &override_fmt)
{
    std::string url = item.url;
    if (url.empty() && !item.cmd.empty() && acc_.type == "STALKER")
    {
        if (stalker_ep_.empty() || stalker_token_.empty()) authenticate();
        if (stalker_ep_.empty()) return "";
        std::string cmd = item.cmd;
        std::string type = (item.kind == "LIVE") ? "itv" : "vod";
        std::string ep_num;
        if (cmd.rfind("stalker://series_ep/", 0) == 0)
        {
            std::string rest = cmd.substr(20);
            std::size_t ls = rest.rfind('/');
            if (ls != std::string::npos)
            {
                cmd = rest.substr(0, ls);
                ep_num = rest.substr(ls + 1);
            }
        }
        std::string q = "type=" + type + "&action=create_link&cmd=" + http::url_encode(cmd);
        if (!ep_num.empty()) q += "&series=" + http::url_encode(ep_num);
        HttpResponse resp = http::stalker_get(stalker_url(stalker_ep_, q), acc_.mac, stalker_token_, acc_.host, ua_, 8);
        Json json;
        if (resp.status >= 200 && resp.status < 300 && Json::parse(resp.body, json, true))
        {
            if (const Json *js = json.find("js"))
            {
                std::string raw = js->get_str("cmd");
                std::size_t sp = raw.rfind(' ');
                url = (sp != std::string::npos && raw.find("http", sp) != std::string::npos)
                    ? raw.substr(sp + 1)
                    : raw;
                url = trim(url);
            }
        }
    }
    if (!url.empty() && !override_fmt.empty())
    {
        url = rewrite_fmt(url, override_fmt);
    }
    return url;
}

std::string normalize_title_key(const std::string &raw)
{
    std::string s = trim(raw);

    // Strip leading bracketed tags e.g. [4K], [AR], [MULTI]
    for (;;)
    {
        s = trim(s);
        if (!s.empty() && s[0] == '[')
        {
            std::size_t close = s.find(']');
            if (close != std::string::npos)
            {
                s = s.substr(close + 1);
                continue;
            }
        }
        break;
    }

    // Strip short IPTV country/quality prefixes before " - " or " | " (prefix len <= 10)
    for (int iter = 0; iter < 3; ++iter)
    {
        s = trim(s);
        std::size_t sep_dash = s.find(" - ");
        std::size_t sep_pipe = s.find(" | ");
        std::size_t sep = std::string::npos;
        if (sep_dash != std::string::npos && sep_dash <= 10) sep = sep_dash;
        if (sep_pipe != std::string::npos && sep_pipe <= 10 && (sep == std::string::npos || sep_pipe < sep))
            sep = sep_pipe;
        if (sep != std::string::npos)
            s = s.substr(sep + 3);
        else
            break;
    }

    // Strip trailing year tags like "(2025)" or " 2025"
    s = trim(s);
    if (s.size() >= 6 && s.back() == ')' && s[s.size() - 6] == '(')
    {
        bool all_d = true;
        for (std::size_t i = s.size() - 5; i < s.size() - 1; ++i)
            if (!std::isdigit(static_cast<unsigned char>(s[i]))) { all_d = false; break; }
        if (all_d && (s[s.size() - 5] == '1' || s[s.size() - 5] == '2'))
            s = trim(s.substr(0, s.size() - 6));
    }
    if (s.size() >= 5 && s[s.size() - 5] == ' ')
    {
        bool all_d = true;
        for (std::size_t i = s.size() - 4; i < s.size(); ++i)
            if (!std::isdigit(static_cast<unsigned char>(s[i]))) { all_d = false; break; }
        if (all_d && (s[s.size() - 4] == '1' || s[s.size() - 4] == '2'))
            s = trim(s.substr(0, s.size() - 5));
    }

    // Keep ASCII alphanumeric (lowercased) + UTF-8 bytes >= 0x80; collapse whitespace
    std::string out;
    out.reserve(s.size());
    bool prev_space = true;
    for (unsigned char c : s)
    {
        if (c >= 0x80u)
        {
            out.push_back(static_cast<char>(c));
            prev_space = false;
        }
        else if (std::isalnum(c))
        {
            out.push_back(static_cast<char>(std::tolower(c)));
            prev_space = false;
        }
        else if (!prev_space)
        {
            out.push_back(' ');
            prev_space = true;
        }
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

std::vector<MediaItem> fetch_tmdb_trending(const std::string &api_key)
{
    std::vector<MediaItem> out;
    if (api_key.empty()) return out;
    std::unordered_set<std::string> seen;
    for (int page = 1; page <= 2; ++page)
    {
        HttpRequestOpts opts;
        opts.timeout_sec = 10;
        std::string url = "https://api.themoviedb.org/3/trending/all/week?api_key=" +
                          http::url_encode(api_key) + "&page=" + std::to_string(page);
        HttpResponse resp = http::get(url, opts);
        Json json;
        if (resp.status >= 200 && resp.status < 300 && Json::parse(resp.body, json, true))
        {
            if (const Json *res = json.find("results"); res && res->is_array())
            {
                for (const auto &o : res->as_array())
                {
                    std::string mtype = o.get_str("media_type");
                    if (mtype != "movie" && mtype != "tv") continue;
                    std::string kind = (mtype == "movie") ? "MOVIE" : "SERIES";
                    std::string id = o.get_str("id");
                    if (id.empty()) continue;
                    std::string dedup = kind + ":" + id;
                    if (!seen.insert(dedup).second) continue;

                    MediaItem m;
                    m.kind = kind;
                    m.id = id;
                    m.tmdb_id = id;
                    m.name = o.get_str("title");
                    if (m.name.empty()) m.name = o.get_str("name");
                    m.plot = o.get_str("overview");
                    std::string pp = o.get_str("poster_path");
                    if (!pp.empty()) m.poster = "https://image.tmdb.org/t/p/w500" + pp;
                    char rbuf[16];
                    std::snprintf(rbuf, sizeof(rbuf), "%.1f", o.get_num("vote_average", 0.0));
                    m.rating = rbuf;
                    std::string date = o.get_str("release_date");
                    if (date.empty()) date = o.get_str("first_air_date");
                    if (date.size() >= 4) m.year = date.substr(0, 4);
                    out.push_back(std::move(m));
                }
            }
        }
    }
    return out;
}

std::vector<MediaItem> match_trending_with_account(
    const std::vector<MediaItem> &tmdb_items,
    const std::vector<MediaItem> &vod_catalog,
    const std::vector<MediaItem> &series_catalog)
{
    struct Index
    {
        std::unordered_map<std::string, const MediaItem *> by_tmdb;
        std::unordered_map<std::string, const MediaItem *> by_norm;
        std::vector<std::pair<std::string, const MediaItem *>> norm_list;
    };

    auto build_index = [](const std::vector<MediaItem> &cat) {
        Index idx;
        idx.norm_list.reserve(cat.size());
        for (const auto &it : cat)
        {
            if (!it.tmdb_id.empty() && it.tmdb_id != "0")
                idx.by_tmdb.emplace(it.tmdb_id, &it);
            std::string nk = normalize_title_key(it.name);
            if (!nk.empty())
            {
                idx.by_norm.emplace(nk, &it);
                idx.norm_list.emplace_back(std::move(nk), &it);
            }
        }
        return idx;
    };

    Index vod_idx = build_index(vod_catalog);
    Index ser_idx = build_index(series_catalog);

    std::vector<MediaItem> matched;
    std::unordered_set<std::string> used_ids;
    for (const auto &t : tmdb_items)
    {
        const Index &idx = (t.kind == "MOVIE") ? vod_idx : ser_idx;
        const MediaItem *hit = nullptr;

        // 1. Exact TMDB ID match
        if (!t.tmdb_id.empty())
        {
            auto it = idx.by_tmdb.find(t.tmdb_id);
            if (it != idx.by_tmdb.end()) hit = it->second;
        }
        // 2. Exact normalized title match
        std::string norm_t = normalize_title_key(t.name);
        if (!hit && !norm_t.empty())
        {
            auto it = idx.by_norm.find(norm_t);
            if (it != idx.by_norm.end()) hit = it->second;
        }
        // 3. Prefix match (shorter len >= 6)
        if (!hit && norm_t.size() >= 6)
        {
            for (const auto &kv : idx.norm_list)
            {
                const std::string &cn = kv.first;
                if (cn.size() < 6) continue;
                if (cn.size() > norm_t.size() && cn.compare(0, norm_t.size(), norm_t) == 0 && cn[norm_t.size()] == ' ')
                {
                    hit = kv.second;
                    break;
                }
                if (norm_t.size() > cn.size() && norm_t.compare(0, cn.size(), cn) == 0 && norm_t[cn.size()] == ' ')
                {
                    hit = kv.second;
                    break;
                }
            }
        }

        if (!hit) continue;
        std::string key = hit->kind + ":" + hit->id;
        if (!used_ids.insert(key).second) continue;

        // Preserve real playable account item; enrich visual metadata from TMDB
        MediaItem m = *hit;
        if (!t.poster.empty()) m.poster = t.poster;
        if (m.plot.empty() && !t.plot.empty()) m.plot = t.plot;
        if ((m.rating.empty() || m.rating == "0" || m.rating == "0.0") && !t.rating.empty()) m.rating = t.rating;
        if (m.year.empty() && !t.year.empty()) m.year = t.year;
        if (m.tmdb_id.empty() && !t.tmdb_id.empty()) m.tmdb_id = t.tmdb_id;
        matched.push_back(std::move(m));
    }
    return matched;
}

std::string clean_title_for_search(const std::string &raw)
{
    std::string s = trim(raw);
    for (;;)
    {
        s = trim(s);
        if (!s.empty() && s[0] == '[')
        {
            std::size_t close = s.find(']');
            if (close != std::string::npos)
            {
                s = s.substr(close + 1);
                continue;
            }
        }
        break;
    }
    for (int iter = 0; iter < 3; ++iter)
    {
        s = trim(s);
        std::size_t sep_dash = s.find(" - ");
        std::size_t sep_pipe = s.find(" | ");
        std::size_t sep = std::string::npos;
        if (sep_dash != std::string::npos && sep_dash <= 10) sep = sep_dash;
        if (sep_pipe != std::string::npos && sep_pipe <= 10 && (sep == std::string::npos || sep_pipe < sep))
            sep = sep_pipe;
        if (sep != std::string::npos) s = s.substr(sep + 3);
        else break;
    }
    s = trim(s);
    if (s.size() >= 6 && s.back() == ')' && s[s.size() - 6] == '(')
    {
        bool all_d = true;
        for (std::size_t i = s.size() - 5; i < s.size() - 1; ++i)
            if (!std::isdigit(static_cast<unsigned char>(s[i]))) { all_d = false; break; }
        if (all_d && (s[s.size() - 5] == '1' || s[s.size() - 5] == '2'))
            s = trim(s.substr(0, s.size() - 6));
    }
    if (s.size() >= 5 && s[s.size() - 5] == ' ')
    {
        bool all_d = true;
        for (std::size_t i = s.size() - 4; i < s.size(); ++i)
            if (!std::isdigit(static_cast<unsigned char>(s[i]))) { all_d = false; break; }
        if (all_d && (s[s.size() - 4] == '1' || s[s.size() - 4] == '2'))
            s = trim(s.substr(0, s.size() - 5));
    }
    return trim(s);
}

ItemMetadata fetch_tmdb_item_metadata(const std::string &api_key, const MediaItem &item)
{
    ItemMetadata meta;
    if (api_key.empty()) return meta;

    bool is_tv = (item.kind == "SERIES" || item.kind == "EPISODE");
    std::string media_type = is_tv ? "tv" : "movie";
    std::string tid = item.tmdb_id;
    if (tid == "0") tid.clear();

    HttpRequestOpts opts;
    opts.timeout_sec = 10;

    if (tid.empty())
    {
        std::string query = clean_title_for_search(item.name);
        if (query.empty()) query = item.name;
        if (query.empty()) return meta;
        std::string surl = "https://api.themoviedb.org/3/search/" + media_type +
                           "?api_key=" + http::url_encode(api_key) +
                           "&query=" + http::url_encode(query);
        if (item.year.size() >= 4)
        {
            std::string yr = item.year.substr(0, 4);
            surl += is_tv ? ("&first_air_date_year=" + yr) : ("&year=" + yr);
        }
        HttpResponse sresp = http::get(surl, opts);
        Json sj;
        if (sresp.status >= 200 && sresp.status < 300 && Json::parse(sresp.body, sj, true))
        {
            if (const Json *res = sj.find("results"); res && res->is_array() && !res->as_array().empty())
            {
                tid = res->as_array()[0].get_str("id");
            }
        }
        if (tid.empty() && item.year.size() >= 4)
        {
            // Fallback search without year constraint
            std::string surl2 = "https://api.themoviedb.org/3/search/" + media_type +
                                "?api_key=" + http::url_encode(api_key) +
                                "&query=" + http::url_encode(query);
            HttpResponse sresp2 = http::get(surl2, opts);
            Json sj2;
            if (sresp2.status >= 200 && sresp2.status < 300 && Json::parse(sresp2.body, sj2, true))
            {
                if (const Json *res = sj2.find("results"); res && res->is_array() && !res->as_array().empty())
                    tid = res->as_array()[0].get_str("id");
            }
        }
    }
    if (tid.empty()) return meta;

    std::string durl = "https://api.themoviedb.org/3/" + media_type + "/" + http::url_encode(tid) +
                       "?api_key=" + http::url_encode(api_key) + "&append_to_response=credits";
    HttpResponse resp = http::get(durl, opts);
    Json json;
    if (resp.status < 200 || resp.status >= 300 || !Json::parse(resp.body, json, true))
        return meta;

    meta.loaded = true;
    meta.tmdb_id = tid;
    meta.plot = json.get_str("overview");
    std::string bp = json.get_str("backdrop_path");
    if (!bp.empty()) meta.backdrop = "https://image.tmdb.org/t/p/w1280" + bp;
    std::string pp = json.get_str("poster_path");
    if (!pp.empty()) meta.poster = "https://image.tmdb.org/t/p/w500" + pp;

    double vote = json.get_num("vote_average", 0.0);
    if (vote > 0.0)
    {
        char rbuf[16];
        std::snprintf(rbuf, sizeof(rbuf), "%.1f", vote);
        meta.rating = rbuf;
    }

    std::string date = json.get_str("release_date");
    if (date.empty()) date = json.get_str("first_air_date");
    if (date.size() >= 4) meta.year = date.substr(0, 4);

    if (const Json *genres = json.find("genres"); genres && genres->is_array())
    {
        std::string gstr;
        int gc = 0;
        for (const auto &g : genres->as_array())
        {
            std::string gn = g.get_str("name");
            if (gn.empty()) continue;
            if (!gstr.empty()) gstr += ", ";
            gstr += gn;
            if (++gc >= 3) break;
        }
        meta.genre = gstr;
    }

    std::int64_t rt = json.get_int("runtime", 0);
    if (rt > 0) meta.runtime = std::to_string(rt) + " min";
    else if (const Json *ert = json.find("episode_run_time"); ert && ert->is_array() && !ert->as_array().empty())
    {
        std::int64_t er = ert->as_array()[0].as_int(0);
        if (er > 0) meta.runtime = std::to_string(er) + " min/ep";
    }
    else if (is_tv)
    {
        std::int64_t ns = json.get_int("number_of_seasons", 0);
        if (ns > 0) meta.runtime = std::to_string(ns) + (ns == 1 ? " Season" : " Seasons");
    }

    std::unordered_set<std::string> seen;
    auto push_person = [&](const Json &obj, const std::string &role, std::size_t max_total) {
        if (meta.cast.size() >= max_total) return;
        std::string pid = obj.get_str("id");
        std::string pname = obj.get_str("name");
        if (pid.empty() || pname.empty()) return;
        if (!seen.insert(pid).second) return;
        CastMember cm;
        cm.id = pid;
        cm.name = pname;
        cm.role = role;
        std::string prof = obj.get_str("profile_path");
        if (!prof.empty()) cm.photo_url = "https://image.tmdb.org/t/p/w185" + prof;
        meta.cast.push_back(std::move(cm));
    };

    // Directors / Creators first (up to 2)
    if (const Json *credits = json.find("credits"); credits && credits->is_object())
    {
        if (const Json *crew = credits->find("crew"); crew && crew->is_array())
        {
            int dc = 0;
            for (const auto &c : crew->as_array())
            {
                if (c.get_str("job") == "Director")
                {
                    push_person(c, "Director", 10);
                    if (++dc >= 2) break;
                }
            }
        }
        if (meta.cast.empty())
        {
            if (const Json *cb = json.find("created_by"); cb && cb->is_array())
            {
                int dc = 0;
                for (const auto &c : cb->as_array())
                {
                    push_person(c, "Director", 10);
                    if (++dc >= 2) break;
                }
            }
        }
        if (const Json *cast = credits->find("cast"); cast && cast->is_array())
        {
            for (const auto &c : cast->as_array())
            {
                std::string ch = c.get_str("character");
                if (ch.empty()) ch = "Cast";
                push_person(c, ch, 10);
                if (meta.cast.size() >= 10) break;
            }
        }
    }
    return meta;
}

PersonInfo fetch_tmdb_person(
    const std::string &api_key,
    const std::string &person_id,
    const std::vector<MediaItem> &vod_catalog,
    const std::vector<MediaItem> &series_catalog)
{
    PersonInfo info;
    if (api_key.empty() || person_id.empty()) return info;
    HttpRequestOpts opts;
    opts.timeout_sec = 10;
    std::string url = "https://api.themoviedb.org/3/person/" + http::url_encode(person_id) +
                      "?api_key=" + http::url_encode(api_key) +
                      "&append_to_response=combined_credits";
    HttpResponse resp = http::get(url, opts);
    Json json;
    if (resp.status < 200 || resp.status >= 300 || !Json::parse(resp.body, json, true))
        return info;

    info.loaded = true;
    info.id = person_id;
    info.name = json.get_str("name");
    info.department = json.get_str("known_for_department");
    info.birthday = json.get_str("birthday");
    info.place_of_birth = json.get_str("place_of_birth");
    info.biography = json.get_str("biography");
    std::string pp = json.get_str("profile_path");
    if (!pp.empty()) info.photo_url = "https://image.tmdb.org/t/p/w500" + pp;

    struct Cand
    {
        double pop{0.0};
        MediaItem item;
    };
    std::vector<Cand> cands;
    std::unordered_set<std::string> seen;

    auto collect = [&](const Json &arr, bool director_only) {
        if (!arr.is_array()) return;
        for (const auto &o : arr.as_array())
        {
            if (director_only && o.get_str("job") != "Director") continue;
            std::string mtype = o.get_str("media_type");
            if (mtype != "movie" && mtype != "tv") continue;
            std::string id = o.get_str("id");
            if (id.empty()) continue;
            std::string key = mtype + ":" + id;
            if (!seen.insert(key).second) continue;

            Cand c;
            c.pop = o.get_num("popularity", 0.0);
            c.item.kind = (mtype == "movie") ? "MOVIE" : "SERIES";
            c.item.tmdb_id = id;
            c.item.name = o.get_str("title");
            if (c.item.name.empty()) c.item.name = o.get_str("name");
            c.item.plot = o.get_str("overview");
            std::string ppath = o.get_str("poster_path");
            if (!ppath.empty()) c.item.poster = "https://image.tmdb.org/t/p/w500" + ppath;
            double v = o.get_num("vote_average", 0.0);
            if (v > 0.0)
            {
                char rbuf[16];
                std::snprintf(rbuf, sizeof(rbuf), "%.1f", v);
                c.item.rating = rbuf;
            }
            std::string date = o.get_str("release_date");
            if (date.empty()) date = o.get_str("first_air_date");
            if (date.size() >= 4) c.item.year = date.substr(0, 4);
            cands.push_back(std::move(c));
        }
    };

    if (const Json *cc = json.find("combined_credits"); cc && cc->is_object())
    {
        if (const Json *cast = cc->find("cast")) collect(*cast, false);
        if (const Json *crew = cc->find("crew")) collect(*crew, true);
    }

    std::sort(cands.begin(), cands.end(), [](const Cand &a, const Cand &b) {
        return a.pop > b.pop;
    });
    if (cands.size() > 10) cands.resize(10);

    // Cross-match with account catalog so in-account titles are directly playable
    std::unordered_map<std::string, const MediaItem *> vod_by_tmdb, vod_by_norm;
    std::unordered_map<std::string, const MediaItem *> ser_by_tmdb, ser_by_norm;
    auto index_cat = [](const std::vector<MediaItem> &cat,
                        std::unordered_map<std::string, const MediaItem *> &by_tmdb,
                        std::unordered_map<std::string, const MediaItem *> &by_norm) {
        for (const auto &it : cat)
        {
            if (!it.tmdb_id.empty() && it.tmdb_id != "0") by_tmdb.emplace(it.tmdb_id, &it);
            std::string nk = normalize_title_key(it.name);
            if (!nk.empty()) by_norm.emplace(nk, &it);
        }
    };
    index_cat(vod_catalog, vod_by_tmdb, vod_by_norm);
    index_cat(series_catalog, ser_by_tmdb, ser_by_norm);

    info.known_for.reserve(cands.size());
    for (auto &c : cands)
    {
        const auto &by_t = (c.item.kind == "MOVIE") ? vod_by_tmdb : ser_by_tmdb;
        const auto &by_n = (c.item.kind == "MOVIE") ? vod_by_norm : ser_by_norm;
        const MediaItem *hit = nullptr;
        auto it_t = by_t.find(c.item.tmdb_id);
        if (it_t != by_t.end()) hit = it_t->second;
        if (!hit)
        {
            std::string nk = normalize_title_key(c.item.name);
            if (!nk.empty())
            {
                auto it_n = by_n.find(nk);
                if (it_n != by_n.end()) hit = it_n->second;
            }
        }
        if (hit)
        {
            MediaItem m = *hit;
            if (!c.item.poster.empty()) m.poster = c.item.poster;
            if (m.plot.empty() && !c.item.plot.empty()) m.plot = c.item.plot;
            if ((m.rating.empty() || m.rating == "0" || m.rating == "0.0") && !c.item.rating.empty())
                m.rating = c.item.rating;
            if (m.year.empty() && !c.item.year.empty()) m.year = c.item.year;
            if (m.tmdb_id.empty()) m.tmdb_id = c.item.tmdb_id;
            info.known_for.push_back(std::move(m));
        }
        else
        {
            // Keep id empty to indicate TMDB-only (not found in account)
            c.item.id.clear();
            info.known_for.push_back(std::move(c.item));
        }
    }
    return info;
}

std::vector<SubdlItem> search_subdl(const std::string &api_key, const std::string &title,
                                    const std::string &lang, const std::string &tmdb_id)
{
    std::vector<SubdlItem> out;
    if (api_key.empty()) return out;

    auto run_query = [&](const std::string &url) {
        HttpRequestOpts opts;
        opts.timeout_sec = 10;
        HttpResponse resp = http::get(url, opts);
        Json json;
        if (resp.status >= 200 && resp.status < 300 && Json::parse(resp.body, json, true))
        {
            if (const Json *subs = json.find("subtitles"); subs && subs->is_array())
            {
                for (const auto &s : subs->as_array())
                {
                    SubdlItem it;
                    it.name = s.get_str("release_name", s.get_str("name", "Subtitle"));
                    it.lang = s.get_str("language", lang);
                    std::string u = s.get_str("url");
                    if (!u.empty())
                    {
                        if (u.rfind("http", 0) != 0) u = "https://dl.subdl.com" + u;
                        it.url = u;
                        out.push_back(std::move(it));
                    }
                }
            }
        }
    };

    std::string lg = http::url_encode(to_upper(lang));
    if (!tmdb_id.empty() && tmdb_id != "0")
    {
        run_query("https://api.subdl.com/api/v1/subtitles?api_key=" + http::url_encode(api_key) +
                  "&tmdb_id=" + http::url_encode(tmdb_id) + "&languages=" + lg);
    }
    if (out.empty() && !title.empty())
    {
        std::string q = clean_title_for_search(title);
        if (q.empty()) q = title;
        run_query("https://api.subdl.com/api/v1/subtitles?api_key=" + http::url_encode(api_key) +
                  "&film_name=" + http::url_encode(q) + "&languages=" + lg);
    }
    return out;
}

std::vector<SubtitleCue> download_and_parse_sub(const std::string &url, const std::string &lang)
{
    std::vector<SubtitleCue> cues;
    if (url.empty()) return cues;
    HttpRequestOpts opts;
    opts.timeout_sec = 15;
    opts.max_bytes = 8 * 1024 * 1024;
    HttpResponse resp = http::get(url, opts);
    if (resp.status < 200 || resp.status >= 300 || resp.body.empty()) return cues;

    std::string text = resp.body;
    // Extract .srt from ZIP archive using minizip if PK header detected
    if (text.size() > 22 && text[0] == 'P' && text[1] == 'K')
    {
        std::string tmp_zip = ps5::Platform::storage_dir() + "/sub_tmp.zip";
        if (ps5::Platform::write_file(tmp_zip, text))
        {
            unzFile zf = unzOpen(tmp_zip.c_str());
            if (zf)
            {
                std::string best;
                if (unzGoToFirstFile(zf) == UNZ_OK)
                {
                    do
                    {
                        char fname[512]{};
                        unz_file_info fi{};
                        if (unzGetCurrentFileInfo(zf, &fi, fname, sizeof(fname) - 1, nullptr, 0, nullptr, 0) != UNZ_OK)
                            continue;
                        std::string low = to_lower(fname);
                        if (ends_with(low, ".srt") || ends_with(low, ".vtt"))
                        {
                            if (unzOpenCurrentFile(zf) == UNZ_OK)
                            {
                                std::string buf;
                                char chunk[4096];
                                int n = 0;
                                while ((n = unzReadCurrentFile(zf, chunk, sizeof(chunk))) > 0)
                                    buf.append(chunk, static_cast<std::size_t>(n));
                                unzCloseCurrentFile(zf);
                                if (buf.size() > best.size()) best = std::move(buf);
                            }
                        }
                    } while (unzGoToNextFile(zf) == UNZ_OK);
                }
                unzClose(zf);
                if (!best.empty()) text = std::move(best);
            }
        }
    }

    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB && static_cast<unsigned char>(text[2]) == 0xBF)
    {
        text.erase(0, 3);
    }
    if (!looks_valid_utf8(text) && to_upper(lang).rfind("AR", 0) == 0)
    {
        text = decode_cp1256_to_utf8(text);
    }

    std::istringstream iss(text);
    std::string line;
    SubtitleCue cur;
    bool in_cue = false;
    while (std::getline(iss, line))
    {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::size_t arrow = line.find("-->");
        if (arrow != std::string::npos)
        {
            if (in_cue && !cur.text.empty()) cues.push_back(cur);
            cur = {};
            cur.start_sec = parse_srt_ts(trim(line.substr(0, arrow)));
            cur.end_sec = parse_srt_ts(trim(line.substr(arrow + 3)));
            in_cue = true;
            continue;
        }
        if (in_cue)
        {
            if (line.empty())
            {
                if (!cur.text.empty()) cues.push_back(cur);
                cur = {};
                in_cue = false;
            }
            else
            {
                std::string clean = trim(strip_html_tags(line));
                if (!clean.empty())
                {
                    if (!cur.text.empty()) cur.text.push_back(' ');
                    cur.text += clean;
                }
            }
        }
    }
    if (in_cue && !cur.text.empty()) cues.push_back(cur);
    return cues;
}

std::string active_subtitle_text(const std::vector<SubtitleCue> &cues, double cur_sec)
{
    for (const auto &c : cues)
    {
        if (cur_sec >= c.start_sec && cur_sec <= c.end_sec) return c.text;
    }
    return "";
}

} // namespace luka
