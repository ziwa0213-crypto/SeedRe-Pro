#pragma once
#include <map>
#include <string>
#include <vector>

namespace seedrecover::json_mini {

struct Json {
    enum Type { Null, Bool, Number, String, Array, Object } type = Null;
    bool boolean = false;
    double number = 0;
    std::string string;
    std::vector<Json> array;
    std::map<std::string, Json> object;

    const Json* get(const std::string& key) const {
        if (type != Object) return nullptr;
        auto it = object.find(key);
        return it == object.end() ? nullptr : &it->second;
    }
};

// Strict UTF-8 JSON. A leading UTF-8 BOM is accepted; trailing non-space data is rejected.
bool Parse(const std::string& text, Json& root, std::string* error = nullptr);
std::string Serialize(const Json& value);

}  // namespace seedrecover::json_mini
