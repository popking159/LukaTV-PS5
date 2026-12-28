#include "http_client.hpp"
#include "iptv.hpp"
#include "player.hpp"
#include "portal_server.hpp"
#include "ps5_platform.hpp"
#include "qr.hpp"
#include "renderer.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace
{

using namespace luka;
using ps5::PadBtn;
using ps5::has_btn;

constexpr const char *kAppVersion = "1.0.0.08";
constexpr const char *kInstapayUrl = "https://ipn.eg/S/m01098840711/instapay/6fCMPv";
constexpr const char *kPaypalUrl = "https://paypal.me/MNasr2019";

// Theme palette
struct ThemeColors
{
    std::uint32_t bg;
    std::uint32_t panel;
    std::uint32_t card;
    std::uint32_t card_hover;
    std::uint32_t border;
    std::uint32_t text;
    std::uint32_t muted;
    std::uint32_t accent;
    std::uint32_t accent_bright;
    std::uint32_t danger;
    std::uint32_t ok;
};

ThemeColors theme_for(const std::string &name)
{
    ThemeColors t{};
    t.bg = hex_color(0x0A0D12);
    t.panel = hex_color(0x0F141D);
    t.card = hex_color(0x141B26);
    t.card_hover = hex_color(0x1D2838);
    t.border = hex_color(0x283447);
    t.text = hex_color(0xF1F5F9);
    t.muted = hex_color(0x8FA0B8);
    t.danger = hex_color(0xDC2626);
    t.ok = hex_color(0x22C55E);
    if (name == "green")
    {
        t.accent = hex_color(0x16A34A);
        t.accent_bright = hex_color(0x4ADE80);
    }
    else if (name == "orange")
    {
        t.accent = hex_color(0xEA580C);
        t.accent_bright = hex_color(0xFB923C);
    }
    else if (name == "purple")
    {
        t.accent = hex_color(0x9333EA);
        t.accent_bright = hex_color(0xC084FC);
    }
    else
    {
        t.accent = hex_color(0x138FA5);
        t.accent_bright = hex_color(0x22D3EE);
    }
    return t;
}

std::uint32_t parse_hex_rgb(const std::string &hex, std::uint32_t fallback)
{
    std::string s = hex;
    if (!s.empty() && s[0] == '#') s.erase(s.begin());
    if (s.size() != 6) return fallback;
    char *end = nullptr;
    unsigned long v = std::strtoul(s.c_str(), &end, 16);
    if (end != s.c_str() + 6) return fallback;
    return hex_color(static_cast<std::uint32_t>(v));
}

std::string fmt_time(double sec)
{
    if (sec < 0.0 || !std::isfinite(sec)) sec = 0.0;
    long total = static_cast<long>(sec + 0.5);
    long h = total / 3600;
    long m = (total % 3600) / 60;
    long s = total % 60;
    char buf[32];
    if (h > 0) std::snprintf(buf, sizeof(buf), "%ld:%02ld:%02ld", h, m, s);
    else std::snprintf(buf, sizeof(buf), "%02ld:%02ld", m, s);
    return buf;
}

enum class Section
{
    Home = 0,
    Live = 1,
    Movies = 2,
    Series = 3,
    Trending = 4,
    Search = 5,
    Accounts = 6,
    QrAdd = 7,
    Settings = 8
};

enum class ViewMode
{
    Main,
    Details,
    Player,
    QrModal,
    PaymentModal,
    SubModal,
    SearchModal,
    ExitModal,
    PersonModal
};

struct AppState
{
    ps5::Platform platform;
    Renderer renderer;
    Config config;
    PortalServer portal;
    Player player;
    std::unique_ptr<IptvClient> client;

    // Activation
    ActivationStatus activation;
    std::atomic<bool> act_loading{false};
    std::mutex act_mutex;
    ActivationStatus act_pending;
    bool act_ready{false};

    // Cached QRs
    QrMatrix qr_instapay;
    QrMatrix qr_paypal;
    QrMatrix qr_whatsapp;
    QrMatrix qr_portal;
    std::string portal_url;
    bool qr_keys_tab{false};

    // UI Navigation
    Section section{Section::Home};
    ViewMode mode{ViewMode::Main};
    bool focus_sidebar{false};
    int sidebar_idx{0};
    int home_idx{0};

    // Browse state
    std::vector<Category> categories;
    std::vector<MediaItem> items;
    int cat_idx{0};
    int item_idx{0};
    int browse_pane{1}; // 0=categories, 1=items
    int page{1};
    int total_items{0};
    std::string browse_kind;

    // Async loader
    std::atomic<bool> loading{false};
    std::string status_text{"Ready"};
    std::mutex async_mutex;
    bool cats_ready{false};
    std::vector<Category> cats_pending;
    bool items_ready{false};
    std::vector<MediaItem> items_pending;
    int items_total_pending{0};
    bool seasons_ready{false};
    std::vector<Season> seasons_pending;
    bool auth_ready{false};
    int auth_acc_idx{-1};
    AuthResult auth_pending;
    bool stats_ready{false};
    DivStats stats_live_p{}, stats_vod_p{}, stats_ser_p{};
    bool status_ready{false};
    std::string status_pending;

    // Per-account catalog cache (for fast Trending match & Search)
    std::string cache_acc_key;
    std::vector<MediaItem> cached_live;
    std::vector<MediaItem> cached_movies;
    std::vector<MediaItem> cached_series;

    // Search / DualSense OSK state
    std::string search_query;
    std::string active_search_query;
    int search_scope{0}; // 0=All, 1=Live, 2=Movies, 3=Series
    int osk_row{1};
    int osk_col{0};

    // Exit confirmation / Hold [O] state
    int exit_btn{1}; // 0=Cancel, 1=Exit
    std::uint64_t circle_hold_start_ms{0};

    // Details view
    MediaItem detail_item;
    ItemMetadata detail_meta;
    std::atomic<bool> meta_loading{false};
    bool meta_ready{false};
    ItemMetadata meta_pending;
    int detail_cast_idx{0};
    std::vector<Season> detail_seasons;
    int detail_season_idx{0};
    int detail_ep_idx{0};
    int detail_btn{0}; // 0=Play, 1=Fav, 2=Cast strip, 3=Seasons/Eps

    // Person bio modal
    PersonInfo person_info;
    std::atomic<bool> person_loading{false};
    bool person_ready{false};
    PersonInfo person_pending;
    int person_film_idx{0};

    // Accounts & Settings
    int acc_sel{0};
    int acc_btn{0}; // 0=Use, 1=Test, 2=Up, 3=Down, 4=Delete
    int set_idx{0};

    // Player state
    MediaItem playing_item;
    std::string playing_fmt{"m3u8"};
    int live_queue_idx{-1};
    std::vector<MediaItem> live_queue;
    std::vector<std::uint32_t> video_frame;
    int video_fw{0}, video_fh{0};
    bool infobar_visible{true};
    std::uint64_t infobar_hide_ms{0};
    std::uint64_t last_resume_save_ms{0};

    // Right-stick (R3) scrubbing state
    bool rstick_scrubbing{false};
    double scrub_sec{0.0};
    std::uint64_t scrub_start_ms{0};
    std::uint64_t scrub_last_tick_ms{0};
    int scrub_dir{0};

    // SubDL & subtitle customization modal
    std::vector<SubtitleCue> sub_cues;
    std::string sub_loaded_name;
    int sub_tab{0}; // 0=Download SubDL, 1=Style & Sync
    int sub_style_idx{0};
    std::atomic<bool> sub_busy{false};
    bool sub_list_ready{false};
    std::vector<SubdlItem> sub_list_pending;
    bool sub_cues_ready{false};
    std::vector<SubtitleCue> sub_cues_pending;
    std::string sub_loaded_pending;
    std::string sub_status_msg;
    std::vector<SubdlItem> sub_results;
    int sub_sel{0};
    bool subs_loading{false};

    // Toast
    std::string toast_msg;
    std::uint64_t toast_until_ms{0};

    float anim_angle{0.0f};
    std::string active_acc_id;

    void toast(const std::string &msg, std::uint64_t ms = 3200)
    {
        toast_msg = msg;
        toast_until_ms = ps5::Platform::monotonic_ms() + ms;
    }

    void ensure_client()
    {
        Account *a = config.active_account();
        if (!a)
        {
            client.reset();
            active_acc_id.clear();
            return;
        }
        std::string key = a->type + "|" + a->host + "|" + a->username + "|" + a->mac + "|" + config.stream_format + "|" + std::to_string(config.ua_index);
        if (!client || key != active_acc_id)
        {
            client = std::make_unique<IptvClient>(*a, config.stream_format, config.current_ua());
            active_acc_id = key;
            std::lock_guard<std::mutex> lk(async_mutex);
            if (cache_acc_key != key)
            {
                cache_acc_key = key;
                cached_live.clear();
                cached_movies.clear();
                cached_series.clear();
            }
        }
    }

    void start_activation_check()
    {
        if (act_loading.exchange(true)) return;
        std::string mac = platform.mac_address();
        std::thread([this, mac]() {
            ActivationStatus st = check_activation(mac);
            {
                std::lock_guard<std::mutex> lk(act_mutex);
                act_pending = st;
                act_ready = true;
            }
            act_loading.store(false);
        }).detach();
    }

    void start_load_stats()
    {
        ensure_client();
        if (!client || loading.exchange(true)) return;
        status_text = "Updating division counts…";
        Account acc = *config.active_account();
        std::string fmt = config.stream_format;
        std::string ua = config.current_ua();
        std::thread([this, acc, fmt, ua]() {
            IptvClient cl(acc, fmt, ua);
            DivStats ls{}, vs{}, ss{};
            auto lc = cl.get_categories("LIVE");
            ls.cats = std::max(0, static_cast<int>(lc.size()) - 1);
            int tot = 0;
            cl.get_items("LIVE", "all", 1, &tot);
            ls.items = tot;
            auto vc = cl.get_categories("MOVIE");
            vs.cats = std::max(0, static_cast<int>(vc.size()) - 1);
            tot = 0;
            cl.get_items("MOVIE", "all", 1, &tot);
            vs.items = tot;
            auto sc = cl.get_categories("SERIES");
            ss.cats = std::max(0, static_cast<int>(sc.size()) - 1);
            tot = 0;
            cl.get_items("SERIES", "all", 1, &tot);
            ss.items = tot;
            {
                std::lock_guard<std::mutex> lk(async_mutex);
                stats_live_p = ls;
                stats_vod_p = vs;
                stats_ser_p = ss;
                stats_ready = true;
            }
            loading.store(false);
        }).detach();
    }

    void start_load_section_data(const std::string &kind)
    {
        browse_kind = kind;
        categories.clear();
        items.clear();
        cat_idx = 0;
        item_idx = 0;
        page = 1;
        total_items = 0;
        browse_pane = (kind == "TRENDING" || kind == "SEARCH") ? 1 : 0;

        ensure_client();
        if (!client)
        {
            toast("Add an IPTV account first");
            section = Section::Accounts;
            return;
        }

        if (kind == "TRENDING")
        {
            if (loading.exchange(true)) return;
            status_text = "Matching TMDB Trending…";
            std::string key = config.tmdb_api_key;
            Account acc = *config.active_account();
            std::string fmt = config.stream_format;
            std::string ua = config.current_ua();
            std::string akey = active_acc_id;
            std::vector<MediaItem> vod_cat, ser_cat;
            {
                std::lock_guard<std::mutex> lk(async_mutex);
                if (cache_acc_key == akey)
                {
                    vod_cat = cached_movies;
                    ser_cat = cached_series;
                }
            }
            std::thread([this, key, acc, fmt, ua, akey, vod_cat = std::move(vod_cat), ser_cat = std::move(ser_cat)]() mutable {
                auto tmdb_list = fetch_tmdb_trending(key);
                IptvClient cl(acc, fmt, ua);
                bool fetched_vod = false, fetched_ser = false;
                if (vod_cat.empty()) { vod_cat = cl.get_items("MOVIE", "all", 1, nullptr); fetched_vod = true; }
                if (ser_cat.empty()) { ser_cat = cl.get_items("SERIES", "all", 1, nullptr); fetched_ser = true; }
                auto matched = match_trending_with_account(tmdb_list, vod_cat, ser_cat);
                {
                    std::lock_guard<std::mutex> lk(async_mutex);
                    if (cache_acc_key == akey)
                    {
                        if (fetched_vod && !vod_cat.empty()) cached_movies = std::move(vod_cat);
                        if (fetched_ser && !ser_cat.empty()) cached_series = std::move(ser_cat);
                    }
                    items_pending = std::move(matched);
                    items_total_pending = static_cast<int>(items_pending.size());
                    items_ready = true;
                    status_pending = items_pending.empty()
                        ? "No trending items found in account"
                        : ("Trending: " + std::to_string(items_pending.size()) + " matched in account");
                    status_ready = true;
                }
                loading.store(false);
            }).detach();
            return;
        }

        if (loading.exchange(true)) return;
        status_text = "Loading categories…";
        Account acc = *config.active_account();
        std::string fmt = config.stream_format;
        std::string ua = config.current_ua();
        std::string akey = active_acc_id;
        std::string tok = client->stalker_token();
        std::string ep = client->stalker_endpoint();
        (void)tok;
        (void)ep;
        std::thread([this, acc, fmt, ua, kind, akey]() {
            IptvClient cl(acc, fmt, ua);
            auto cats = cl.get_categories(kind);
            if (kind != "LIVE") cats.push_back({"__FAV__", "★ Favorites"});
            else cats.insert(cats.begin() + 1, {"__FAV__", "★ Favorites"});
            int tot = 0;
            auto list = cl.get_items(kind, "all", 1, &tot);
            {
                std::lock_guard<std::mutex> lk(async_mutex);
                if (cache_acc_key == akey && !list.empty())
                {
                    if (kind == "LIVE") cached_live = list;
                    else if (kind == "MOVIE") cached_movies = list;
                    else if (kind == "SERIES") cached_series = list;
                }
                cats_pending = std::move(cats);
                items_pending = std::move(list);
                items_total_pending = tot;
                cats_ready = true;
                items_ready = true;
            }
            loading.store(false);
        }).detach();
    }

    void start_load_items(const std::string &cat_id, int p)
    {
        if (cat_id == "__FAV__")
        {
            items.clear();
            for (const auto &f : config.favorites)
                if (f.kind == browse_kind) items.push_back(f);
            total_items = static_cast<int>(items.size());
            item_idx = 0;
            page = 1;
            browse_pane = 1;
            return;
        }
        ensure_client();
        if (!client || loading.exchange(true)) return;
        status_text = "Loading list…";
        Account acc = *config.active_account();
        std::string fmt = config.stream_format;
        std::string ua = config.current_ua();
        std::string kind = browse_kind;
        std::thread([this, acc, fmt, ua, kind, cat_id, p]() {
            IptvClient cl(acc, fmt, ua);
            int tot = 0;
            auto list = cl.get_items(kind, cat_id, p, &tot);
            {
                std::lock_guard<std::mutex> lk(async_mutex);
                items_pending = std::move(list);
                items_total_pending = tot;
                items_ready = true;
            }
            loading.store(false);
        }).detach();
    }

    void start_open_details(const MediaItem &item)
    {
        detail_item = item;
        detail_meta = {};
        detail_cast_idx = 0;
        detail_seasons.clear();
        detail_season_idx = 0;
        detail_ep_idx = 0;
        detail_btn = 0;
        mode = ViewMode::Details;

        if (!config.tmdb_api_key.empty() && !meta_loading.exchange(true))
        {
            std::string key = config.tmdb_api_key;
            MediaItem snap = item;
            std::thread([this, key, snap]() {
                ItemMetadata m = fetch_tmdb_item_metadata(key, snap);
                {
                    std::lock_guard<std::mutex> lk(async_mutex);
                    meta_pending = std::move(m);
                    meta_ready = true;
                }
                meta_loading.store(false);
            }).detach();
        }

        if (item.kind == "SERIES" && config.active_account())
        {
            Account acc = *config.active_account();
            std::string fmt = config.stream_format;
            std::string ua = config.current_ua();
            std::string sid = item.id;
            loading.store(true);
            status_text = "Loading seasons…";
            std::thread([this, acc, fmt, ua, sid]() {
                IptvClient cl(acc, fmt, ua);
                auto seas = cl.get_series_seasons(sid);
                {
                    std::lock_guard<std::mutex> lk(async_mutex);
                    seasons_pending = std::move(seas);
                    seasons_ready = true;
                }
                loading.store(false);
            }).detach();
        }
    }

    void start_open_person(const CastMember &cm)
    {
        if (cm.id.empty()) return;
        person_info = {};
        person_info.id = cm.id;
        person_info.name = cm.name;
        person_info.photo_url = cm.photo_url;
        person_film_idx = 0;
        mode = ViewMode::PersonModal;

        if (config.tmdb_api_key.empty()) return;
        if (person_loading.exchange(true)) return;
        std::string key = config.tmdb_api_key;
        std::string pid = cm.id;
        std::vector<MediaItem> vod_cat, ser_cat;
        {
            std::lock_guard<std::mutex> lk(async_mutex);
            vod_cat = cached_movies;
            ser_cat = cached_series;
        }
        std::thread([this, key, pid, vod_cat = std::move(vod_cat), ser_cat = std::move(ser_cat)]() mutable {
            PersonInfo pi = fetch_tmdb_person(key, pid, vod_cat, ser_cat);
            {
                std::lock_guard<std::mutex> lk(async_mutex);
                person_pending = std::move(pi);
                person_ready = true;
            }
            person_loading.store(false);
        }).detach();
    }

    void start_subdl_search()
    {
        if (config.subdl_api_key.empty())
        {
            sub_status_msg = "Set SubDL API key via Settings → QR Pairing";
            return;
        }
        if (sub_busy.exchange(true)) return;
        sub_results.clear();
        sub_sel = 0;
        sub_status_msg = "Searching SubDL (" + config.subdl_lang + ")…";
        std::string key = config.subdl_api_key;
        std::string title = playing_item.name;
        std::string lang = config.subdl_lang;
        std::string tid = playing_item.tmdb_id;
        std::thread([this, key, title, lang, tid]() {
            auto list = search_subdl(key, title, lang, tid);
            {
                std::lock_guard<std::mutex> lk(async_mutex);
                sub_list_pending = std::move(list);
                sub_list_ready = true;
            }
            sub_busy.store(false);
        }).detach();
    }

    void start_subdl_download(const SubdlItem &it)
    {
        if (it.url.empty() || sub_busy.exchange(true)) return;
        sub_status_msg = "Downloading " + it.name + "…";
        std::string url = it.url;
        std::string lang = it.lang.empty() ? config.subdl_lang : it.lang;
        std::string name = it.name;
        std::thread([this, url, lang, name]() {
            auto cues = download_and_parse_sub(url, lang);
            {
                std::lock_guard<std::mutex> lk(async_mutex);
                sub_cues_pending = std::move(cues);
                sub_loaded_pending = name;
                sub_cues_ready = true;
            }
            sub_busy.store(false);
        }).detach();
    }

    void start_playback(const MediaItem &item, const std::string &override_fmt = "")
    {
        ensure_client();
        Account *acc = config.active_account();
        if (!acc || !client)
        {
            toast("No active account");
            return;
        }
        playing_item = item;
        if (playing_item.poster.empty() && !detail_item.poster.empty())
            playing_item.poster = detail_item.poster;
        if (playing_item.tmdb_id.empty() && !detail_item.tmdb_id.empty())
            playing_item.tmdb_id = detail_item.tmdb_id;
        playing_fmt = override_fmt.empty() ? config.stream_format : override_fmt;
        sub_cues.clear();
        sub_results.clear();
        sub_loaded_name.clear();
        sub_status_msg.clear();
        sub_sel = 0;
        rstick_scrubbing = false;
        scrub_dir = 0;
        infobar_visible = true;
        infobar_hide_ms = ps5::Platform::monotonic_ms() + 5500;
        mode = ViewMode::Player;

        if (item.kind == "LIVE")
        {
            live_queue = items;
            live_queue_idx = item_idx;
        }

        std::string url = client->resolve_stream_url(item, override_fmt);
        if (url.empty())
        {
            toast("Could not resolve stream URL");
            mode = ViewMode::Main;
            return;
        }
        bool is_live = (item.kind == "LIVE");
        double start_sec = 0.0;
        if (!is_live)
        {
            ResumePoint rp = config.get_resume(item_resume_key(*acc, item));
            if (rp.pos_sec >= 5.0) start_sec = rp.pos_sec;
        }
        std::string cookie;
        if (acc->type == "STALKER" && !acc->mac.empty())
            cookie = "mac=" + normalize_mac(acc->mac) + "; stb_lang=en; timezone=GMT";

        player.start(url, config.current_ua(), acc->host, cookie, config.buffer_mode, is_live, start_sec);
    }

    void stop_playback()
    {
        PlayerInfo pi = player.info();
        if (Account *acc = config.active_account(); acc && playing_item.kind != "LIVE" && pi.cur_sec >= 5.0)
        {
            config.set_resume(item_resume_key(*acc, playing_item), pi.cur_sec, pi.dur_sec);
        }
        player.stop();
        video_frame.clear();
        video_fw = 0;
        video_fh = 0;
        mode = (playing_item.kind == "MOVIE" || playing_item.kind == "EPISODE") ? ViewMode::Details : ViewMode::Main;
    }

    void zap_live(int delta)
    {
        if (live_queue.size() < 2) return;
        int n = static_cast<int>(live_queue.size());
        live_queue_idx = (live_queue_idx + delta + n) % n;
        item_idx = live_queue_idx;
        start_playback(live_queue[static_cast<std::size_t>(live_queue_idx)]);
    }

    void open_search_modal()
    {
        if (!config.active_account())
        {
            toast("Add an IPTV account first");
            section = Section::Accounts;
            return;
        }
        mode = ViewMode::SearchModal;
    }

    void start_search(const std::string &query, int scope)
    {
        std::string q = query;
        while (!q.empty() && q.front() == ' ') q.erase(q.begin());
        while (!q.empty() && q.back() == ' ') q.pop_back();
        if (q.empty())
        {
            toast("Type a search word first");
            return;
        }
        ensure_client();
        if (!client)
        {
            toast("Add an IPTV account first");
            mode = ViewMode::Main;
            section = Section::Accounts;
            return;
        }
        if (loading.exchange(true)) return;

        section = Section::Search;
        sidebar_idx = static_cast<int>(Section::Search);
        browse_kind = "SEARCH";
        browse_pane = 1;
        mode = ViewMode::Main;
        active_search_query = q;
        categories.clear();
        items.clear();
        item_idx = 0;
        total_items = 0;
        status_text = "Searching \"" + q + "\"…";

        Account acc = *config.active_account();
        std::string fmt = config.stream_format;
        std::string ua = config.current_ua();
        std::string akey = active_acc_id;

        std::vector<MediaItem> c_live, c_vod, c_ser;
        {
            std::lock_guard<std::mutex> lk(async_mutex);
            if (cache_acc_key == akey)
            {
                c_live = cached_live;
                c_vod = cached_movies;
                c_ser = cached_series;
            }
        }

        std::thread([this, q, scope, acc, fmt, ua, akey,
                     c_live = std::move(c_live),
                     c_vod = std::move(c_vod),
                     c_ser = std::move(c_ser)]() mutable {
            IptvClient cl(acc, fmt, ua);
            bool need_live = (scope == 0 || scope == 1);
            bool need_vod = (scope == 0 || scope == 2);
            bool need_ser = (scope == 0 || scope == 3);
            bool fl = false, fv = false, fs = false;
            if (need_live && c_live.empty()) { c_live = cl.get_items("LIVE", "all", 1, nullptr); fl = true; }
            if (need_vod && c_vod.empty()) { c_vod = cl.get_items("MOVIE", "all", 1, nullptr); fv = true; }
            if (need_ser && c_ser.empty()) { c_ser = cl.get_items("SERIES", "all", 1, nullptr); fs = true; }

            auto lower_str = [](const std::string &s) {
                std::string o = s;
                for (char &c : o)
                    if (static_cast<unsigned char>(c) < 0x80u)
                        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                return o;
            };
            std::string ql = lower_str(q);

            std::vector<MediaItem> prefix_hits, sub_hits;
            auto scan = [&](const std::vector<MediaItem> &cat) {
                for (const auto &it : cat)
                {
                    if (prefix_hits.size() + sub_hits.size() >= 250) break;
                    std::string nl = lower_str(it.name);
                    std::size_t pos = nl.find(ql);
                    if (pos == std::string::npos) continue;
                    if (pos == 0) prefix_hits.push_back(it);
                    else sub_hits.push_back(it);
                }
            };
            if (need_vod) scan(c_vod);
            if (need_ser) scan(c_ser);
            if (need_live) scan(c_live);

            std::vector<MediaItem> results;
            results.reserve(prefix_hits.size() + sub_hits.size());
            for (auto &m : prefix_hits) results.push_back(std::move(m));
            for (auto &m : sub_hits) results.push_back(std::move(m));

            {
                std::lock_guard<std::mutex> lk(async_mutex);
                if (cache_acc_key == akey)
                {
                    if (fl && !c_live.empty()) cached_live = std::move(c_live);
                    if (fv && !c_vod.empty()) cached_movies = std::move(c_vod);
                    if (fs && !c_ser.empty()) cached_series = std::move(c_ser);
                }
                items_pending = std::move(results);
                items_total_pending = static_cast<int>(items_pending.size());
                items_ready = true;
                status_pending = "Search \"" + q + "\": " + std::to_string(items_pending.size()) + " results";
                status_ready = true;
            }
            loading.store(false);
        }).detach();
    }

    [[noreturn]] void perform_clean_exit()
    {
        player.stop();
        portal.stop();
        config.save();
        platform.exit_app();
    }

    void open_qr_modal(bool keys_tab)
    {
        qr_keys_tab = keys_tab;
        portal.start();
        std::string base = "http://" + platform.local_ip() + ":" + std::to_string(portal.port());
        portal_url = keys_tab ? (base + "/?tab=keys") : base;
        qr_portal = generate_qr_code(portal_url);
        mode = ViewMode::QrModal;
    }

    void poll_async_results()
    {
        // Activation result
        {
            std::lock_guard<std::mutex> lk(act_mutex);
            if (act_ready)
            {
                activation = act_pending;
                act_ready = false;
                if (activation.activated && config.active_account())
                    start_load_stats();
            }
        }
        // Portal server phone submissions
        PairingAccount pa;
        if (portal.pop_account(pa))
        {
            Account a;
            a.type = pa.type;
            a.name = pa.name;
            a.host = pa.host;
            a.username = pa.username;
            a.password = pa.password;
            a.mac = pa.mac;
            config.accounts.push_back(std::move(a));
            config.active_account_idx = static_cast<int>(config.accounts.size()) - 1;
            config.save();
            active_acc_id.clear();
            mode = ViewMode::Main;
            section = Section::Accounts;
            toast("✓ Account added from phone!");
        }
        PairingKeys pk;
        if (portal.pop_keys(pk))
        {
            if (!pk.tmdb_api_key.empty()) config.tmdb_api_key = pk.tmdb_api_key;
            if (!pk.subdl_api_key.empty()) config.subdl_api_key = pk.subdl_api_key;
            config.save();
            mode = ViewMode::Main;
            toast("✓ API keys updated from phone!");
        }
        // Browse / details / auth results
        {
            std::lock_guard<std::mutex> lk(async_mutex);
            if (cats_ready)
            {
                categories = std::move(cats_pending);
                cats_ready = false;
                cat_idx = 0;
            }
            if (items_ready)
            {
                items = std::move(items_pending);
                total_items = items_total_pending;
                items_ready = false;
                item_idx = 0;
                status_text = "Loaded " + std::to_string(items.size()) + " items";
            }
            if (seasons_ready)
            {
                detail_seasons = std::move(seasons_pending);
                seasons_ready = false;
                status_text = "Ready";
            }
            if (meta_ready)
            {
                detail_meta = std::move(meta_pending);
                meta_ready = false;
                if (detail_meta.loaded)
                {
                    if (detail_item.plot.empty() && !detail_meta.plot.empty()) detail_item.plot = detail_meta.plot;
                    if (detail_item.genre.empty() && !detail_meta.genre.empty()) detail_item.genre = detail_meta.genre;
                    if ((detail_item.rating.empty() || detail_item.rating == "0" || detail_item.rating == "0.0") && !detail_meta.rating.empty())
                        detail_item.rating = detail_meta.rating;
                    if (detail_item.year.empty() && !detail_meta.year.empty()) detail_item.year = detail_meta.year;
                    if (detail_item.tmdb_id.empty() && !detail_meta.tmdb_id.empty()) detail_item.tmdb_id = detail_meta.tmdb_id;
                    if (detail_item.backdrop.empty() && !detail_meta.backdrop.empty()) detail_item.backdrop = detail_meta.backdrop;
                    if (detail_item.poster.empty() && !detail_meta.poster.empty()) detail_item.poster = detail_meta.poster;
                }
            }
            if (person_ready)
            {
                if (person_pending.loaded) person_info = std::move(person_pending);
                person_ready = false;
            }
            if (sub_list_ready)
            {
                sub_results = std::move(sub_list_pending);
                sub_list_ready = false;
                sub_sel = 0;
                sub_status_msg = sub_results.empty()
                    ? "No subtitles found for \"" + playing_item.name + "\""
                    : ("Found " + std::to_string(sub_results.size()) + " subtitles — [X] Download");
            }
            if (sub_cues_ready)
            {
                sub_cues = std::move(sub_cues_pending);
                sub_loaded_name = std::move(sub_loaded_pending);
                sub_cues_ready = false;
                if (!sub_cues.empty())
                {
                    sub_status_msg = "Loaded " + std::to_string(sub_cues.size()) + " lines";
                    toast("✓ Subtitle loaded: " + std::to_string(sub_cues.size()) + " lines");
                    mode = ViewMode::Player;
                    infobar_visible = true;
                    infobar_hide_ms = ps5::Platform::monotonic_ms() + 4000;
                }
                else
                {
                    sub_status_msg = "Failed to parse subtitle file";
                    toast("Subtitle download failed");
                }
            }
            if (auth_ready)
            {
                if (auth_acc_idx >= 0 && auth_acc_idx < static_cast<int>(config.accounts.size()))
                {
                    auto &a = config.accounts[static_cast<std::size_t>(auth_acc_idx)];
                    a.expiry = auth_pending.expiry;
                    a.exp_ts = auth_pending.exp_ts;
                    a.last_status = (auth_pending.ok ? "✓ " : "✗ ") + auth_pending.msg;
                    config.save();
                    toast(a.last_status);
                }
                auth_ready = false;
                status_text = "Ready";
            }
            if (stats_ready)
            {
                config.live_stats = stats_live_p;
                config.vod_stats = stats_vod_p;
                config.series_stats = stats_ser_p;
                stats_ready = false;
                status_text = "Counts updated";
                toast("Division counts updated!");
            }
            if (status_ready)
            {
                status_text = std::move(status_pending);
                status_ready = false;
            }
        }
    }

    void draw_activation_screen(const ThemeColors &t)
    {
        renderer.gradient_v(0, 0, 1920, 1080, hex_color(0x0B1220), hex_color(0x05070B));
        renderer.fill_round_rect(120, 60, 1680, 960, 24, hex_color(0x0E1522, 240));
        renderer.stroke_round_rect(120, 60, 1680, 960, 24, 2, t.accent);

        if (const Image *logo = renderer.get_icon("app"))
            renderer.blit_image(*logo, 170, 100, 96, 96);

        renderer.draw_text(290, 102, "LukaTV PS5", 46, t.text, true);
        std::string subtitle = std::string("v") + kAppVersion + "  •  Support Development (Optional Donation)";
        renderer.draw_text(290, 160, subtitle, 22, t.muted);

        // MAC badge
        renderer.fill_round_rect(1260, 104, 490, 88, 16, hex_color(0x162133));
        renderer.stroke_round_rect(1260, 104, 490, 88, 16, 2, t.accent_bright);
        renderer.draw_text(1505, 114, "YOUR PS5 MAC ADDRESS", 15, t.muted, true, 0, Renderer::Align::Center);
        renderer.draw_text(1505, 138, platform.mac_address(), 28, t.accent_bright, true, 0, Renderer::Align::Center);

        // Status bar
        std::string status = "LukaTV is free to use without activation. Scan any QR code below if you'd like to support the developer:";
        renderer.fill_round_rect(170, 228, 1580, 66, 12, hex_color(0x131D2D));
        renderer.draw_text(960, 246, status, 23, t.accent_bright, true, 1520, Renderer::Align::Center);

        // 3 Donation QR Cards
        struct PayCard { const char *title; const char *price; const char *icon; const QrMatrix *qr; const char *note; };
        const PayCard cards[3] = {
            {"InstaPay", "150 LE (Donation)", "instapay", &qr_instapay, "Scan with InstaPay app"},
            {"PayPal", "5 USD (Donation)", "paypal", &qr_paypal, "Scan to donate via PayPal"},
            {"WhatsApp", "201098840711", "whatsapp", &qr_whatsapp, "Contact developer / feedback"},
        };
        for (int i = 0; i < 3; ++i)
        {
            int cx = 190 + i * 525;
            int cy = 330;
            renderer.fill_round_rect(cx, cy, 480, 520, 20, t.card);
            renderer.stroke_round_rect(cx, cy, 480, 520, 20, 2, t.border);
            if (const Image *ic = renderer.get_icon(cards[i].icon))
                renderer.blit_image(*ic, cx + 190, cy + 20, 100, 62);
            renderer.draw_text(cx + 240, cy + 92, cards[i].title, 28, t.text, true, 0, Renderer::Align::Center);
            renderer.draw_text(cx + 240, cy + 130, cards[i].price, 22, t.accent_bright, true, 0, Renderer::Align::Center);
            renderer.draw_qr(cx + 100, cy + 172, 280, *cards[i].qr);
            renderer.draw_text(cx + 240, cy + 468, cards[i].note, 19, t.muted, false, 440, Renderer::Align::Center);
        }

        // Back button
        renderer.fill_round_rect(760, 895, 400, 74, 14, t.accent);
        renderer.stroke_round_rect(760, 895, 400, 74, 14, 3, hex_color(0xFFFFFF));
        renderer.draw_text(960, 916, "[O] or [X]  Back to App", 24, hex_color(0xFFFFFF), true, 0, Renderer::Align::Center);
    }

    void draw_sidebar(const ThemeColors &t)
    {
        renderer.fill_rect(0, 0, 250, 1080, t.panel);
        renderer.fill_rect(249, 0, 2, 1080, t.border);
        if (const Image *logo = renderer.get_icon("app"))
            renderer.blit_image(*logo, 24, 22, 50, 50);
        renderer.draw_text(86, 22, "LukaTV", 28, t.text, true);
        renderer.draw_text(86, 56, std::string("PS5 v") + kAppVersion, 14, t.muted);

        static const char *kLabels[9] = {
            "Home", "Live TV", "Movies", "Series", "Trending", "Search", "Accounts", "QR Add", "Settings"
        };
        for (int i = 0; i < 9; ++i)
        {
            int by = (i < 6) ? (112 + i * 66) : (660 + (i - 6) * 66);
            bool active = (static_cast<int>(section) == i);
            bool focused = (focus_sidebar && sidebar_idx == i);
            std::uint32_t bg = focused ? t.accent : (active ? t.card_hover : rgba(0, 0, 0, 0));
            if ((bg >> 24) > 0) renderer.fill_round_rect(16, by, 218, 54, 12, bg);
            if (focused) renderer.stroke_round_rect(16, by, 218, 54, 12, 2, hex_color(0xFFFFFF));
            else if (active) renderer.fill_rect(16, by + 11, 5, 32, t.accent_bright);
            renderer.draw_text(38, by + 13, kLabels[i], 21, focused ? hex_color(0xFFFFFF) : (active ? t.accent_bright : t.text), active || focused);
        }

        renderer.fill_rect(16, 985, 218, 1, t.border);
        renderer.draw_text(22, 1005, status_text, 15, t.muted, false, 206);
    }

    void draw_topbar(const ThemeColors &t)
    {
        renderer.fill_rect(250, 0, 1670, 86, t.panel);
        renderer.fill_rect(250, 85, 1670, 2, t.border);

        renderer.draw_text(286, 28, "[X] Select  [O] Back/Exit  [Options] Search  [Tri] Fav  [Sq] Reload  [L1/R1] Section", 17, t.muted);

        // Active account pill
        const Account *acc = config.active_account();
        std::string pill = acc ? (acc->name + (acc->exp_ts > 0 ? ("  •  " + format_days_left(*acc)) : "")) : "No Account";
        int pw = std::min(520, renderer.measure_text(pill, 18, true) + 40);
        renderer.fill_round_rect(1880 - pw, 20, pw, 46, 23, t.card);
        renderer.stroke_round_rect(1880 - pw, 20, pw, 46, 23, 2, t.accent);
        renderer.draw_text(1880 - pw / 2, 31, pill, 18, t.accent_bright, true, pw - 24, Renderer::Align::Center);
    }

    void draw_home(const ThemeColors &t)
    {
        // Hero card
        renderer.fill_round_rect(290, 120, 1590, 230, 22, t.card);
        renderer.stroke_round_rect(290, 120, 1590, 230, 22, 2, t.accent);
        renderer.draw_text(336, 154, "LUKATV PLAYSTATION 5", 18, t.accent_bright, true);
        renderer.draw_text(336, 186, "Watch Live TV, Movies & Series", 44, t.text, true);
        renderer.draw_text(336, 256, "PPSA99100  •  Native C++20 + FFmpeg  •  Free Edition", 22, t.muted);

        struct Tile { const char *title; const char *icon; std::string sub; };
        Tile tiles[4] = {
            {"Live TV", "live", std::to_string(config.live_stats.cats) + " Cats  •  " + std::to_string(config.live_stats.items) + " Channels"},
            {"Movies", "movies", std::to_string(config.vod_stats.cats) + " Cats  •  " + std::to_string(config.vod_stats.items) + " Movies"},
            {"Series", "series", std::to_string(config.series_stats.cats) + " Cats  •  " + std::to_string(config.series_stats.items) + " Series"},
            {"Trending", "trending", "TMDB Weekly Picks"},
        };
        for (int i = 0; i < 4; ++i)
        {
            int tx = 290 + (i % 2) * 810;
            int ty = 395 + (i / 2) * 290;
            bool focused = (!focus_sidebar && home_idx == i);
            renderer.fill_round_rect(tx, ty, 780, 260, 22, focused ? t.card_hover : t.card);
            renderer.stroke_round_rect(tx, ty, 780, 260, 22, focused ? 4 : 2, focused ? t.accent_bright : t.border);
            if (const Image *ic = renderer.get_icon(tiles[i].icon))
                renderer.blit_image(*ic, tx + 38, ty + 48, 160, 160);
            renderer.draw_text(tx + 230, ty + 76, tiles[i].title, 40, t.text, true);
            renderer.draw_text(tx + 230, ty + 138, tiles[i].sub, 24, focused ? t.accent_bright : t.muted, true);
        }
        renderer.draw_text(290, 995, "[Square] Reload counts  •  [Triangle] Donate (QR)  •  [Options] Search  •  [O] or Hold [O] Exit", 18, t.muted);
    }

    void draw_browse(const ThemeColors &t)
    {
        bool show_cats = (browse_kind != "TRENDING" && browse_kind != "SEARCH");
        bool is_search = (browse_kind == "SEARCH");
        int list_x = show_cats ? 630 : 290;
        int list_w = show_cats ? 1250 : 1590;
        int grid_top = is_search ? 168 : 116;

        if (is_search)
        {
            renderer.fill_round_rect(290, 104, 1590, 50, 12, t.panel);
            renderer.stroke_round_rect(290, 104, 1590, 50, 12, 1, t.border);
            std::string sh = "Search: \"" + active_search_query + "\"  (" + std::to_string(items.size()) + " results)   •   Press [Options] for New Search";
            renderer.draw_text(312, 116, sh, 20, t.accent_bright, true, 1540);
        }

        if (show_cats)
        {
            renderer.fill_round_rect(282, 110, 326, 938, 16, t.panel);
            renderer.stroke_round_rect(282, 110, 326, 938, 16, 1, t.border);
            int visible = 14;
            int start = std::max(0, std::min(cat_idx - visible / 2, static_cast<int>(categories.size()) - visible));
            for (int row = 0; row < visible && (start + row) < static_cast<int>(categories.size()); ++row)
            {
                int idx = start + row;
                int cy = 126 + row * 64;
                bool active = (idx == cat_idx);
                bool focused = (!focus_sidebar && browse_pane == 0 && active);
                if (active) renderer.fill_round_rect(294, cy, 302, 56, 10, focused ? t.accent : t.card_hover);
                if (focused) renderer.stroke_round_rect(294, cy, 302, 56, 10, 2, hex_color(0xFFFFFF));
                renderer.draw_text(310, cy + 16, categories[static_cast<std::size_t>(idx)].name, 20,
                                   focused ? hex_color(0xFFFFFF) : (active ? t.accent_bright : t.text), active, 270);
            }
        }

        if (loading.load() && items.empty())
        {
            renderer.draw_spinner(list_x + list_w / 2, 520, 42, 8, anim_angle, t.accent_bright);
            renderer.draw_text(list_x + list_w / 2, 590, status_text, 24, t.muted, true, 0, Renderer::Align::Center);
            return;
        }
        if (items.empty())
        {
            renderer.draw_text(list_x + list_w / 2, 520, "No items found in this category.", 26, t.muted, true, 0, Renderer::Align::Center);
            return;
        }

        if (browse_kind == "LIVE")
        {
            int visible = 12;
            int start = std::max(0, std::min(item_idx - visible / 2, static_cast<int>(items.size()) - visible));
            for (int row = 0; row < visible && (start + row) < static_cast<int>(items.size()); ++row)
            {
                int idx = start + row;
                const auto &ch = items[static_cast<std::size_t>(idx)];
                int ry = 114 + row * 76;
                bool focused = (!focus_sidebar && browse_pane == 1 && idx == item_idx);
                renderer.fill_round_rect(list_x, ry, list_w, 66, 12, focused ? t.card_hover : t.card);
                if (focused) renderer.stroke_round_rect(list_x, ry, list_w, 66, 12, 3, t.accent_bright);
                char nbuf[16];
                std::snprintf(nbuf, sizeof(nbuf), "%03d", idx + 1);
                renderer.draw_text(list_x + 20, ry + 20, nbuf, 22, t.accent_bright, true);
                if (const Image *logo = renderer.get_remote_image(ch.poster))
                    renderer.blit_image(*logo, list_x + 84, ry + 8, 50, 50);
                renderer.draw_text(list_x + 154, ry + 18, ch.name, 24, focused ? hex_color(0xFFFFFF) : t.text, focused, list_w - 220);
                if (config.is_fav(ch))
                    renderer.draw_text(list_x + list_w - 46, ry + 18, "♥", 26, hex_color(0xEF4444), true);
            }
        }
        else
        {
            // Poster grid (5 columns x 2 rows)
            int cols = 5;
            int card_w = (list_w - (cols - 1) * 20) / cols;
            int card_h = is_search ? 392 : 415;
            int per_page = cols * 2;
            int page_start = (item_idx / per_page) * per_page;
            for (int k = 0; k < per_page && (page_start + k) < static_cast<int>(items.size()); ++k)
            {
                int idx = page_start + k;
                const auto &m = items[static_cast<std::size_t>(idx)];
                int col = k % cols;
                int row = k / cols;
                int cx = list_x + col * (card_w + 20);
                int cy = grid_top + row * (card_h + 24);
                bool focused = (!focus_sidebar && browse_pane == 1 && idx == item_idx);
                renderer.fill_round_rect(cx, cy, card_w, card_h, 16, focused ? t.card_hover : t.card);
                if (const Image *poster = renderer.get_remote_image(m.poster))
                    renderer.blit_image(*poster, cx + 6, cy + 6, card_w - 12, card_h - 80, true);
                else
                    renderer.fill_round_rect(cx + 6, cy + 6, card_w - 12, card_h - 80, 12, hex_color(0x1E293B));

                if (is_search)
                {
                    std::uint32_t pill_col = (m.kind == "LIVE") ? hex_color(0xDC2626, 225)
                                           : (m.kind == "MOVIE") ? hex_color(0x0284C7, 225)
                                           : hex_color(0x7C3AED, 225);
                    renderer.fill_round_rect(cx + 12, cy + 12, 86, 28, 8, pill_col);
                    renderer.draw_text(cx + 55, cy + 17, m.kind, 14, hex_color(0xFFFFFF), true, 0, Renderer::Align::Center);
                }

                if (config.is_fav(m))
                {
                    renderer.fill_round_rect(cx + card_w - 48, cy + 14, 34, 34, 17, hex_color(0x000000, 190));
                    renderer.draw_text(cx + card_w - 31, cy + 16, "♥", 22, hex_color(0xEF4444), true, 0, Renderer::Align::Center);
                }

                // Resume progress bar
                if (const Account *acc = config.active_account())
                {
                    ResumePoint rp = config.get_resume(item_resume_key(*acc, m));
                    if (rp.pos_sec >= 5.0 && rp.dur_sec > 0.0)
                    {
                        float frac = std::clamp(static_cast<float>(rp.pos_sec / rp.dur_sec), 0.0f, 1.0f);
                        renderer.fill_rect(cx + 8, cy + card_h - 82, card_w - 16, 6, hex_color(0x000000, 190));
                        renderer.fill_rect(cx + 8, cy + card_h - 82, static_cast<int>((card_w - 16) * frac), 6, t.accent_bright);
                    }
                }
                if (focused) renderer.stroke_round_rect(cx, cy, card_w, card_h, 16, 4, t.accent_bright);
                renderer.draw_text(cx + 12, cy + card_h - 62, m.name, 19, focused ? hex_color(0xFFFFFF) : t.text, focused, card_w - 24);
                if (!m.rating.empty())
                    renderer.draw_text(cx + 12, cy + card_h - 32, "★ " + m.rating + (m.year.empty() ? "" : ("  •  " + m.year)), 15, t.muted, false, card_w - 24);
            }
        }
    }

    void draw_details(const ThemeColors &t)
    {
        renderer.gradient_v(0, 0, 1920, 1080, hex_color(0x0B1018), hex_color(0x05070B));
        std::string bd = !detail_meta.backdrop.empty() ? detail_meta.backdrop : detail_item.backdrop;
        if (!bd.empty())
        {
            if (const Image *bimg = renderer.get_remote_image(bd))
            {
                renderer.blit_image(*bimg, 0, 0, 1920, 1080, true, 95);
                renderer.fill_rect(0, 0, 1920, 1080, hex_color(0x070B12, 165));
            }
        }
        renderer.fill_round_rect(80, 56, 1760, 968, 26, hex_color(0x0D131E, 232));
        renderer.stroke_round_rect(80, 56, 1760, 968, 26, 2, t.accent);

        if (const Image *poster = renderer.get_remote_image(detail_item.poster))
            renderer.blit_image(*poster, 126, 104, 340, 500, true);
        else
            renderer.fill_round_rect(126, 104, 340, 500, 16, hex_color(0x1E293B));

        bool rtl_title = Renderer::has_arabic(detail_item.name);
        renderer.draw_text(rtl_title ? 1790 : 510, 108, detail_item.name, 40, t.text, true, 1260,
                           rtl_title ? Renderer::Align::Right : Renderer::Align::Left);

        std::string meta = detail_item.kind;
        if (!detail_item.year.empty()) meta += "  •  " + detail_item.year;
        if (!detail_meta.runtime.empty()) meta += "  •  " + detail_meta.runtime;
        if (!detail_item.rating.empty()) meta += "  •  ★ " + detail_item.rating;
        if (!detail_item.genre.empty()) meta += "  •  " + detail_item.genre;
        renderer.draw_text(510, 166, meta, 21, t.accent_bright, true, 1260);

        if (!detail_item.plot.empty())
            renderer.draw_text_wrapped(510, 212, 1260, 32, 5, detail_item.plot, 21, t.muted);

        // Buttons: Play / Fav
        bool fav = config.is_fav(detail_item);
        bool play_f = (detail_btn == 0);
        renderer.fill_round_rect(510, 412, 270, 62, 14, play_f ? t.accent : t.card_hover);
        if (play_f) renderer.stroke_round_rect(510, 412, 270, 62, 14, 3, hex_color(0xFFFFFF));
        renderer.draw_text(645, 429, "▶  Play Now", 23, hex_color(0xFFFFFF), true, 0, Renderer::Align::Center);

        bool fav_f = (detail_btn == 1);
        renderer.fill_round_rect(804, 412, 290, 62, 14, fav_f ? hex_color(0xBE123C) : t.card_hover);
        if (fav_f) renderer.stroke_round_rect(804, 412, 290, 62, 14, 3, hex_color(0xFFFFFF));
        renderer.draw_text(949, 429, fav ? "♥  In Favorites" : "♡  Add Favorite", 23, hex_color(0xFFFFFF), true, 0, Renderer::Align::Center);

        // Cast & Director horizontal strip
        int cast_y = 500;
        std::string cast_hdr = "Cast & Director";
        if (meta_loading.load()) cast_hdr += "  (loading…)";
        else if (!detail_meta.cast.empty()) cast_hdr += "  •  Highlight & press [X] for Bio & Movies";
        else if (config.tmdb_api_key.empty()) cast_hdr += "  •  Set TMDB key in Settings → QR Pairing";
        renderer.draw_text(510, cast_y, cast_hdr, 19, (detail_btn == 2) ? t.accent_bright : t.muted, true, 1260);

        if (!detail_meta.cast.empty())
        {
            int vis_c = 6;
            int total_c = static_cast<int>(detail_meta.cast.size());
            int start_c = std::max(0, std::min(detail_cast_idx - 2, total_c - vis_c));
            int cw = 196, gap = 16;
            for (int k = 0; k < vis_c && (start_c + k) < total_c; ++k)
            {
                int idx = start_c + k;
                const auto &cm = detail_meta.cast[static_cast<std::size_t>(idx)];
                int cx = 510 + k * (cw + gap);
                int cy = cast_y + 32;
                bool cf = (detail_btn == 2 && idx == detail_cast_idx);
                renderer.fill_round_rect(cx, cy, cw, 198, 14, cf ? t.card_hover : t.card);
                if (!cm.photo_url.empty())
                {
                    if (const Image *ph = renderer.get_remote_image(cm.photo_url))
                        renderer.blit_image(*ph, cx + 8, cy + 8, cw - 16, 126, true);
                    else
                        renderer.fill_round_rect(cx + 8, cy + 8, cw - 16, 126, 10, hex_color(0x1E293B));
                }
                else
                {
                    renderer.fill_round_rect(cx + 8, cy + 8, cw - 16, 126, 10, hex_color(0x1E293B));
                    std::string init = cm.name.empty() ? "?" : cm.name.substr(0, 1);
                    renderer.draw_text(cx + cw / 2, cy + 52, init, 34, t.muted, true, 0, Renderer::Align::Center);
                }
                if (cf) renderer.stroke_round_rect(cx, cy, cw, 198, 14, 3, t.accent_bright);
                renderer.draw_text(cx + 10, cy + 142, cm.name, 16, cf ? hex_color(0xFFFFFF) : t.text, true, cw - 20);
                renderer.draw_text(cx + 10, cy + 166, cm.role, 14, cm.role == "Director" ? t.accent_bright : t.muted, false, cw - 20);
            }
        }

        // Seasons & Episodes (for Series)
        if (detail_item.kind == "SERIES")
        {
            int sy = 748;
            renderer.draw_text(126, sy, loading.load() ? "Loading seasons & episodes…" : "Seasons & Episodes  ([L1/R1] Season, [X] Play Episode)", 20, t.muted, true);
            if (!detail_seasons.empty())
            {
                const auto &sea = detail_seasons[static_cast<std::size_t>(detail_season_idx)];
                renderer.draw_text(126, sy + 30, sea.name + "  (" + std::to_string(sea.episodes.size()) + " episodes)", 21, t.accent_bright, true);
                int vis = 4;
                int start = std::max(0, std::min(detail_ep_idx - 1, static_cast<int>(sea.episodes.size()) - vis));
                for (int i = 0; i < vis && (start + i) < static_cast<int>(sea.episodes.size()); ++i)
                {
                    int idx = start + i;
                    int ey = sy + 64 + i * 48;
                    bool ef = (detail_btn == 3 && idx == detail_ep_idx);
                    renderer.fill_round_rect(126, ey, 1656, 42, 10, ef ? t.accent : t.card);
                    if (ef) renderer.stroke_round_rect(126, ey, 1656, 42, 10, 2, hex_color(0xFFFFFF));
                    renderer.draw_text(148, ey + 10, sea.episodes[static_cast<std::size_t>(idx)].name, 19, ef ? hex_color(0xFFFFFF) : t.text, ef, 1610);
                }
            }
        }
        else
        {
            renderer.draw_text(126, 974, "[Up/Down/Left/Right] Navigate   •   [X] Select   •   [O] Back", 19, t.muted);
        }
    }

    void draw_person_modal(const ThemeColors &t)
    {
        renderer.fill_rect(0, 0, 1920, 1080, hex_color(0x000000, 225));
        renderer.fill_round_rect(90, 62, 1740, 956, 26, t.panel);
        renderer.stroke_round_rect(90, 62, 1740, 956, 26, 3, t.accent);

        // Portrait
        if (!person_info.photo_url.empty())
        {
            if (const Image *ph = renderer.get_remote_image(person_info.photo_url))
                renderer.blit_image(*ph, 138, 110, 320, 440, true);
            else
                renderer.fill_round_rect(138, 110, 320, 440, 16, hex_color(0x1E293B));
        }
        else
        {
            renderer.fill_round_rect(138, 110, 320, 440, 16, hex_color(0x1E293B));
        }

        renderer.draw_text(500, 112, person_info.name.empty() ? "Loading…" : person_info.name, 42, t.text, true, 1280);
        std::string pmeta = person_info.department;
        if (!person_info.birthday.empty()) pmeta += (pmeta.empty() ? "" : "  •  ") + std::string("Born: ") + person_info.birthday;
        if (!person_info.place_of_birth.empty()) pmeta += (pmeta.empty() ? "" : "  •  ") + person_info.place_of_birth;
        renderer.draw_text(500, 172, pmeta, 21, t.accent_bright, true, 1280);

        if (person_loading.load())
        {
            renderer.draw_spinner(1120, 330, 32, 6, anim_angle, t.accent_bright);
            renderer.draw_text(1120, 384, "Loading biography & filmography…", 22, t.muted, true, 0, Renderer::Align::Center);
        }
        else if (!person_info.biography.empty())
        {
            renderer.draw_text_wrapped(500, 224, 1280, 32, 9, person_info.biography, 20, t.muted);
        }
        else
        {
            renderer.draw_text(500, 240, "No biography available.", 21, t.muted);
        }

        // Known For horizontal strip (up to 5 cards)
        renderer.draw_text(138, 578, "Top Movies & Series  ([L/R] Select, [X] Open if in account, [O] Back)", 22, t.text, true);
        if (!person_info.known_for.empty())
        {
            int vis_k = 5;
            int tot_k = static_cast<int>(person_info.known_for.size());
            int start_k = std::max(0, std::min(person_film_idx - 2, tot_k - vis_k));
            int kw = 308, gap = 26;
            for (int k = 0; k < vis_k && (start_k + k) < tot_k; ++k)
            {
                int idx = start_k + k;
                const auto &kf = person_info.known_for[static_cast<std::size_t>(idx)];
                int kx = 138 + k * (kw + gap);
                int ky = 622;
                bool f = (idx == person_film_idx);
                renderer.fill_round_rect(kx, ky, kw, 360, 16, f ? t.card_hover : t.card);
                if (const Image *po = renderer.get_remote_image(kf.poster))
                    renderer.blit_image(*po, kx + 8, ky + 8, kw - 16, 268, true);
                else
                    renderer.fill_round_rect(kx + 8, ky + 8, kw - 16, 268, 12, hex_color(0x1E293B));

                if (!kf.id.empty())
                {
                    renderer.fill_round_rect(kx + 14, ky + 14, 134, 30, 8, hex_color(0x15803D, 235));
                    renderer.draw_text(kx + 81, ky + 20, "✓ In Account", 15, hex_color(0xFFFFFF), true, 0, Renderer::Align::Center);
                }
                if (f) renderer.stroke_round_rect(kx, ky, kw, 360, 16, 4, t.accent_bright);
                renderer.draw_text(kx + 12, ky + 286, kf.name, 18, f ? hex_color(0xFFFFFF) : t.text, true, kw - 24);
                std::string sub = kf.kind + (kf.year.empty() ? "" : (" • " + kf.year)) + (kf.rating.empty() ? "" : (" • ★ " + kf.rating));
                renderer.draw_text(kx + 12, ky + 318, sub, 15, t.muted, false, kw - 24);
            }
        }
    }

    void draw_accounts(const ThemeColors &t)
    {
        renderer.draw_text(290, 116, "IPTV Accounts", 36, t.text, true);
        renderer.draw_text(290, 162, "Use [L/R] to select action, [X] to execute, [Sq] to add via Phone QR", 19, t.muted);

        if (config.accounts.empty())
        {
            renderer.fill_round_rect(290, 220, 1590, 140, 18, t.card);
            renderer.draw_text(1085, 276, "No accounts yet. Press [Sq] or open QR Add to send one from your phone.", 24, t.muted, true, 0, Renderer::Align::Center);
            return;
        }

        const char *btn_lbls[5] = {"Set Active", "Test", "▲ Up", "▼ Down", "Delete"};
        for (int i = 0; i < static_cast<int>(config.accounts.size()) && i < 6; ++i)
        {
            const auto &a = config.accounts[static_cast<std::size_t>(i)];
            int cy = 220 + i * 136;
            bool is_act = (i == config.active_account_idx);
            bool row_f = (!focus_sidebar && i == acc_sel);
            renderer.fill_round_rect(290, cy, 1590, 120, 16, row_f ? t.card_hover : t.card);
            renderer.stroke_round_rect(290, cy, 1590, 120, 16, row_f ? 3 : 1, is_act ? t.accent_bright : t.border);
            std::string title = "#" + std::to_string(i + 1) + "  " + a.name + (is_act ? "  ✓ ACTIVE" : "");
            renderer.draw_text(318, cy + 16, title, 24, is_act ? t.accent_bright : t.text, true, 880);
            std::string sub = a.type + "  •  " + a.host + (a.mac.empty() ? "" : ("  •  " + a.mac));
            renderer.draw_text(318, cy + 52, sub, 17, t.muted, false, 1000);
            if (!a.last_status.empty())
                renderer.draw_text(318, cy + 82, a.last_status, 17, a.last_status[0] == '\xe2' ? t.ok : t.danger, true, 800);

            for (int b = 0; b < 5; ++b)
            {
                int bx = 1120 + b * 148;
                bool bf = (row_f && acc_btn == b);
                std::uint32_t bg = (b == 4) ? (bf ? t.danger : hex_color(0x3A1A20)) : (bf ? t.accent : hex_color(0x1E293B));
                renderer.fill_round_rect(bx, cy + 36, 138, 48, 10, bg);
                if (bf) renderer.stroke_round_rect(bx, cy + 36, 138, 48, 10, 2, hex_color(0xFFFFFF));
                renderer.draw_text(bx + 69, cy + 49, btn_lbls[b], 17, hex_color(0xFFFFFF), true, 0, Renderer::Align::Center);
            }
        }
    }

    void draw_settings(const ThemeColors &t)
    {
        renderer.draw_text(290, 116, "Settings", 36, t.text, true);
        std::string ua_lbl = ua_presets()[static_cast<std::size_t>(config.ua_index)].label;
        auto fmt_step = [](int s) {
            return (s >= 60) ? (std::to_string(s / 60) + " min") : (std::to_string(s) + " sec");
        };
        struct Row { std::string label; std::string val; };
        Row rows[10] = {
            {"Theme Color", config.theme},
            {"Stream Format", config.stream_format == "ts" ? "MPEG-TS (.ts)" : "HLS (.m3u8)"},
            {"Buffer / Cache Size", config.buffer_mode},
            {"User-Agent Preset", ua_lbl},
            {"Fast Jump Step", fmt_step(config.seek_step_sec)},
            {"Subtitle Language", config.subdl_lang},
            {"Subtitle Color", config.sub_color},
            {"Subtitle Font Size", std::to_string(config.sub_font_size) + " px"},
            {"Set TMDB / SubDL Keys via QR", "Open Phone Pairing"},
            {"Support / Donate (QR)", "InstaPay • PayPal • WhatsApp"},
        };
        for (int i = 0; i < 10; ++i)
        {
            int ry = 172 + i * 74;
            bool focused = (!focus_sidebar && i == set_idx);
            renderer.fill_round_rect(290, ry, 1590, 64, 12, focused ? t.card_hover : t.card);
            if (focused) renderer.stroke_round_rect(290, ry, 1590, 64, 12, 3, t.accent_bright);
            renderer.draw_text(328, ry + 18, rows[i].label, 22, t.text, true);
            renderer.draw_text(1840, ry + 18, rows[i].val, 22, t.accent_bright, true, 0, Renderer::Align::Right);
        }
        renderer.draw_text(290, 965, "Press [Left/Right] or [X] to change setting", 19, t.muted);
    }

    void draw_qr_modal(const ThemeColors &t)
    {
        renderer.fill_rect(0, 0, 1920, 1080, hex_color(0x000000, 210));
        renderer.fill_round_rect(360, 160, 1200, 760, 24, t.panel);
        renderer.stroke_round_rect(360, 160, 1200, 760, 24, 3, t.accent);
        renderer.draw_text(960, 210, qr_keys_tab ? "Set API Keys via Phone QR" : "Add IPTV Account via Phone QR", 36, t.text, true, 0, Renderer::Align::Center);
        renderer.draw_qr(440, 290, 380, qr_portal);
        renderer.draw_text(880, 320, "1. Connect phone to same Wi-Fi", 26, t.text, true);
        renderer.draw_text(880, 376, "2. Scan QR or open:", 24, t.muted);
        renderer.draw_text(880, 422, portal_url, 28, t.accent_bright, true, 620);
        renderer.draw_text(880, 496, "Waiting for submission from phone…", 22, t.ok, true);
        renderer.draw_text(880, 620, "Press [O] to close", 22, t.muted);
    }

    static constexpr const char *kOskRows[4][10] = {
        {"1", "2", "3", "4", "5", "6", "7", "8", "9", "0"},
        {"Q", "W", "E", "R", "T", "Y", "U", "I", "O", "P"},
        {"A", "S", "D", "F", "G", "H", "J", "K", "L", "-"},
        {"Z", "X", "C", "V", "B", "N", "M", ".", "'", ":"},
    };

    void draw_search_modal(const ThemeColors &t)
    {
        renderer.fill_rect(0, 0, 1920, 1080, hex_color(0x000000, 220));
        renderer.fill_round_rect(260, 110, 1400, 860, 26, t.panel);
        renderer.stroke_round_rect(260, 110, 1400, 860, 26, 3, t.accent);

        renderer.draw_text(960, 146, "Search IPTV Catalog", 36, t.text, true, 0, Renderer::Align::Center);

        // Scope selector pills
        static const char *kScopes[4] = {"All", "Live TV", "Movies", "Series"};
        for (int i = 0; i < 4; ++i)
        {
            int sx = 460 + i * 260;
            bool act = (search_scope == i);
            renderer.fill_round_rect(sx, 206, 220, 46, 23, act ? t.accent : t.card);
            if (act) renderer.stroke_round_rect(sx, 206, 220, 46, 23, 2, hex_color(0xFFFFFF));
            renderer.draw_text(sx + 110, 217, kScopes[i], 20, act ? hex_color(0xFFFFFF) : t.muted, true, 0, Renderer::Align::Center);
        }

        // Input box
        renderer.fill_round_rect(340, 274, 1240, 74, 14, hex_color(0x0A0F18));
        renderer.stroke_round_rect(340, 274, 1240, 74, 14, 2, t.accent_bright);
        std::string shown = search_query.empty() ? "Type movie, series or channel name…" : (search_query + "_");
        renderer.draw_text(370, 294, shown, 28, search_query.empty() ? t.muted : t.text, !search_query.empty(), 1180);

        // 4 x 10 OSK grid
        for (int r = 0; r < 4; ++r)
        {
            for (int c = 0; c < 10; ++c)
            {
                int kx = 340 + c * 126;
                int ky = 382 + r * 92;
                bool f = (osk_row == r && osk_col == c);
                renderer.fill_round_rect(kx, ky, 108, 74, 12, f ? t.accent : t.card);
                if (f) renderer.stroke_round_rect(kx, ky, 108, 74, 12, 3, hex_color(0xFFFFFF));
                renderer.draw_text(kx + 54, ky + 20, kOskRows[r][c], 28, f ? hex_color(0xFFFFFF) : t.text, true, 0, Renderer::Align::Center);
            }
        }

        // Row 4: 4 wide action buttons
        static const char *kActions[4] = {"SPACE", "BACKSPACE", "CLEAR", "SEARCH"};
        for (int c = 0; c < 4; ++c)
        {
            int ax = 340 + c * 316;
            int ay = 762;
            bool f = (osk_row == 4 && osk_col == c);
            std::uint32_t bg = (c == 3) ? (f ? hex_color(0x16A34A) : t.accent) : (f ? t.accent : t.card_hover);
            renderer.fill_round_rect(ax, ay, 292, 74, 14, bg);
            if (f) renderer.stroke_round_rect(ax, ay, 292, 74, 14, 3, hex_color(0xFFFFFF));
            renderer.draw_text(ax + 146, ay + 23, kActions[c], 22, hex_color(0xFFFFFF), true, 0, Renderer::Align::Center);
        }

        renderer.draw_text(960, 882, "[X] Type/OK   [Sq] Space   [Tri] Delete   [L1/R1] Scope   [R2/Options] Search   [O] Close",
                           19, t.muted, true, 0, Renderer::Align::Center);
    }

    void draw_exit_modal(const ThemeColors &t)
    {
        renderer.fill_rect(0, 0, 1920, 1080, hex_color(0x000000, 210));
        renderer.fill_round_rect(560, 340, 800, 380, 24, t.panel);
        renderer.stroke_round_rect(560, 340, 800, 380, 24, 3, t.accent);
        renderer.draw_text(960, 396, "Exit LukaTV?", 40, t.text, true, 0, Renderer::Align::Center);
        renderer.draw_text(960, 462, "Press [X] to exit cleanly or [O] to stay in LukaTV.", 22, t.muted, false, 720, Renderer::Align::Center);

        bool cancel_f = (exit_btn == 0);
        bool exit_f = (exit_btn == 1);
        renderer.fill_round_rect(640, 560, 290, 74, 14, cancel_f ? t.accent : t.card_hover);
        if (cancel_f) renderer.stroke_round_rect(640, 560, 290, 74, 14, 3, hex_color(0xFFFFFF));
        renderer.draw_text(785, 581, "[O]  Cancel", 24, hex_color(0xFFFFFF), true, 0, Renderer::Align::Center);

        renderer.fill_round_rect(990, 560, 290, 74, 14, exit_f ? t.danger : t.card_hover);
        if (exit_f) renderer.stroke_round_rect(990, 560, 290, 74, 14, 3, hex_color(0xFFFFFF));
        renderer.draw_text(1135, 581, "Exit App", 24, hex_color(0xFFFFFF), true, 0, Renderer::Align::Center);
    }

    void draw_player_overlay(const ThemeColors &t)
    {
        renderer.clear(hex_color(0x000000));
        if (player.copy_video_frame(video_frame, video_fw, video_fh) && !video_frame.empty())
        {
            float ar = static_cast<float>(video_fw) / static_cast<float>(video_fh);
            int dw = 1920, dh = 1080;
            if (ar > 16.0f / 9.0f) dh = std::max(2, static_cast<int>(1920.0f / ar));
            else dw = std::max(2, static_cast<int>(1080.0f * ar));
            renderer.blit_rgba_frame(video_frame.data(), video_fw, video_fh, (1920 - dw) / 2, (1080 - dh) / 2, dw, dh);
        }

        PlayerInfo pi = player.info();

        // Active SubDL subtitle cue (with sync, custom color, size, position & live preview)
        std::string cue;
        if (!sub_cues.empty())
            cue = active_subtitle_text(sub_cues, pi.cur_sec + config.sub_sync_sec);
        if (cue.empty() && mode == ViewMode::SubModal)
            cue = "Sample Subtitle Preview — LukaTV PS5 (Live)";
        if (!cue.empty())
        {
            std::uint32_t scol = parse_hex_rgb(config.sub_color, hex_color(0xFFFFFF));
            int sy = std::clamp((1080 * config.sub_pos_y) / 100 - config.sub_font_size, 640, 1020);
            if (infobar_visible && mode == ViewMode::Player && sy > 730) sy = 730;
            int tw = std::min(1680, renderer.measure_text(cue, config.sub_font_size, true) + 44);
            renderer.fill_round_rect(960 - tw / 2, sy - 8, tw, config.sub_font_size + 22, 12, hex_color(0x000000, 185));
            renderer.draw_text(960, sy, cue, config.sub_font_size, scol, true, 1640, Renderer::Align::Center);
        }

        // Buffering / Error pill
        if (pi.buffering || pi.error)
        {
            renderer.fill_round_rect(720, 440, 480, 180, 20, hex_color(0x0B111A, 225));
            renderer.stroke_round_rect(720, 440, 480, 180, 20, 2, pi.error ? t.danger : t.accent_bright);
            if (!pi.error)
            {
                renderer.draw_spinner(960, 496, 30, 6, anim_angle, t.accent_bright);
                renderer.draw_text(960, 542, std::to_string(pi.buffer_pct) + "%  " + pi.status_msg, 22, t.text, true, 440, Renderer::Align::Center);
            }
            else
            {
                renderer.draw_text(960, 492, pi.error_msg, 21, t.danger, true, 440, Renderer::Align::Center);
                renderer.draw_text(960, 542, "[Sq] Retry HLS/TS   •   [O] Back", 19, t.muted, true, 440, Renderer::Align::Center);
            }
        }

        // Upgraded Capsule Infobar with locked poster, lit/pale pills, knob scrub bar & R3 FF/RW
        if (infobar_visible || rstick_scrubbing)
        {
            renderer.fill_round_rect(48, 828, 1824, 204, 28, hex_color(0x0B121E, 238));
            renderer.stroke_round_rect(48, 828, 1824, 204, 28, 2, t.accent);

            // Locked poster overlapping top edge of capsule
            renderer.fill_round_rect(70, 786, 142, 208, 16, hex_color(0x0F172A));
            if (const Image *po = renderer.get_remote_image(playing_item.poster))
                renderer.blit_image(*po, 74, 790, 134, 200, true);
            renderer.stroke_round_rect(70, 786, 142, 208, 16, 2, t.accent_bright);

            // Title & playback state
            renderer.draw_text(234, 850, playing_item.name, 30, t.text, true, 1020);
            std::string pstate = rstick_scrubbing
                ? (scrub_dir > 0 ? "⏩ Fast Forward" : "⏪ Fast Rewind")
                : (pi.paused ? "⏸ Paused" : "▶ Playing");
            std::uint32_t st_col = rstick_scrubbing ? t.accent_bright : (pi.paused ? hex_color(0xFACC15) : t.ok);
            renderer.draw_text(234, 890, pstate, 18, st_col, true);

            // Lit / Pale status pills
            auto draw_pill = [&](int px, int py, int pw, const char *lbl, bool lit, std::uint32_t lit_bg) {
                std::uint32_t bg = lit ? lit_bg : hex_color(0x1E293B, 150);
                std::uint32_t fg = lit ? hex_color(0xFFFFFF) : hex_color(0x64748B);
                renderer.fill_round_rect(px, py, pw, 34, 17, bg);
                if (lit) renderer.stroke_round_rect(px, py, pw, 34, 17, 1, hex_color(0xFFFFFF, 120));
                renderer.draw_text(px + pw / 2, py + 7, lbl, 15, fg, true, 0, Renderer::Align::Center);
            };
            const char *res_lbl = (pi.video_h >= 2000) ? "4K" : (pi.video_h >= 1000) ? "1080p" : (pi.video_h >= 700) ? "720p" : "SD";
            draw_pill(1290, 854, 84, res_lbl, pi.video_h >= 700, t.accent);
            draw_pill(1386, 854, 126, "DOLBY 5.1", pi.audio_channels >= 6, hex_color(0x7C3AED));
            draw_pill(1524, 854, 78, playing_fmt == "ts" ? "TS" : "HLS", true, t.accent);
            draw_pill(1614, 854, 78, "SUB", !sub_cues.empty(), hex_color(0x16A34A));
            draw_pill(1704, 854, 88, "MUTE", player.is_muted(), t.danger);

            // Progress bar with scrub knob
            double shown_sec = rstick_scrubbing ? scrub_sec : pi.cur_sec;
            int bar_x = 234, bar_y = 934, bar_w = 1600, bar_h = 12;
            renderer.fill_round_rect(bar_x, bar_y, bar_w, bar_h, 6, hex_color(0x283447));
            if (playing_item.kind != "LIVE" && pi.dur_sec > 0.0)
            {
                float frac = std::clamp(static_cast<float>(shown_sec / pi.dur_sec), 0.0f, 1.0f);
                int fill_w = std::max(0, static_cast<int>(bar_w * frac));
                renderer.fill_round_rect(bar_x, bar_y, fill_w, bar_h, 6, t.accent_bright);
                int kx = bar_x + fill_w;
                int ky = bar_y + bar_h / 2;
                int kr = rstick_scrubbing ? 15 : 11;
                renderer.fill_round_rect(kx - kr, ky - kr, kr * 2, kr * 2, kr, hex_color(0xFFFFFF));
                renderer.stroke_round_rect(kx - kr, ky - kr, kr * 2, kr * 2, kr, 3, t.accent_bright);

                if (rstick_scrubbing)
                {
                    double delta = scrub_sec - pi.cur_sec;
                    std::string arrow = (delta >= 0.0) ? "⏩ +" : "⏪ -";
                    std::string tip = arrow + fmt_time(std::abs(delta)) + "  →  " + fmt_time(scrub_sec);
                    int tx = std::clamp(kx, 340, 1720);
                    renderer.fill_round_rect(tx - 130, bar_y - 54, 260, 38, 19, hex_color(0x0D1420, 240));
                    renderer.stroke_round_rect(tx - 130, bar_y - 54, 260, 38, 19, 2, t.accent_bright);
                    renderer.draw_text(tx, bar_y - 44, tip, 18, t.text, true, 0, Renderer::Align::Center);
                }
            }
            else if (playing_item.kind == "LIVE")
            {
                renderer.fill_round_rect(bar_x, bar_y, bar_w, bar_h, 6, hex_color(0xDC2626, 200));
            }

            std::string tstr = (playing_item.kind == "LIVE")
                ? "• LIVE"
                : (fmt_time(shown_sec) + " / " + fmt_time(pi.dur_sec));
            renderer.draw_text(234, 964, tstr, 22, t.text, true);

            std::string legend = playing_item.kind == "LIVE"
                ? "[X] Pause  [O] Hide/Stop  [L1/R1] CH-/+  [D-Up] SubDL  [Sq] HLS/TS  [Tri] Mute"
                : "[R-Stick ◄/►] FF/RW  [L2/R2] ±Step  [D-Up] SubDL/Style  [Sq] HLS/TS  [O] Hide/Stop";
            renderer.draw_text(1834, 968, legend, 17, t.muted, true, 0, Renderer::Align::Right);
        }
    }

    void draw_sub_modal(const ThemeColors &t)
    {
        renderer.fill_round_rect(260, 52, 1400, 620, 24, hex_color(0x0B111C, 242));
        renderer.stroke_round_rect(260, 52, 1400, 620, 24, 3, t.accent);

        // Tabs
        const char *tabs[2] = {"[L1]  Download SubDL", "[R1]  Style & Sync (Live Preview)"};
        for (int i = 0; i < 2; ++i)
        {
            int tx = 310 + i * 660;
            bool act = (sub_tab == i);
            renderer.fill_round_rect(tx, 78, 620, 50, 14, act ? t.accent : t.card);
            if (act) renderer.stroke_round_rect(tx, 78, 620, 50, 14, 2, hex_color(0xFFFFFF));
            renderer.draw_text(tx + 310, 91, tabs[i], 21, act ? hex_color(0xFFFFFF) : t.muted, true, 0, Renderer::Align::Center);
        }

        if (sub_tab == 0)
        {
            std::string hdr = playing_item.name + "  •  Lang: " + config.subdl_lang;
            if (!sub_status_msg.empty()) hdr += "  •  " + sub_status_msg;
            renderer.draw_text(310, 148, hdr, 19, t.accent_bright, true, 1280);

            if (sub_busy.load())
            {
                renderer.draw_spinner(960, 360, 34, 7, anim_angle, t.accent_bright);
            }
            else if (sub_results.empty())
            {
                std::string empty = config.subdl_api_key.empty()
                    ? "Set your SubDL API key in Settings → Set TMDB / SubDL Keys via QR."
                    : "No subtitles loaded yet. Press [Sq] to search SubDL.";
                renderer.draw_text(960, 340, empty, 22, t.muted, true, 1200, Renderer::Align::Center);
            }
            else
            {
                int vis = 8;
                int start = std::max(0, std::min(sub_sel - 3, static_cast<int>(sub_results.size()) - vis));
                for (int k = 0; k < vis && (start + k) < static_cast<int>(sub_results.size()); ++k)
                {
                    int idx = start + k;
                    int ry = 190 + k * 52;
                    bool f = (idx == sub_sel);
                    const auto &sr = sub_results[static_cast<std::size_t>(idx)];
                    renderer.fill_round_rect(310, ry, 1300, 44, 10, f ? t.accent : t.card);
                    if (f) renderer.stroke_round_rect(310, ry, 1300, 44, 10, 2, hex_color(0xFFFFFF));
                    renderer.draw_text(330, ry + 11, sr.name, 19, f ? hex_color(0xFFFFFF) : t.text, f, 1140);
                    renderer.draw_text(1590, ry + 11, sr.lang, 17, f ? hex_color(0xFFFFFF) : t.accent_bright, true, 0, Renderer::Align::Right);
                }
            }
            renderer.draw_text(960, 628, "[X] Download & Load   [Sq] Search Again   [Tri] Disable Sub   [L1/R1] Switch Tab   [O] Close",
                               18, t.muted, true, 0, Renderer::Align::Center);
        }
        else
        {
            char sync_buf[32];
            std::snprintf(sync_buf, sizeof(sync_buf), "%+.1f s", config.sub_sync_sec);
            struct SRow { std::string label; std::string val; bool swatch; };
            SRow rows[6] = {
                {"Subtitle Color", config.sub_color, true},
                {"Font Size", std::to_string(config.sub_font_size) + " px", false},
                {"Vertical Position", std::to_string(config.sub_pos_y) + "% from top", false},
                {"Timing Sync Offset", sync_buf, false},
                {"SubDL Language", config.subdl_lang, false},
                {"Active Subtitle", sub_cues.empty() ? "None (Click [X] to stay off)" : (sub_loaded_name + "  ([X] Disable)"), false},
            };
            for (int i = 0; i < 6; ++i)
            {
                int ry = 172 + i * 70;
                bool f = (i == sub_style_idx);
                renderer.fill_round_rect(310, ry, 1300, 58, 12, f ? t.card_hover : t.card);
                if (f) renderer.stroke_round_rect(310, ry, 1300, 58, 12, 3, t.accent_bright);
                renderer.draw_text(336, ry + 16, rows[i].label, 22, t.text, true);
                if (rows[i].swatch)
                {
                    std::uint32_t sc = parse_hex_rgb(config.sub_color, hex_color(0xFFFFFF));
                    renderer.fill_round_rect(1440, ry + 14, 48, 30, 8, sc);
                    renderer.stroke_round_rect(1440, ry + 14, 48, 30, 8, 1, hex_color(0xFFFFFF));
                }
                renderer.draw_text(1584, ry + 16, rows[i].val, 21, t.accent_bright, true, 760, Renderer::Align::Right);
            }
            renderer.draw_text(960, 628, "[Left/Right] Adjust   [Sq] Reset Sync to 0.0s   [L1/R1] Switch Tab   [O] Close",
                               18, t.muted, true, 0, Renderer::Align::Center);
        }
    }

    void handle_input(std::uint32_t btn)
    {
        if (btn == 0) return;

        // Player mode
        if (mode == ViewMode::Player)
        {
            if (has_btn(btn, PadBtn::Circle))
            {
                if (infobar_visible && !rstick_scrubbing) infobar_visible = false;
                else stop_playback();
                return;
            }
            if (has_btn(btn, PadBtn::Down))
            {
                infobar_visible = !infobar_visible;
                if (infobar_visible) infobar_hide_ms = ps5::Platform::monotonic_ms() + 5500;
                return;
            }
            if (has_btn(btn, PadBtn::Up) || has_btn(btn, PadBtn::TouchPad))
            {
                mode = ViewMode::SubModal;
                if (sub_tab == 0 && sub_results.empty() && !config.subdl_api_key.empty())
                    start_subdl_search();
                return;
            }
            infobar_visible = true;
            infobar_hide_ms = ps5::Platform::monotonic_ms() + 5000;
            if (has_btn(btn, PadBtn::Cross)) player.toggle_pause();
            else if (has_btn(btn, PadBtn::Triangle)) player.toggle_mute();
            else if (has_btn(btn, PadBtn::Square))
            {
                std::string next = (playing_fmt == "ts") ? "m3u8" : "ts";
                toast("Switching to " + (next == "ts" ? std::string("TS") : std::string("HLS")) + "…");
                start_playback(playing_item, next);
            }
            else if (has_btn(btn, PadBtn::L1)) { if (playing_item.kind == "LIVE") zap_live(-1); }
            else if (has_btn(btn, PadBtn::R1)) { if (playing_item.kind == "LIVE") zap_live(1); }
            else if (has_btn(btn, PadBtn::L2) || has_btn(btn, PadBtn::Left)) player.seek_relative(-static_cast<double>(config.seek_step_sec));
            else if (has_btn(btn, PadBtn::R2) || has_btn(btn, PadBtn::Right)) player.seek_relative(static_cast<double>(config.seek_step_sec));
            else if (has_btn(btn, PadBtn::Options)) infobar_visible = !infobar_visible;
            return;
        }

        // SubDL & Subtitle Style modal
        if (mode == ViewMode::SubModal)
        {
            if (has_btn(btn, PadBtn::Circle))
            {
                mode = ViewMode::Player;
                infobar_visible = true;
                infobar_hide_ms = ps5::Platform::monotonic_ms() + 5000;
                return;
            }
            if (has_btn(btn, PadBtn::L1)) { sub_tab = 0; return; }
            if (has_btn(btn, PadBtn::R1)) { sub_tab = 1; return; }
            if (sub_tab == 0)
            {
                if (has_btn(btn, PadBtn::Up) && sub_sel > 0) --sub_sel;
                else if (has_btn(btn, PadBtn::Down) && sub_sel + 1 < static_cast<int>(sub_results.size())) ++sub_sel;
                else if (has_btn(btn, PadBtn::Square)) start_subdl_search();
                else if (has_btn(btn, PadBtn::Triangle))
                {
                    sub_cues.clear();
                    sub_loaded_name.clear();
                    toast("Subtitles disabled");
                }
                else if (has_btn(btn, PadBtn::Cross) && !sub_results.empty())
                {
                    start_subdl_download(sub_results[static_cast<std::size_t>(sub_sel)]);
                }
            }
            else
            {
                static const char *kSubColors[6] = {"#FFFFFF", "#FACC15", "#22D3EE", "#4ADE80", "#FB923C", "#F472B6"};
                static const char *kSubLangs[6] = {"EN", "AR", "FR", "ES", "DE", "TR"};
                if (has_btn(btn, PadBtn::Up) && sub_style_idx > 0) --sub_style_idx;
                else if (has_btn(btn, PadBtn::Down) && sub_style_idx < 5) ++sub_style_idx;
                else if (has_btn(btn, PadBtn::Square))
                {
                    config.sub_sync_sec = 0.0;
                    config.save();
                    toast("Subtitle sync reset to 0.0s");
                }
                else if (has_btn(btn, PadBtn::Left) || has_btn(btn, PadBtn::Right) || has_btn(btn, PadBtn::Cross))
                {
                    int dir = has_btn(btn, PadBtn::Left) ? -1 : 1;
                    if (sub_style_idx == 0)
                    {
                        int cur = 0;
                        for (int i = 0; i < 6; ++i) if (config.sub_color == kSubColors[i]) cur = i;
                        config.sub_color = kSubColors[(cur + dir + 6) % 6];
                    }
                    else if (sub_style_idx == 1)
                        config.sub_font_size = std::clamp(config.sub_font_size + dir * 4, 22, 58);
                    else if (sub_style_idx == 2)
                        config.sub_pos_y = std::clamp(config.sub_pos_y + dir * 2, 64, 96);
                    else if (sub_style_idx == 3)
                        config.sub_sync_sec = std::clamp(std::round((config.sub_sync_sec + dir * 0.5) * 10.0) / 10.0, -30.0, 30.0);
                    else if (sub_style_idx == 4)
                    {
                        int cur = 0;
                        for (int i = 0; i < 6; ++i) if (config.subdl_lang == kSubLangs[i]) cur = i;
                        config.subdl_lang = kSubLangs[(cur + dir + 6) % 6];
                    }
                    else if (sub_style_idx == 5 && has_btn(btn, PadBtn::Cross))
                    {
                        sub_cues.clear();
                        sub_loaded_name.clear();
                        toast("Subtitles disabled");
                    }
                    config.save();
                }
            }
            return;
        }

        // Person bio modal
        if (mode == ViewMode::PersonModal)
        {
            if (has_btn(btn, PadBtn::Circle)) { mode = ViewMode::Details; return; }
            int kn = static_cast<int>(person_info.known_for.size());
            if (has_btn(btn, PadBtn::Left) && person_film_idx > 0) --person_film_idx;
            else if (has_btn(btn, PadBtn::Right) && person_film_idx + 1 < kn) ++person_film_idx;
            else if (has_btn(btn, PadBtn::Cross) && kn > 0)
            {
                const auto &kf = person_info.known_for[static_cast<std::size_t>(person_film_idx)];
                if (!kf.id.empty()) start_open_details(kf);
                else toast("Not found in your IPTV account");
            }
            return;
        }

        // QR / Donation modals
        if (mode == ViewMode::QrModal)
        {
            if (has_btn(btn, PadBtn::Circle)) mode = ViewMode::Main;
            return;
        }
        if (mode == ViewMode::PaymentModal)
        {
            if (has_btn(btn, PadBtn::Circle) || has_btn(btn, PadBtn::Cross)) mode = ViewMode::Main;
            return;
        }
        if (mode == ViewMode::ExitModal)
        {
            if (has_btn(btn, PadBtn::Circle)) { mode = ViewMode::Main; return; }
            if (has_btn(btn, PadBtn::Left)) exit_btn = 0;
            else if (has_btn(btn, PadBtn::Right)) exit_btn = 1;
            else if (has_btn(btn, PadBtn::Cross))
            {
                if (exit_btn == 1) perform_clean_exit();
                else mode = ViewMode::Main;
            }
            return;
        }
        if (mode == ViewMode::SearchModal)
        {
            if (has_btn(btn, PadBtn::Circle)) { mode = ViewMode::Main; return; }
            if (has_btn(btn, PadBtn::L1)) search_scope = (search_scope + 3) % 4;
            else if (has_btn(btn, PadBtn::R1)) search_scope = (search_scope + 1) % 4;
            else if (has_btn(btn, PadBtn::R2) || has_btn(btn, PadBtn::Options)) { start_search(search_query, search_scope); return; }
            else if (has_btn(btn, PadBtn::Square)) { if (search_query.size() < 48) search_query.push_back(' '); }
            else if (has_btn(btn, PadBtn::Triangle)) { if (!search_query.empty()) search_query.pop_back(); }
            else if (has_btn(btn, PadBtn::Up))
            {
                if (osk_row > 0)
                {
                    if (osk_row == 4) osk_col = std::min(9, osk_col * 3);
                    --osk_row;
                }
            }
            else if (has_btn(btn, PadBtn::Down))
            {
                if (osk_row < 4)
                {
                    ++osk_row;
                    if (osk_row == 4) osk_col = std::min(3, osk_col / 3);
                }
            }
            else if (has_btn(btn, PadBtn::Left))
            {
                if (osk_col > 0) --osk_col;
            }
            else if (has_btn(btn, PadBtn::Right))
            {
                int max_c = (osk_row == 4) ? 3 : 9;
                if (osk_col < max_c) ++osk_col;
            }
            else if (has_btn(btn, PadBtn::Cross))
            {
                if (osk_row < 4)
                {
                    if (search_query.size() < 48)
                        search_query += kOskRows[osk_row][osk_col];
                }
                else
                {
                    if (osk_col == 0) { if (search_query.size() < 48) search_query.push_back(' '); }
                    else if (osk_col == 1) { if (!search_query.empty()) search_query.pop_back(); }
                    else if (osk_col == 2) search_query.clear();
                    else if (osk_col == 3) start_search(search_query, search_scope);
                }
            }
            return;
        }

        // Details modal (0=Play, 1=Fav, 2=Cast strip, 3=Seasons/Eps)
        if (mode == ViewMode::Details)
        {
            if (has_btn(btn, PadBtn::Circle)) { mode = ViewMode::Main; return; }
            if (has_btn(btn, PadBtn::Left))
            {
                if (detail_btn < 2) detail_btn = std::max(0, detail_btn - 1);
                else if (detail_btn == 2 && detail_cast_idx > 0) --detail_cast_idx;
            }
            if (has_btn(btn, PadBtn::Right))
            {
                if (detail_btn < 2) detail_btn = std::min(1, detail_btn + 1);
                else if (detail_btn == 2 && detail_cast_idx + 1 < static_cast<int>(detail_meta.cast.size())) ++detail_cast_idx;
            }
            if (has_btn(btn, PadBtn::Down))
            {
                if (detail_btn < 2)
                {
                    if (!detail_meta.cast.empty()) { detail_btn = 2; }
                    else if (!detail_seasons.empty()) { detail_btn = 3; detail_ep_idx = 0; }
                }
                else if (detail_btn == 2 && !detail_seasons.empty())
                {
                    detail_btn = 3;
                    detail_ep_idx = 0;
                }
                else if (detail_btn == 3 && !detail_seasons.empty())
                {
                    int n = static_cast<int>(detail_seasons[static_cast<std::size_t>(detail_season_idx)].episodes.size());
                    if (detail_ep_idx + 1 < n) ++detail_ep_idx;
                }
            }
            if (has_btn(btn, PadBtn::Up))
            {
                if (detail_btn == 3 && detail_ep_idx > 0) --detail_ep_idx;
                else if (detail_btn == 3) detail_btn = detail_meta.cast.empty() ? 0 : 2;
                else if (detail_btn == 2) detail_btn = 0;
            }
            if (has_btn(btn, PadBtn::L1) && !detail_seasons.empty())
            {
                detail_season_idx = (detail_season_idx - 1 + static_cast<int>(detail_seasons.size())) % static_cast<int>(detail_seasons.size());
                detail_ep_idx = 0;
            }
            if (has_btn(btn, PadBtn::R1) && !detail_seasons.empty())
            {
                detail_season_idx = (detail_season_idx + 1) % static_cast<int>(detail_seasons.size());
                detail_ep_idx = 0;
            }
            if (has_btn(btn, PadBtn::Cross))
            {
                if (detail_btn == 0)
                {
                    if (detail_item.kind == "SERIES" && !detail_seasons.empty() &&
                        !detail_seasons[static_cast<std::size_t>(detail_season_idx)].episodes.empty())
                        start_playback(detail_seasons[static_cast<std::size_t>(detail_season_idx)].episodes[0]);
                    else
                        start_playback(detail_item);
                }
                else if (detail_btn == 1)
                {
                    config.toggle_fav(detail_item);
                    toast(config.is_fav(detail_item) ? "Added to Favorites" : "Removed from Favorites");
                }
                else if (detail_btn == 2 && detail_cast_idx >= 0 && detail_cast_idx < static_cast<int>(detail_meta.cast.size()))
                {
                    start_open_person(detail_meta.cast[static_cast<std::size_t>(detail_cast_idx)]);
                }
                else if (detail_btn == 3 && !detail_seasons.empty())
                {
                    const auto &eps = detail_seasons[static_cast<std::size_t>(detail_season_idx)].episodes;
                    if (detail_ep_idx >= 0 && detail_ep_idx < static_cast<int>(eps.size()))
                        start_playback(eps[static_cast<std::size_t>(detail_ep_idx)]);
                }
            }
            return;
        }

        // Global Search trigger from Main view
        if (has_btn(btn, PadBtn::Options))
        {
            open_search_modal();
            return;
        }

        // Quick section switching via L1/R1
        if (has_btn(btn, PadBtn::L1) || has_btn(btn, PadBtn::R1))
        {
            int cur = static_cast<int>(section);
            cur = has_btn(btn, PadBtn::R1) ? (cur + 1) % 9 : (cur + 8) % 9;
            activate_section(static_cast<Section>(cur));
            return;
        }

        // Sidebar navigation
        if (focus_sidebar)
        {
            if (has_btn(btn, PadBtn::Up)) sidebar_idx = (sidebar_idx + 8) % 9;
            else if (has_btn(btn, PadBtn::Down)) sidebar_idx = (sidebar_idx + 1) % 9;
            else if (has_btn(btn, PadBtn::Right) || has_btn(btn, PadBtn::Circle)) focus_sidebar = false;
            else if (has_btn(btn, PadBtn::Cross))
            {
                focus_sidebar = false;
                activate_section(static_cast<Section>(sidebar_idx));
            }
            return;
        }

        // Main content controls
        if (section == Section::Home)
        {
            if (has_btn(btn, PadBtn::Circle)) { exit_btn = 1; mode = ViewMode::ExitModal; return; }
            if (has_btn(btn, PadBtn::Left))
            {
                if (home_idx % 2 == 0) { focus_sidebar = true; sidebar_idx = 0; }
                else --home_idx;
            }
            else if (has_btn(btn, PadBtn::Right)) { if (home_idx % 2 == 0) ++home_idx; }
            else if (has_btn(btn, PadBtn::Up)) { if (home_idx >= 2) home_idx -= 2; }
            else if (has_btn(btn, PadBtn::Down)) { if (home_idx < 2) home_idx += 2; }
            else if (has_btn(btn, PadBtn::Square)) start_load_stats();
            else if (has_btn(btn, PadBtn::Triangle)) mode = ViewMode::PaymentModal;
            else if (has_btn(btn, PadBtn::Cross))
                activate_section(static_cast<Section>(1 + home_idx));
            return;
        }

        if (section == Section::Live || section == Section::Movies || section == Section::Series ||
            section == Section::Trending || section == Section::Search)
        {
            if (has_btn(btn, PadBtn::Circle)) { activate_section(Section::Home); return; }
            if (has_btn(btn, PadBtn::Square) && section == Section::Search) { open_search_modal(); return; }
            if (has_btn(btn, PadBtn::Triangle) && !items.empty() && browse_pane == 1)
            {
                auto &it = items[static_cast<std::size_t>(item_idx)];
                config.toggle_fav(it);
                toast(config.is_fav(it) ? "Added to Favorites" : "Removed from Favorites");
                return;
            }
            if (browse_pane == 0)
            {
                if (has_btn(btn, PadBtn::Left)) { focus_sidebar = true; sidebar_idx = static_cast<int>(section); }
                else if (has_btn(btn, PadBtn::Right)) browse_pane = 1;
                else if (has_btn(btn, PadBtn::Up) && cat_idx > 0) --cat_idx;
                else if (has_btn(btn, PadBtn::Down) && cat_idx + 1 < static_cast<int>(categories.size())) ++cat_idx;
                else if (has_btn(btn, PadBtn::Cross) && !categories.empty())
                    start_load_items(categories[static_cast<std::size_t>(cat_idx)].id, 1);
            }
            else
            {
                int n = static_cast<int>(items.size());
                if (browse_kind == "LIVE")
                {
                    if (has_btn(btn, PadBtn::Left)) browse_pane = 0;
                    else if (has_btn(btn, PadBtn::Up) && item_idx > 0) --item_idx;
                    else if (has_btn(btn, PadBtn::Down) && item_idx + 1 < n) ++item_idx;
                    else if (has_btn(btn, PadBtn::Cross) && n > 0) start_playback(items[static_cast<std::size_t>(item_idx)]);
                }
                else
                {
                    int cols = 5;
                    if (has_btn(btn, PadBtn::Left))
                    {
                        if (item_idx % cols == 0)
                        {
                            if (browse_kind == "TRENDING" || browse_kind == "SEARCH")
                            {
                                focus_sidebar = true;
                                sidebar_idx = static_cast<int>(section);
                            }
                            else browse_pane = 0;
                        }
                        else --item_idx;
                    }
                    else if (has_btn(btn, PadBtn::Right) && item_idx + 1 < n) ++item_idx;
                    else if (has_btn(btn, PadBtn::Up) && item_idx >= cols) item_idx -= cols;
                    else if (has_btn(btn, PadBtn::Down) && item_idx + cols < n) item_idx += cols;
                    else if (has_btn(btn, PadBtn::Cross) && n > 0)
                    {
                        const auto &chosen = items[static_cast<std::size_t>(item_idx)];
                        if (chosen.kind == "LIVE") start_playback(chosen);
                        else start_open_details(chosen);
                    }
                }
            }
            return;
        }

        if (section == Section::Accounts)
        {
            if (has_btn(btn, PadBtn::Circle)) { activate_section(Section::Home); return; }
            if (has_btn(btn, PadBtn::Square)) { open_qr_modal(false); return; }
            if (config.accounts.empty())
            {
                if (has_btn(btn, PadBtn::Left)) focus_sidebar = true;
                return;
            }
            int n = static_cast<int>(config.accounts.size());
            if (has_btn(btn, PadBtn::Up) && acc_sel > 0) --acc_sel;
            else if (has_btn(btn, PadBtn::Down) && acc_sel + 1 < n) ++acc_sel;
            else if (has_btn(btn, PadBtn::Left))
            {
                if (acc_btn == 0) focus_sidebar = true;
                else --acc_btn;
            }
            else if (has_btn(btn, PadBtn::Right) && acc_btn < 4) ++acc_btn;
            else if (has_btn(btn, PadBtn::Cross))
            {
                if (acc_btn == 0)
                {
                    config.active_account_idx = acc_sel;
                    config.save();
                    active_acc_id.clear();
                    toast("Account activated");
                }
                else if (acc_btn == 1)
                {
                    Account a = config.accounts[static_cast<std::size_t>(acc_sel)];
                    std::string fmt = config.stream_format, ua = config.current_ua();
                    int idx = acc_sel;
                    status_text = "Testing account…";
                    std::thread([this, a, fmt, ua, idx]() {
                        IptvClient cl(a, fmt, ua);
                        AuthResult r = cl.authenticate();
                        std::lock_guard<std::mutex> lk(async_mutex);
                        auth_acc_idx = idx;
                        auth_pending = r;
                        auth_ready = true;
                    }).detach();
                }
                else if (acc_btn == 2 && acc_sel > 0)
                {
                    std::swap(config.accounts[static_cast<std::size_t>(acc_sel)], config.accounts[static_cast<std::size_t>(acc_sel - 1)]);
                    --acc_sel;
                    config.save();
                }
                else if (acc_btn == 3 && acc_sel + 1 < n)
                {
                    std::swap(config.accounts[static_cast<std::size_t>(acc_sel)], config.accounts[static_cast<std::size_t>(acc_sel + 1)]);
                    ++acc_sel;
                    config.save();
                }
                else if (acc_btn == 4)
                {
                    config.accounts.erase(config.accounts.begin() + acc_sel);
                    if (acc_sel >= static_cast<int>(config.accounts.size())) acc_sel = std::max(0, static_cast<int>(config.accounts.size()) - 1);
                    config.save();
                    active_acc_id.clear();
                    toast("Account deleted");
                }
            }
            return;
        }

        if (section == Section::Settings)
        {
            if (has_btn(btn, PadBtn::Circle)) { activate_section(Section::Home); return; }
            if (has_btn(btn, PadBtn::Left)) { focus_sidebar = true; sidebar_idx = 8; return; }
            if (has_btn(btn, PadBtn::Up) && set_idx > 0) --set_idx;
            else if (has_btn(btn, PadBtn::Down) && set_idx < 9) ++set_idx;
            else if (has_btn(btn, PadBtn::Cross) || has_btn(btn, PadBtn::Right))
            {
                if (set_idx == 0)
                {
                    static const char *th[4] = {"cyan", "green", "orange", "purple"};
                    int cur = 0;
                    for (int i = 0; i < 4; ++i) if (config.theme == th[i]) cur = i;
                    config.theme = th[(cur + 1) % 4];
                }
                else if (set_idx == 1) config.stream_format = (config.stream_format == "ts") ? "m3u8" : "ts";
                else if (set_idx == 2)
                {
                    config.buffer_mode = (config.buffer_mode == "small") ? "medium" : (config.buffer_mode == "medium" ? "large" : "small");
                }
                else if (set_idx == 3)
                    config.ua_index = (config.ua_index + 1) % static_cast<int>(ua_presets().size());
                else if (set_idx == 4)
                {
                    static const int steps[6] = {10, 30, 60, 120, 300, 600};
                    int cur = 0;
                    for (int i = 0; i < 6; ++i) if (config.seek_step_sec == steps[i]) cur = i;
                    config.seek_step_sec = steps[(cur + 1) % 6];
                }
                else if (set_idx == 5)
                {
                    static const char *langs[6] = {"EN", "AR", "FR", "ES", "DE", "TR"};
                    int cur = 0;
                    for (int i = 0; i < 6; ++i) if (config.subdl_lang == langs[i]) cur = i;
                    config.subdl_lang = langs[(cur + 1) % 6];
                }
                else if (set_idx == 6)
                {
                    static const char *cols[6] = {"#FFFFFF", "#FACC15", "#22D3EE", "#4ADE80", "#FB923C", "#F472B6"};
                    int cur = 0;
                    for (int i = 0; i < 6; ++i) if (config.sub_color == cols[i]) cur = i;
                    config.sub_color = cols[(cur + 1) % 6];
                }
                else if (set_idx == 7)
                    config.sub_font_size = (config.sub_font_size >= 54) ? 22 : (config.sub_font_size + 4);
                else if (set_idx == 8) { open_qr_modal(true); return; }
                else if (set_idx == 9) { mode = ViewMode::PaymentModal; return; }
                config.save();
                active_acc_id.clear();
            }
        }
    }

    void activate_section(Section s)
    {
        if (s == Section::QrAdd)
        {
            open_qr_modal(false);
            return;
        }
        if (s == Section::Search)
        {
            section = s;
            sidebar_idx = static_cast<int>(s);
            if (browse_kind != "SEARCH" || items.empty()) open_search_modal();
            return;
        }
        section = s;
        sidebar_idx = static_cast<int>(s);
        if (s == Section::Live) start_load_section_data("LIVE");
        else if (s == Section::Movies) start_load_section_data("MOVIE");
        else if (s == Section::Series) start_load_section_data("SERIES");
        else if (s == Section::Trending) start_load_section_data("TRENDING");
    }
};

void audio_trampoline(const std::int16_t *stereo, int frames, void *user)
{
    static_cast<ps5::Platform *>(user)->audio_output_s16(stereo, frames);
}

} // namespace

