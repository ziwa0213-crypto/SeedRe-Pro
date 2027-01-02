#pragma once
#include "../common/json_mini.h"

#include <windows.h>

#include <string>

namespace seedrecover::plugin {

struct PluginProcessOptions {
    std::wstring executable;
    std::wstring arguments;
    std::wstring workingDirectory;
    std::string expectedPluginId;
    DWORD connectTimeoutMs = 8000;
};

class PluginProcess {
public:
    PluginProcess() = default;
    ~PluginProcess();
    PluginProcess(const PluginProcess&) = delete;
    PluginProcess& operator=(const PluginProcess&) = delete;

    bool Start(const PluginProcessOptions& options, std::string& error);
    bool Request(const std::string& method, const json_mini::Json& params,
                 DWORD timeoutMs, json_mini::Json& result,
                 std::string& errorCode, std::string& error);
    bool Shutdown(DWORD timeoutMs = 5000);
    void Close();

private:
    bool Connect(const std::wstring& base, DWORD timeoutMs, std::string& error);
    bool ReadChunk(DWORD timeoutMs, std::string& error);
    bool Receive(const std::string& requestId, DWORD timeoutMs,
                 json_mini::Json& result, std::string& errorCode, std::string& error);
    void CloseHandles();

    HANDLE process_ = nullptr;
    HANDLE request_ = nullptr;
    HANDLE response_ = nullptr;
    HANDLE responseEvent_ = nullptr;
    std::string readBuffer_;
    unsigned long long sequence_ = 0;
    bool connected_ = false;
};

}  // namespace seedrecover::plugin
