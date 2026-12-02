#include "schema/json.hpp"

#include "common.hpp"
#include "schema/declaration.hpp"

namespace ccf::schema
{

const Json *Json::get(std::string_view key) const
{
    for (const auto &member : members)
        if (member.first == key)
            return &member.second;
    return nullptr;
}

namespace
{

class Parser
{
  public:
    explicit Parser(std::string_view text) : t_(text) {}

    Json document()
    {
        Json v = value(1);
        skip();
        if (pos_ != t_.size())
            fail("text after the value");
        return v;
    }

  private:
    [[noreturn]] void fail(const std::string &why) const
    {
        refuse(Kind::Format, "JSON byte " + std::to_string(pos_) + ": " + why);
    }

    void skip()
    {
        while (pos_ < t_.size() && (t_[pos_] == ' ' || t_[pos_] == '\t' || t_[pos_] == '\n' || t_[pos_] == '\r'))
            pos_++;
    }

    bool take(char c)
    {
        if (pos_ < t_.size() && t_[pos_] == c)
        {
            pos_++;
            return true;
        }
        return false;
    }

    void expect(char c)
    {
        if (!take(c))
            fail(std::string("expected '") + c + "'");
    }

    Json value(int depth)
    {
        if (depth > MAX_JSON_DEPTH)
            fail("nested deeper than " + std::to_string(MAX_JSON_DEPTH));
        skip();
        if (pos_ >= t_.size())
            fail("the text ends before a value");
        Json v;
        const char c = t_[pos_];
        if (c == '{')
        {
            pos_++;
            v.kind = Json::Kind::Object;
            skip();
            if (take('}'))
                return v;
            for (;;)
            {
                skip();
                std::string key = string();
                if (v.get(key))
                    fail("the key '" + key + "' appears twice");
                skip();
                expect(':');
                Json member = value(depth + 1);
                v.members.emplace_back(std::move(key), std::move(member));
                skip();
                if (take('}'))
                    return v;
                expect(',');
            }
        }
        if (c == '[')
        {
            pos_++;
            v.kind = Json::Kind::Array;
            skip();
            if (take(']'))
                return v;
            for (;;)
            {
                v.items.push_back(value(depth + 1));
                skip();
                if (take(']'))
                    return v;
                expect(',');
            }
        }
        if (c == '"')
        {
            v.kind = Json::Kind::String;
            v.s = string();
            return v;
        }
        if (c == '-' || (c >= '0' && c <= '9'))
        {
            v.kind = Json::Kind::Int;
            v.i = integer();
            return v;
        }
        const bool is_true = literal("true");
        if (is_true || literal("false"))
        {
            v.kind = Json::Kind::Bool;
            v.b = is_true;
            return v;
        }
        fail("a value is an object, array, string, integer, true or false");
    }

    bool literal(std::string_view word)
    {
        if (t_.substr(pos_, word.size()) != word)
            return false;
        pos_ += word.size();
        return true;
    }

    int64_t integer()
    {
        const bool negative = take('-');
        if (pos_ >= t_.size() || t_[pos_] < '0' || t_[pos_] > '9')
            fail("a number has no digits");
        if (t_[pos_] == '0' && pos_ + 1 < t_.size() && t_[pos_ + 1] >= '0' && t_[pos_ + 1] <= '9')
            fail("a number has a leading zero");
        uint64_t magnitude = 0;
        const uint64_t limit = negative ? uint64_t{1} << 63 : (uint64_t{1} << 63) - 1;
        while (pos_ < t_.size() && t_[pos_] >= '0' && t_[pos_] <= '9')
        {
            const uint64_t digit = static_cast<uint64_t>(t_[pos_] - '0');
            if (magnitude > (limit - digit) / 10)
                fail("an integer outside 64 bits");
            magnitude = magnitude * 10 + digit;
            pos_++;
        }
        if (pos_ < t_.size() && (t_[pos_] == '.' || t_[pos_] == 'e' || t_[pos_] == 'E'))
            fail("numbers are integers: no fraction or exponent");
        return negative ? static_cast<int64_t>(~magnitude + 1) : static_cast<int64_t>(magnitude);
    }

    unsigned hex4()
    {
        unsigned v = 0;
        for (int k = 0; k < 4; k++)
        {
            if (pos_ >= t_.size())
                fail("the text ends inside an escape");
            const char c = t_[pos_++];
            v <<= 4;
            if (c >= '0' && c <= '9')
                v |= static_cast<unsigned>(c - '0');
            else if (c >= 'a' && c <= 'f')
                v |= static_cast<unsigned>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F')
                v |= static_cast<unsigned>(c - 'A' + 10);
            else
                fail("a \\u escape needs four hex digits");
        }
        return v;
    }