int main()
{
    AppState app;
    if (!app.platform.init_video())
    {
        ps5::Platform::notify("LukaTV: VideoOut init failed");
        for (;;) ps5::Platform::sleep_us(1000000);
    }
    app.platform.init_pad();
    app.platform.init_audio();
    app.platform.init_network();
    http::init_global();

    app.config.load();
    app.player.set_audio_callback(audio_trampoline, &app.platform);

    app.renderer.init(app.platform.backbuffer(), ps5::kScreenWidth, ps5::kScreenHeight,
                      "/app0/assets/fonts/DejaVuSans.ttf",
                      "/app0/assets/fonts/DejaVuSans-Bold.ttf");

    app.renderer.load_local_icon("app", "/app0/assets/icons/lukatv_icon_master.png");
    app.renderer.load_local_icon("live", "/app0/assets/icons/home_live.png");
    app.renderer.load_local_icon("movies", "/app0/assets/icons/home_movies.png");
    app.renderer.load_local_icon("series", "/app0/assets/icons/home_series.png");
    app.renderer.load_local_icon("trending", "/app0/assets/icons/home_trending.png");
    app.renderer.load_local_icon("instapay", "/app0/assets/icons/instapay.png");
    app.renderer.load_local_icon("paypal", "/app0/assets/icons/paypal.png");
    app.renderer.load_local_icon("whatsapp", "/app0/assets/icons/whatsapp.png");

    // Pre-generate optional donation / contact QRs
    app.qr_instapay = generate_qr_code(kInstapayUrl);
    app.qr_paypal = generate_qr_code(kPaypalUrl);
    app.qr_whatsapp = generate_qr_code("https://wa.me/201098840711?text=LukaTV%20PS5");

    app.activation.activated = true;
    ps5::Platform::notify("LukaTV PS5 Ready");
    if (app.config.active_account())
        app.start_load_stats();

    // Never return from main or call exit() on PS5 native launch context
    for (;;)
    {
        std::uint64_t now = ps5::Platform::monotonic_ms();
        app.anim_angle += 0.14f;
        app.poll_async_results();

        std::uint32_t pressed = app.platform.poll_pad();
        app.handle_input(pressed);

        // Hold [O] for 1500 ms on Home to exit cleanly
        std::uint32_t held = app.platform.held_pad();
        bool on_home_exit_ctx =
            (app.section == Section::Home && !app.focus_sidebar &&
             (app.mode == ViewMode::Main || app.mode == ViewMode::ExitModal));
        if (on_home_exit_ctx && has_btn(held, PadBtn::Circle))
        {
            if (app.circle_hold_start_ms == 0) app.circle_hold_start_ms = now;
            else if (now - app.circle_hold_start_ms >= 1500) app.perform_clean_exit();
        }
        else
        {
            app.circle_hold_start_ms = 0;
        }

        // Player right-stick (R3) FF/RW scrubbing, auto-hide infobar & periodic resume saving
        if (app.mode == ViewMode::Player)
        {
            PlayerInfo pi = app.player.info();
            if (app.playing_item.kind != "LIVE" && pi.dur_sec > 0.0)
            {
                int rx = app.platform.right_stick_x();
                int offset = rx - 128;
                if (std::abs(offset) > 64)
                {
                    int dir = (offset > 0) ? 1 : -1;
                    float strength = std::clamp(static_cast<float>(std::abs(offset) - 64) / 64.0f, 0.1f, 1.0f);
                    if (!app.rstick_scrubbing)
                    {
                        app.rstick_scrubbing = true;
                        app.scrub_sec = pi.cur_sec;
                        app.scrub_start_ms = now;
                        app.scrub_last_tick_ms = now;
                    }
                    app.scrub_dir = dir;
                    double dt = std::clamp(static_cast<double>(now - app.scrub_last_tick_ms) / 1000.0, 0.0, 0.2);
                    app.scrub_last_tick_ms = now;
                    double held_s = static_cast<double>(now - app.scrub_start_ms) / 1000.0;
                    double speed = (held_s > 3.0) ? 120.0 : ((held_s > 1.2) ? 45.0 : 15.0);
                    app.scrub_sec = std::clamp(app.scrub_sec + dir * speed * strength * dt, 0.0, std::max(0.0, pi.dur_sec - 1.0));
                    app.infobar_visible = true;
                    app.infobar_hide_ms = now + 5000;
                }
                else if (app.rstick_scrubbing)
                {
                    app.rstick_scrubbing = false;
                    app.player.seek_to(app.scrub_sec);
                    app.toast("Seek → " + fmt_time(app.scrub_sec));
                    app.infobar_hide_ms = now + 4000;
                }
            }
            if (app.infobar_visible && !app.rstick_scrubbing && !pi.paused && !pi.buffering && !pi.error && now >= app.infobar_hide_ms)
                app.infobar_visible = false;
            if (app.playing_item.kind != "LIVE" && pi.cur_sec >= 5.0 && (now - app.last_resume_save_ms) > 10000)
            {
                if (Account *acc = app.config.active_account())
                    app.config.set_resume(item_resume_key(*acc, app.playing_item), pi.cur_sec, pi.dur_sec);
                app.last_resume_save_ms = now;
            }
            if (pi.ended && app.playing_item.kind != "LIVE") app.stop_playback();
        }

        ThemeColors t = theme_for(app.config.theme);
        if (app.mode == ViewMode::PaymentModal)
        {
            app.draw_activation_screen(t);
        }
        else if (app.mode == ViewMode::Player || app.mode == ViewMode::SubModal)
        {
            app.draw_player_overlay(t);
            if (app.mode == ViewMode::SubModal) app.draw_sub_modal(t);
        }
        else
        {
            app.renderer.clear(t.bg);
            app.draw_sidebar(t);
            app.draw_topbar(t);
            if (app.section == Section::Home) app.draw_home(t);
            else if (app.section == Section::Accounts) app.draw_accounts(t);
            else if (app.section == Section::Settings) app.draw_settings(t);
            else app.draw_browse(t);

            if (app.mode == ViewMode::Details || app.mode == ViewMode::PersonModal)
            {
                app.draw_details(t);
                if (app.mode == ViewMode::PersonModal) app.draw_person_modal(t);
            }
            else if (app.mode == ViewMode::QrModal) app.draw_qr_modal(t);
            else if (app.mode == ViewMode::SearchModal) app.draw_search_modal(t);
            else if (app.mode == ViewMode::ExitModal) app.draw_exit_modal(t);
        }

        // Hold [O] to exit progress pill
        if (app.circle_hold_start_ms > 0)
        {
            float frac = std::clamp(static_cast<float>(now - app.circle_hold_start_ms) / 1500.0f, 0.0f, 1.0f);
            app.renderer.fill_round_rect(720, 42, 480, 56, 28, hex_color(0x0D1420, 240));
            app.renderer.stroke_round_rect(720, 42, 480, 56, 28, 2, t.danger);
            app.renderer.fill_round_rect(736, 78, static_cast<int>(448 * frac), 8, 4, t.danger);
            app.renderer.draw_text(960, 50, "Hold [O] to exit LukaTV…", 19, t.text, true, 0, Renderer::Align::Center);
        }

        // Toast pill
        if (!app.toast_msg.empty() && now < app.toast_until_ms)
        {
            int tw = std::min(1200, app.renderer.measure_text(app.toast_msg, 22, true) + 54);
            app.renderer.fill_round_rect(960 - tw / 2, 1000, tw, 52, 26, hex_color(0x0D1420, 238));
            app.renderer.stroke_round_rect(960 - tw / 2, 1000, tw, 52, 26, 2, t.accent_bright);
            app.renderer.draw_text(960, 1013, app.toast_msg, 22, t.text, true, tw - 30, Renderer::Align::Center);
        }

        app.platform.present();
    }
}
