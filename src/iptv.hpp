#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace luka
{

struct Account
{
    std::string type{"XTREAM"}; // XTREAM | STALKER | M3U
    std::string name;
    std::string host;
    std::string username;
    std::string password;
    std::string mac;
    std::string expiry;
    std::int64_t exp_ts{0};
    std::string last_status;
};

struct Category
{
    std::string id;
    std::string name;
};

struct MediaItem
{
    std::string kind; // LIVE | MOVIE | SERIES | EPISODE
    std::string id;
    std::string name;
    std::string poster;
    std::string backdrop;
    std::string plot;
    std::string genre;
    std::string rating;
    std::string year;
    std::string url;
    std::string cmd;
    std::string tmdb_id;
    std::string ext;
};

struct Season
{
    std::string name;
    std::vector<MediaItem> episodes;
};

struct SubtitleCue
{
    double start_sec{0.0};
    double end_sec{0.0};
    std::string text;
};

struct SubdlItem
{
    std::string name;
    std::string url;
    std::string lang;
};

struct ResumePoint
{
    double pos_sec{0.0};
    double dur_sec{0.0};
    std::int64_t ts{0};
};

struct DivStats
{
    int cats{0};
    int items{0};
};

struct CastMember
{
    std::string id;
    std::string name;
    std::string role;
    std::string photo_url;
};

struct ItemMetadata
{
    bool loaded{false};
    std::string tmdb_id;
    std::string plot;
    std::string genre;
    std::string rating;
    std::string year;
    std::string runtime;
    std::string backdrop;
    std::string poster;
    std::vector<CastMember> cast;
};

struct PersonInfo
{
    bool loaded{false};
    std::string id;
    std::string name;
    std::string department;
    std::string birthday;
    std::string place_of_birth;
    std::string biography;
    std::string photo_url;
    std::vector<MediaItem> known_for;
};

struct ActivationStatus
{
    bool checked{false};
    bool activated{false};
    bool expired{false};
    bool revoked{false};
    bool lifetime{false};
    bool network_error{false};
    std::string mac;
    std::string expires_at;
    int days_left{0};
    std::string note;
    std::string error;
};

struct UserAgentPreset
{
    const char *label;
    const char *value;
};

const std::vector<UserAgentPreset> &ua_presets();

struct Config
{
    std::string theme{"cyan"};        // cyan | green | orange | purple
    std::string stream_format{"m3u8"}; // m3u8 | ts
    std::string buffer_mode{"medium"}; // small | medium | large
    int ua_index{0};
    std::string tmdb_api_key;
    std::string subdl_api_key;
    std::string subdl_lang{"EN"};
    std::string sub_color{"#FFFFFF"};
    int sub_font_size{34};
    int sub_pos_y{88};       // % from top (64..96)
    double sub_sync_sec{0.0}; // -30.0..+30.0
    int seek_step_sec{30};   // 10, 30, 60, 120, 300, 600
    int active_account_idx{0};
    std::vector<Account> accounts;
    std::vector<MediaItem> favorites;
    std::vector<std::pair<std::string, ResumePoint>> resume;
    DivStats live_stats;
    DivStats vod_stats;
    DivStats series_stats;

    bool load();
    bool save() const;
    Account *active_account();
    const Account *active_account() const;
    std::string current_ua() const;

    bool is_fav(const MediaItem &item) const;
    void toggle_fav(const MediaItem &item);
    ResumePoint get_resume(const std::string &key) const;
    void set_resume(const std::string &key, double pos_sec, double dur_sec);
};

std::string normalize_mac(const std::string &raw);
std::string item_resume_key(const Account &acc, const MediaItem &item);
std::string format_days_left(const Account &acc);

// Pastebin MAC activation (with trusted HTTP Date header)
ActivationStatus check_activation(const std::string &mac);

// Account auth / test
struct AuthResult
{
    bool ok{false};
    std::string msg;
    std::string expiry;
    std::int64_t exp_ts{0};
    std::string token;    // Stalker bearer token
    std::string endpoint; // Resolved Stalker PHP endpoint
};

class IptvClient
{
  public:
    explicit IptvClient(const Account &acc, const std::string &stream_format, const std::string &ua);

    AuthResult authenticate();
    std::vector<Category> get_categories(const std::string &kind); // LIVE | MOVIE | SERIES
    std::vector<MediaItem> get_items(const std::string &kind, const std::string &cat_id, int page = 1, int *total_out = nullptr);
    std::vector<Season> get_series_seasons(const std::string &series_id);
    std::string resolve_stream_url(const MediaItem &item, const std::string &override_fmt = "");
    std::string stalker_token() const { return stalker_token_; }
    std::string stalker_endpoint() const { return stalker_ep_; }
    const Account &account() const { return acc_; }

  private:
    std::string xtream_base() const;
    std::string xtream_api() const;
    std::vector<std::string> stalker_candidates() const;
    std::string stalker_url(const std::string &ep, const std::string &query) const;

    Account acc_;
    std::string fmt_;
    std::string ua_;
    std::string stalker_ep_;
    std::string stalker_token_;
};

// TMDB Trending / Metadata / Person + SubDL
std::vector<MediaItem> fetch_tmdb_trending(const std::string &api_key);
std::vector<MediaItem> match_trending_with_account(
    const std::vector<MediaItem> &tmdb_items,
    const std::vector<MediaItem> &vod_catalog,
    const std::vector<MediaItem> &series_catalog);
ItemMetadata fetch_tmdb_item_metadata(const std::string &api_key, const MediaItem &item);
PersonInfo fetch_tmdb_person(
    const std::string &api_key,
    const std::string &person_id,
    const std::vector<MediaItem> &vod_catalog,
    const std::vector<MediaItem> &series_catalog);
std::vector<SubdlItem> search_subdl(const std::string &api_key, const std::string &title,
                                    const std::string &lang, const std::string &tmdb_id = "");
std::vector<SubtitleCue> download_and_parse_sub(const std::string &url, const std::string &lang);
std::string active_subtitle_text(const std::vector<SubtitleCue> &cues, double cur_sec);

} // namespace luka
