#include "json.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace luka
{
namespace
{

void append_utf8(std::string &out, std::uint32_t cp)
{
    if (cp <= 0x7Fu)
    {
        out.push_back(static_cast<char>(cp));
    }
    else if (cp <= 0x7FFu)
    {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
    else if (cp <= 0xFFFFu)
    {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
    else if (cp <= 0x10FFFFu)
    {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

void escape_json_str(std::string &out, const std::string &s)
{
    out.push_back('"');
    for (unsigned char c : s)
    {
        switch (c)
        {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20u)
            {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                out += buf;
            }
            else
            {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    out.push_back('"');
}

class Parser
{
  public:
    explicit Parser(std::string_view s) noexcept : src_{s} {}

    bool parse_value(Json &out, int depth)
    {
        if (depth > 96) return false;
        skip_ws();
        if (pos_ >= src_.size()) return false;
        char c = src_[pos_];
        if (c == '{') return parse_object(out, depth + 1);
        if (c == '[') return parse_array(out, depth + 1);
        if (c == '"')
        {
            std::string s;
            if (!parse_string(s)) return false;
            out = Json(std::move(s));
            return true;
        }
        if (c == 't' && src_.substr(pos_, 4) == "true")
        {
            pos_ += 4;
            out = Json(true);
            return true;
        }
        if (c == 'f' && src_.substr(pos_, 5) == "false")
        {
            pos_ += 5;
            out = Json(false);
            return true;
        }
        if (c == 'n' && src_.substr(pos_, 4) == "null")
        {
            pos_ += 4;
            out = Json(nullptr);
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9'))
        {
            return parse_number(out);
        }
        return false;
    }

  private:
    void skip_ws() noexcept
    {
        while (pos_ < src_.size())
        {
            char c = src_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
                ++pos_;
            else
                break;
        }
    }

    static int hex_val(char c) noexcept
    {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
    }

    bool parse_hex4(std::uint32_t &out) noexcept
    {
        if (pos_ + 4 > src_.size()) return false;
        std::uint32_t v = 0;
        for (int i = 0; i < 4; ++i)
        {
            int h = hex_val(src_[pos_ + i]);
            if (h < 0) return false;
            v = (v << 4) | static_cast<std::uint32_t>(h);
        }
        pos_ += 4;
        out = v;
        return true;
    }

    bool parse_string(std::string &out)
    {
        if (pos_ >= src_.size() || src_[pos_] != '"') return false;
        ++pos_;
        out.clear();
        while (pos_ < src_.size())
        {
            char c = src_[pos_++];
            if (c == '"') return true;
            if (c == '\\')
            {
                if (pos_ >= src_.size()) return false;
                char e = src_[pos_++];
                switch (e)
                {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u':
                {
                    std::uint32_t cp = 0;
                    if (!parse_hex4(cp)) return false;
                    if (cp >= 0xD800u && cp <= 0xDBFFu && pos_ + 2 <= src_.size() &&
                        src_[pos_] == '\\' && src_[pos_ + 1] == 'u')
                    {
                        pos_ += 2;
                        std::uint32_t low = 0;
                        if (parse_hex4(low) && low >= 0xDC00u && low <= 0xDFFFu)
                        {
                            cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                        }
                    }
                    append_utf8(out, cp);
                    break;
                }
                default: out.push_back(e); break;
                }
            }
            else
            {
                out.push_back(c);
            }
        }
        return false;
    }

    bool parse_number(Json &out)
    {
        std::size_t start = pos_;
        if (src_[pos_] == '-') ++pos_;
        while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        if (pos_ < src_.size() && src_[pos_] == '.')
        {
            ++pos_;
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        }
        if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E'))
        {
            ++pos_;
            if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) ++pos_;
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        }
        if (pos_ == start) return false;
        std::string tmp(src_.substr(start, pos_ - start));
        char *end = nullptr;
        double v = std::strtod(tmp.c_str(), &end);
        if (end == tmp.c_str()) return false;
        out = Json(v);
        return true;
    }

    bool parse_array(Json &out, int depth)
    {
        ++pos_; // '['
        Json::Array arr;
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == ']')
        {
            ++pos_;
            out = Json(std::move(arr));
            return true;
        }
        while (pos_ < src_.size())
        {
            Json item;
            if (!parse_value(item, depth)) return false;
            arr.push_back(std::move(item));
            skip_ws();
            if (pos_ >= src_.size()) return false;
            if (src_[pos_] == ']')
            {
                ++pos_;
                out = Json(std::move(arr));
                return true;
            }
            if (src_[pos_] != ',') return false;
            ++pos_;
        }
        return false;
    }

    bool parse_object(Json &out, int depth)
    {
        ++pos_; // '{'
        Json::Object obj;
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == '}')
        {
            ++pos_;
            out = Json(std::move(obj));
            return true;
        }
        while (pos_ < src_.size())
        {
            skip_ws();
            std::string key;
            if (!parse_string(key)) return false;
            skip_ws();
            if (pos_ >= src_.size() || src_[pos_] != ':') return false;
            ++pos_;
            Json val;
            if (!parse_value(val, depth)) return false;
            obj.emplace_back(std::move(key), std::move(val));
            skip_ws();
            if (pos_ >= src_.size()) return false;
            if (src_[pos_] == '}')
            {
                ++pos_;
                out = Json(std::move(obj));
                return true;
            }
            if (src_[pos_] != ',') return false;
            ++pos_;
        }
        return false;
    }

    std::string_view src_;
    std::size_t pos_{0};
};

} // namespace

double Json::as_number(double def) const noexcept
{
    if (type_ == Type::Number) return num_;
    if (type_ == Type::Bool) return bool_ ? 1.0 : 0.0;
    if (type_ == Type::String && !str_.empty())
    {
        char *end = nullptr;
        double v = std::strtod(str_.c_str(), &end);
        if (end != str_.c_str()) return v;
    }
    return def;
}

std::string Json::as_string(const std::string &def) const
{
    if (type_ == Type::String) return str_;
    if (type_ == Type::Bool) return bool_ ? "true" : "false";
    if (type_ == Type::Number)
    {
        char buf[64];
        if (std::isfinite(num_) && std::floor(num_) == num_ && std::fabs(num_) < 1e15)
            std::snprintf(buf, sizeof(buf), "%.0f", num_);
        else
            std::snprintf(buf, sizeof(buf), "%.6g", num_);
        return buf;
    }
    return def;
}

const Json *Json::find(std::string_view key) const noexcept
{
    if (type_ != Type::Object) return nullptr;
    for (const auto &kv : obj_)
    {
        if (kv.first == key) return &kv.second;
    }
    return nullptr;
}

Json *Json::find_mut(std::string_view key) noexcept
{
    if (type_ != Type::Object) return nullptr;
    for (auto &kv : obj_)
    {
        if (kv.first == key) return &kv.second;
    }
    return nullptr;
}

void Json::set(const std::string &key, Json value)
{
    if (type_ != Type::Object)
    {
        type_ = Type::Object;
        obj_.clear();
    }
    if (Json *existing = find_mut(key))
    {
        *existing = std::move(value);
        return;
    }
    obj_.emplace_back(key, std::move(value));
}

bool Json::parse(std::string_view input, Json &out, bool tolerant)
{
    if (input.size() >= 3 && static_cast<unsigned char>(input[0]) == 0xEF &&
        static_cast<unsigned char>(input[1]) == 0xBB &&
        static_cast<unsigned char>(input[2]) == 0xBF)
    {
        input.remove_prefix(3);
    }
    while (!input.empty() && (input.front() == ' ' || input.front() == '\t' ||
                              input.front() == '\r' || input.front() == '\n'))
    {
        input.remove_prefix(1);
    }
    if (input.empty()) return false;

    Parser p(input);
    if (p.parse_value(out, 0)) return true;

    if (!tolerant) return false;
    std::size_t obj_pos = input.find('{');
    std::size_t arr_pos = input.find('[');
    std::size_t start = std::string_view::npos;
    char close_c = '}';
    if (obj_pos != std::string_view::npos && (arr_pos == std::string_view::npos || obj_pos < arr_pos))
    {
        start = obj_pos;
        close_c = '}';
    }
    else if (arr_pos != std::string_view::npos)
    {
        start = arr_pos;
        close_c = ']';
    }
    if (start == std::string_view::npos) return false;
    std::size_t end = input.rfind(close_c);
    if (end == std::string_view::npos || end <= start) return false;
    Parser p2(input.substr(start, end - start + 1));
    return p2.parse_value(out, 0);
}

static void dump_impl(const Json &v, std::string &out, bool pretty, int indent)
{
    auto add_indent = [&](int lvl) {
        if (!pretty) return;
        for (int i = 0; i < lvl * 2; ++i) out.push_back(' ');
    };
    switch (v.type())
    {
    case Json::Type::Null: out += "null"; break;
    case Json::Type::Bool: out += v.as_bool() ? "true" : "false"; break;
    case Json::Type::Number:
    {
        char buf[64];
        double n = v.as_number();
        if (!std::isfinite(n))
            out += "0";
        else if (std::floor(n) == n && std::fabs(n) < 1e15)
        {
            std::snprintf(buf, sizeof(buf), "%.0f", n);
            out += buf;
        }
        else
        {
            std::snprintf(buf, sizeof(buf), "%.6g", n);
            out += buf;
        }
        break;
    }
    case Json::Type::String: escape_json_str(out, v.as_string()); break;
    case Json::Type::Array:
    {
        const auto &a = v.as_array();
        if (a.empty())
        {
            out += "[]";
            break;
        }
        out.push_back('[');
        if (pretty) out.push_back('\n');
        for (std::size_t i = 0; i < a.size(); ++i)
        {
            if (pretty) add_indent(indent + 1);
            dump_impl(a[i], out, pretty, indent + 1);
            if (i + 1 < a.size()) out.push_back(',');
            if (pretty) out.push_back('\n');
        }
        if (pretty) add_indent(indent);
        out.push_back(']');
        break;
    }
    case Json::Type::Object:
    {
        const auto &o = v.as_object();
        if (o.empty())
        {
            out += "{}";
            break;
        }
        out.push_back('{');
        if (pretty) out.push_back('\n');
        for (std::size_t i = 0; i < o.size(); ++i)
        {
            if (pretty) add_indent(indent + 1);
            escape_json_str(out, o[i].first);
            out += pretty ? ": " : ":";
            dump_impl(o[i].second, out, pretty, indent + 1);
            if (i + 1 < o.size()) out.push_back(',');
            if (pretty) out.push_back('\n');
        }
        if (pretty) add_indent(indent);
        out.push_back('}');
        break;
    }
    }
}

std::string Json::dump(bool pretty, int indent) const
{
    std::string out;
    out.reserve(256);
    dump_impl(*this, out, pretty, indent);
    return out;
}

} // namespace luka