    static void put_utf8(std::string &out, uint32_t code)
    {
        if (code < 0x80)
            out += static_cast<char>(code);
        else if (code < 0x800)
            out += {static_cast<char>(0xC0 | code >> 6), static_cast<char>(0x80 | (code & 0x3F))};
        else if (code < 0x10000)
            out += {static_cast<char>(0xE0 | code >> 12), static_cast<char>(0x80 | ((code >> 6) & 0x3F)),
                    static_cast<char>(0x80 | (code & 0x3F))};
        else
            out += {static_cast<char>(0xF0 | code >> 18), static_cast<char>(0x80 | ((code >> 12) & 0x3F)),
                    static_cast<char>(0x80 | ((code >> 6) & 0x3F)), static_cast<char>(0x80 | (code & 0x3F))};
    }

    std::string string()
    {
        expect('"');
        std::string out;
        for (;;)
        {
            if (pos_ >= t_.size())
                fail("the text ends inside a string");
            const char c = t_[pos_++];
            if (c == '"')
                break;
            if (static_cast<unsigned char>(c) < 0x20)
                fail("a control character inside a string");
            if (c != '\\')
            {
                out += c;
                continue;
            }
            if (pos_ >= t_.size())
                fail("the text ends inside an escape");
            const char e = t_[pos_++];
            switch (e)
            {
            case '"':
            case '\\':
            case '/':
                out += e;
                break;
            case 'b':
                out += '\b';
                break;
            case 'f':
                out += '\f';
                break;
            case 'n':
                out += '\n';
                break;
            case 'r':
                out += '\r';
                break;
            case 't':
                out += '\t';
                break;
            case 'u':
            {
                uint32_t code = hex4();
                if (code >= 0xDC00 && code <= 0xDFFF)
                    fail("a low surrogate without its high surrogate");
                if (code >= 0xD800 && code <= 0xDBFF)
                {
                    if (!literal("\\u"))
                        fail("a high surrogate without its low surrogate");
                    const unsigned low = hex4();
                    if (low < 0xDC00 || low > 0xDFFF)
                        fail("a high surrogate without its low surrogate");
                    code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                }
                put_utf8(out, code);
                break;
            }
            default:
                fail("an unknown escape");
            }
        }
        if (!valid_utf8(out))
            fail("a string is not UTF-8");
        return out;
    }

    std::string_view t_;
    size_t pos_ = 0;
};

} // namespace

Json parse_json(std::string_view text)
{
    if (text.size() > MAX_JSON_BYTES)
        refuse(Kind::Format, "the JSON text is " + std::to_string(text.size()) + " bytes, limit " +
                                 std::to_string(MAX_JSON_BYTES));
    return Parser(text).document();
}

// --- writing --------------------------------------------------------------------------------------------------

void JsonWriter::before()
{
    if (after_key_)
    {
        after_key_ = false;
        return;
    }
    if (levels_.empty())
        return;
    Level &level = levels_.back();
    if (!level.first)
        out_ += level.broken ? "," : ", ";
    if (level.broken)
        out_ += "\n" + std::string(levels_.size() * 2, ' ');
    level.first = false;
}

void JsonWriter::open(char c, bool broken)
{
    before();
    out_ += c;
    levels_.push_back(Level{true, broken});
}

void JsonWriter::close(char c)
{
    const bool broken = levels_.back().broken;
    levels_.pop_back();
    if (broken)
        out_ += "\n" + std::string(levels_.size() * 2, ' ');
    out_ += c;
}

void JsonWriter::begin_object()
{
    open('{', false);
}
void JsonWriter::end_object()
{
    close('}');
}
void JsonWriter::begin_array(bool broken)
{
    open('[', broken);
}
void JsonWriter::end_array()
{
    close(']');
}

void JsonWriter::key(std::string_view name)
{
    string(name);
    out_ += ": ";
    after_key_ = true;
}

void JsonWriter::string(std::string_view text)
{
    before();
    out_ += '"';
    for (const char c : text)
    {
        switch (c)
        {
        case '"':
            out_ += "\\\"";
            break;
        case '\\':
            out_ += "\\\\";
            break;
        case '\n':
            out_ += "\\n";
            break;
        case '\r':
            out_ += "\\r";
            break;
        case '\t':
            out_ += "\\t";
            break;
        default:
            if (static_cast<unsigned char>(c) < 0x20)
            {
                static const char digits[] = "0123456789abcdef";
                out_ += "\\u00";
                out_ += digits[static_cast<unsigned char>(c) >> 4];
                out_ += digits[static_cast<unsigned char>(c) & 15];
            }
            else
                out_ += c;
        }
    }
    out_ += '"';
}

void JsonWriter::integer(int64_t value)
{
    before();
    out_ += std::to_string(value);
}

void JsonWriter::boolean(bool value)
{
    before();
    out_ += value ? "true" : "false";
}

} // namespace ccf::schema
