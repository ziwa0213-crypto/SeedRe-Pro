#include "plugin_ops.h"

#include "../common/pathutil.h"
#include "../plugin/boot_broker.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <set>

namespace seedrecover {
namespace {

constexpr unsigned long long kMaxTrustFile = 64ull * 1024ull;

std::string TrimAscii(const std::string& input) {
    size_t begin = 0, end = input.size();
    while (begin < end &&
           (input[begin] == ' ' || input[begin] == '\t' || input[begin] == '\r'))
        ++begin;
    while (end > begin &&
           (input[end - 1] == ' ' || input[end - 1] == '\t' || input[end - 1] == '\r'))
        --end;
    return input.substr(begin, end - begin);
}

bool NormalizePin(const std::string& input, std::string& out) {
    if (input.size() != 64) return false;
    out.resize(64);
    for (size_t i = 0; i < input.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(input[i]);
        if (c >= 'A' && c <= 'F') c = static_cast<unsigned char>(c - 'A' + 'a');
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
        out[i] = static_cast<char>(c);
    }
    return true;
}

}  // namespace

bool DefaultPluginHostPaths(PluginHostPaths& out, std::string& error) {
    out = {};
    error.clear();
    const std::wstring home = ProductRootDir();
    if (home.empty()) {
        error = "product root directory is unavailable";
        return false;
    }
    out.pluginsRoot = JoinPath(home, L"Plugins");
    out.trustFile = JoinPath(home, L"plugin-signers.txt");
    out.brokerStateFile = JoinPath(JoinPath(home, L"State"), L"boot-broker.json");
    return true;
}

bool LoadPluginTrustPins(const std::wstring& path,
                         std::vector<std::string>& pins, bool& exists,
                         std::string& error) {
    pins.clear();
    exists = false;
    error.clear();
    if (path.empty()) {
        error = "plugin signer trust path is empty";
        return false;
    }
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING,
                              FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN,
                              nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD code = GetLastError();
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND)
            return true;
        error = "cannot open plugin signer trust file, error=" +
                std::to_string(code);
        return false;
    }
    FILE_ATTRIBUTE_TAG_INFO attrs{};
    LARGE_INTEGER size{};
    bool ok = GetFileInformationByHandleEx(file, FileAttributeTagInfo, &attrs,
                                           sizeof(attrs)) &&
              (attrs.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0 &&
              (attrs.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 &&
              GetFileSizeEx(file, &size) && size.QuadPart >= 0 &&
              static_cast<unsigned long long>(size.QuadPart) <= kMaxTrustFile;
    if (!ok) {
        CloseHandle(file);
        error = "plugin signer trust file is not a bounded plain file";
        return false;
    }
    exists = true;
    std::string text(static_cast<size_t>(size.QuadPart), '\0');
    size_t at = 0;
    while (ok && at < text.size()) {
        DWORD got = 0;
        const DWORD want = static_cast<DWORD>(
            std::min<size_t>(text.size() - at, 4096));
        ok = ReadFile(file, text.data() + at, want, &got, nullptr) && got != 0;
        at += got;
    }
    CloseHandle(file);
    if (!ok) {
        error = "cannot read plugin signer trust file";
        return false;
    }
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF)
        text.erase(0, 3);

    std::set<std::string> unique;
    size_t lineNo = 0;
    for (size_t pos = 0; pos <= text.size();) {
        const size_t end = text.find('\n', pos);
        std::string line = text.substr(
            pos, end == std::string::npos ? std::string::npos : end - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        ++lineNo;
        const std::string trimmed = TrimAscii(line);
        if (trimmed.empty() || trimmed[0] == '#') {
            if (end == std::string::npos) break;
            pos = end + 1;
            continue;
        }
        std::string normalized;
        if (!NormalizePin(trimmed, normalized)) {
            error = "plugin signer trust file line " +
                    std::to_string(lineNo) + " is not a SHA-256 fingerprint";
            return false;
        }
        if (unique.insert(normalized).second)
            pins.push_back(normalized);
        if (end == std::string::npos) break;
        pos = end + 1;
    }
    return true;
}

bool EnsureNoActivePluginBootLease(std::string& detail) {
    const std::wstring state = plugin::DefaultBootBrokerStateFile();
    if (state.empty()) {
        detail = "product-root Boot Broker path is unavailable";
        return false;
    }
    return EnsureNoActivePluginBootLeaseAt(state, detail);
}

bool EnsureNoActivePluginBootLeaseAt(const std::wstring& state,
                                     std::string& detail) {
    detail.clear();
    if (state.empty()) {
        detail = "Boot Broker state path is empty";
        return false;
    }
    const DWORD attrs = GetFileAttributesW(state.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        const DWORD code = GetLastError();
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND)
            return true;
        detail = "cannot inspect Boot Broker journal, error=" +
                 std::to_string(code);
        return false;
    }
    plugin::BootBroker broker({}, state);
    plugin::BootBrokerError be;
    if (!broker.Healthy(&be)) {
        detail = "Boot Broker is fail-closed: " + be.code + ": " + be.message;
        return false;
    }
    plugin::BootLease active;
    if (broker.ActiveLease(active)) {
        detail = "active boot lease " + active.leaseId + " is " + active.state +
                 " (plugin_owned=" + (active.pluginOwned ? "true" : "false") +
                 ")";
        return false;
    }
    return true;
}

}  // namespace seedrecover
