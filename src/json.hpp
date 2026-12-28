#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace luka
{

// Minimal, zero-exception, zero-RTTI JSON value type for PS5 C++20 (-fno-exceptions -fno-rtti).
class Json
{
  public:
    enum class Type : std::uint8_t
    {
        Null,
        Bool,
        Number,
        String,
        Array,
        Object
    };

    using Array = std::vector<Json>;
    using Object = std::vector<std::pair<std::string, Json>>;

    Json() noexcept = default;
    explicit Json(Type t) noexcept : type_{t} {}
    Json(std::nullptr_t) noexcept : type_{Type::Null} {}
    Json(bool b) noexcept : type_{Type::Bool}, bool_{b} {}
    Json(int v) noexcept : type_{Type::Number}, num_{static_cast<double>(v)} {}
    Json(std::int64_t v) noexcept : type_{Type::Number}, num_{static_cast<double>(v)} {}
    Json(double v) noexcept : type_{Type::Number}, num_{v} {}
    Json(const char *s) : type_{Type::String}, str_{s ? s : ""} {}
    Json(std::string s) : type_{Type::String}, str_{std::move(s)} {}
    Json(Array a) : type_{Type::Array}, arr_{std::move(a)} {}
    Json(Object o) : type_{Type::Object}, obj_{std::move(o)} {}

    static Json make_object() { return Json(Type::Object); }
    static Json make_array() { return Json(Type::Array); }

    Type type() const noexcept { return type_; }
    bool is_null() const noexcept { return type_ == Type::Null; }
    bool is_bool() const noexcept { return type_ == Type::Bool; }
    bool is_number() const noexcept { return type_ == Type::Number; }
    bool is_string() const noexcept { return type_ == Type::String; }
    bool is_array() const noexcept { return type_ == Type::Array; }
    bool is_object() const noexcept { return type_ == Type::Object; }

    bool as_bool(bool def = false) const noexcept
    {
        if (type_ == Type::Bool) return bool_;
        if (type_ == Type::Number) return num_ != 0.0;
        if (type_ == Type::String) return str_ == "true" || str_ == "1";
        return def;
    }

    double as_number(double def = 0.0) const noexcept;
    std::int64_t as_int(std::int64_t def = 0) const noexcept
    {
        return static_cast<std::int64_t>(as_number(static_cast<double>(def)));
    }

    std::string as_string(const std::string &def = "") const;

    const Array &as_array() const noexcept { return arr_; }
    Array &as_array() noexcept { return arr_; }
    const Object &as_object() const noexcept { return obj_; }
    Object &as_object() noexcept { return obj_; }

    const Json *find(std::string_view key) const noexcept;
    Json *find_mut(std::string_view key) noexcept;
    bool has(std::string_view key) const noexcept { return find(key) != nullptr; }

    std::string get_str(std::string_view key, const std::string &def = "") const
    {
        const Json *v = find(key);
        return v ? v->as_string(def) : def;
    }
    std::int64_t get_int(std::string_view key, std::int64_t def = 0) const
    {
        const Json *v = find(key);
        return v ? v->as_int(def) : def;
    }
    double get_num(std::string_view key, double def = 0.0) const
    {
        const Json *v = find(key);
        return v ? v->as_number(def) : def;
    }
    bool get_bool(std::string_view key, bool def = false) const
    {
        const Json *v = find(key);
        return v ? v->as_bool(def) : def;
    }

    void set(const std::string &key, Json value);
    void push(Json value)
    {
        type_ = Type::Array;
        arr_.push_back(std::move(value));
    }

    // Tolerant parser: strips UTF-8 BOM and leading/trailing non-JSON text (PHP notices, etc.)
    static bool parse(std::string_view input, Json &out, bool tolerant = true);
    std::string dump(bool pretty = false, int indent = 0) const;

  private:
    Type type_{Type::Null};
    bool bool_{false};
    double num_{0.0};
    std::string str_{};
    Array arr_{};
    Object obj_{};
};

} // namespace luka
