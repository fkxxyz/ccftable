// A small strict JSON reader and writer for schemas: integers (no fraction or exponent), strings, arrays, objects,
// true and false. No null, no duplicate keys, bounded size and depth. Refusals are `Kind::Format`.

#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ccf::schema
{

constexpr size_t MAX_JSON_BYTES = size_t{1} << 20; // a schema of 255 columns of 8 features is far below this
constexpr int MAX_JSON_DEPTH = 16;                 // a schema nests five deep

struct Json
{
    enum class Kind
    {
        Int,
        Bool,
        String,
        Array,
        Object,
    };
    Kind kind = Kind::Int;
    int64_t i = 0;
    bool b = false;
    std::string s;
    std::vector<Json> items;
    struct Member; // defined below: a vector's element may be incomplete here, a pair's may not
    std::vector<Member> members;

    const Json *get(std::string_view key) const;
};

struct Json::Member
{
    std::string key;
    Json value;
};

Json parse_json(std::string_view text);

// Writes JSON with ", " between items; an array opened `broken` puts each item on its own indented line.
class JsonWriter
{
  public:
    void begin_object();
    void end_object();
    void begin_array(bool broken = false);
    void end_array();
    void key(std::string_view name);
    void string(std::string_view text);
    void integer(int64_t value);
    void boolean(bool value);
    const std::string &text() const { return out_; }

  private:
    struct Level
    {
        bool first = true;
        bool broken = false;
    };
    void before();
    void open(char c, bool broken);
    void close(char c);

    std::string out_;
    std::vector<Level> levels_;
    bool after_key_ = false;
};

} // namespace ccf::schema
