#include "json_mini.h"

#include <cstdlib>
#include <iomanip>
#include <sstream>

namespace seedrecover::json_mini {
namespace {

void AppendUtf8(std::string& out, unsigned cp) {
    if (cp <= 0x7F) out.push_back((char)cp);
    else if (cp <= 0x7FF) {
        out.push_back((char)(0xC0 | (cp >> 6)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back((char)(0xE0 | (cp >> 12)));
        out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    } else {
        out.push_back((char)(0xF0 | (cp >> 18)));
        out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back((char)(0x80 | (cp & 0x3F)));
    }
}

struct JsonParser {
    const std::string& s;
    size_t i = 0;
    bool ok = true;

    explicit JsonParser(const std::string& text) : s(text) {}
    void ws() {
        while (i < s.size() &&
               (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n'))
            ++i;
    }
    bool eat(char c) {
        ws();
        if (i >= s.size() || s[i] != c) return ok = false;
        ++i;
        return true;
    }
    bool hex4(unsigned& v) {
        v = 0;
        for (int n = 0; n < 4; ++n) {
            if (i >= s.size()) return false;
            const char c = s[i++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
            else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
            else return false;
        }
        return true;
    }
    bool string(std::string& out) {
        out.clear();
        if (!eat('"')) return false;
        while (i < s.size()) {
            const unsigned char c = (unsigned char)s[i++];
            if (c == '"') return true;
            if (c == '\\') {
                if (i >= s.size()) return ok = false;
                const char e = s[i++];
                switch (e) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        unsigned cp = 0;
                        if (!hex4(cp)) return ok = false;
                        if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 <= s.size() &&
                            s[i] == '\\' && s[i + 1] == 'u') {
                            i += 2;
                            unsigned lo = 0;
                            if (!hex4(lo)) return ok = false;
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        }
                        AppendUtf8(out, cp);
                        break;
                    }
                    default: return ok = false;
                }
            } else {
                out.push_back((char)c);
            }
        }
        return ok = false;
    }
    bool value(Json& v) {
        ws();
        if (i >= s.size()) return ok = false;
        if (s[i] == '{') {
            v.type = Json::Object;
            ++i;
            ws();
            if (i < s.size() && s[i] == '}') { ++i; return true; }
            for (;;) {
                std::string key;
                if (!string(key) || !eat(':')) return false;
                Json child;
                if (!value(child)) return false;
                v.object.emplace(std::move(key), std::move(child));
                ws();
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == '}') { ++i; return true; }
                return ok = false;
            }
        }
        if (s[i] == '[') {
            v.type = Json::Array;
            ++i;
            ws();
            if (i < s.size() && s[i] == ']') { ++i; return true; }
            for (;;) {
                Json child;
                if (!value(child)) return false;
                v.array.push_back(std::move(child));
                ws();
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == ']') { ++i; return true; }
                return ok = false;
            }
        }
        if (s[i] == '"') {
            v.type = Json::String;
            return string(v.string);
        }
        if (s.compare(i, 4, "true") == 0) {
            i += 4; v.type = Json::Bool; v.boolean = true; return true;
        }
        if (s.compare(i, 5, "false") == 0) {
            i += 5; v.type = Json::Bool; v.boolean = false; return true;
        }
        if (s.compare(i, 4, "null") == 0) {
            i += 4; v.type = Json::Null; return true;
        }
        char* end = nullptr;
        const char* begin = s.c_str() + i;
        const double n = std::strtod(begin, &end);
        if (end == begin) return ok = false;
        i += (size_t)(end - begin);
        v.type = Json::Number;
        v.number = n;
        return true;
    }
    bool parse(Json& root) {
        if (!value(root)) return false;
        ws();
        return i == s.size();
    }
};

}  // namespace

bool Parse(const std::string& text, Json& root, std::string* error) {
    root = Json();
    size_t start = 0;
    if (text.size() >= 3 && (unsigned char)text[0] == 0xEF &&
        (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF)
        start = 3;
    const std::string body = text.substr(start);
    JsonParser parser(body);
    if (!parser.parse(root)) {
        if (error) *error = "invalid JSON";
        root = Json();
        return false;
    }
    return true;
}

namespace {

void Escape(std::string& out, const std::string& value) {
    static constexpr char hex[] = "0123456789abcdef";
    out.push_back('"');
    for (unsigned char c : value) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    out += "\\u00";
                    out.push_back(hex[c >> 4]);
                    out.push_back(hex[c & 15]);
                } else {
                    out.push_back((char)c);
                }
        }
    }
    out.push_back('"');
}

void Write(std::string& out, const Json& value) {
    switch (value.type) {
        case Json::Null: out += "null"; break;
        case Json::Bool: out += value.boolean ? "true" : "false"; break;
        case Json::Number: {
            std::ostringstream number;
            number << std::setprecision(17) << value.number;
            out += number.str();
            break;
        }
        case Json::String: Escape(out, value.string); break;
        case Json::Array:
            out.push_back('[');
            for (size_t i = 0; i < value.array.size(); ++i) {
                if (i) out.push_back(',');
                Write(out, value.array[i]);
            }
            out.push_back(']');
            break;
        case Json::Object:
            out.push_back('{');
            for (auto it = value.object.begin(); it != value.object.end(); ++it) {
                if (it != value.object.begin()) out.push_back(',');
                Escape(out, it->first);
                out.push_back(':');
                Write(out, it->second);
            }
            out.push_back('}');
            break;
    }
}

}  // namespace

std::string Serialize(const Json& value) {
    std::string out;
    Write(out, value);
    return out;
}

}  // namespace seedrecover::json_mini
