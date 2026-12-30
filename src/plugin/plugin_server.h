#pragma once
#include "../common/json_mini.h"

#include <functional>
#include <string>

namespace seedrecover::plugin {

struct PluginReply {
    bool success = true;
    json_mini::Json result;
    std::string errorCode;
    std::string errorMessage;
    bool close = false;

    PluginReply();
};

using PluginHandler = std::function<PluginReply(const json_mini::Json& request)>;

// Serve one host connection on <base>.req / <base>.rsp until a handler asks to close.
bool ServePluginPipes(const std::wstring& base, const PluginHandler& handler, std::string& error);

}  // namespace seedrecover::plugin
