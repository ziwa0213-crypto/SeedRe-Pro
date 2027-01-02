#include "plugin_manifest.h"

#include "../common/json_mini.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <set>

namespace seedrecover::plugin {
namespace {

using json_mini::Json;

const Json* Member(const Json& object, const char* key) {
    return object.get(key);
}

bool NonEmptyString(const Json* value, std::string* out = nullptr) {
    if (!value || value->type != Json::String || value->string.empty()) return false;
    if (out) *out = value->string;
    return true;
}

bool StringArray(const Json* value, std::vector<std::string>& out,
                 const std::initializer_list<const char*>& allowed = {}) {
    if (!value || value->type != Json::Array || value->array.empty()) return false;
    out.clear();
    for (const Json& item : value->array) {
        if (item.type != Json::String || item.string.empty()) return false;
        if (allowed.size() != 0 &&
            std::find_if(allowed.begin(), allowed.end(), [&](const char* name) {
                return item.string == name;
            }) == allowed.end()) return false;
        out.push_back(item.string);
    }
    return true;
}

bool UniqueStrings(const std::vector<std::string>& values) {
    std::set<std::string> seen;
    for (const auto& value : values)
        if (!seen.insert(value).second) return false;
    return true;
}

bool LocalizedText(const Json* value) {
    if (!value || value->type != Json::Object || value->object.empty()) return false;
    for (const auto& item : value->object)
        if (item.first.size() != 2 && item.first.size() != 5) return false;
    for (const auto& item : value->object)
        if (item.second.type != Json::String || item.second.string.empty()) return false;
    return true;
}

bool IsLowerHex64(const std::string& value) {
    if (value.size() != 64) return false;
    return std::all_of(value.begin(), value.end(), [](unsigned char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

bool SafeRelative(const std::string& path) {
    if (path.empty() || path[0] == '/' || path.find('\\') != std::string::npos ||
        path.find(':') != std::string::npos) return false;
    size_t at = 0;
    while (at <= path.size()) {
        const size_t next = path.find('/', at);
        const std::string part = path.substr(at, next == std::string::npos ? std::string::npos : next - at);
        if (part.empty() || part == "." || part == "..") return false;
        if (next == std::string::npos) break;
        at = next + 1;
    }
    return true;
}

bool Semver(const std::string& value, int* a = nullptr, int* b = nullptr, int* c = nullptr) {
    int parts[3] = {};
    size_t at = 0;
    for (int i = 0; i < 3; ++i) {
        if (at >= value.size() || !std::isdigit((unsigned char)value[at])) return false;
        while (at < value.size() && std::isdigit((unsigned char)value[at])) {
            const int digit = value[at++] - '0';
            if (parts[i] > 100000) return false;
            parts[i] = parts[i] * 10 + digit;
        }
        if (i < 2 && (at >= value.size() || value[at++] != '.')) return false;
    }
    if (at < value.size()) {
        if (value[at++] != '-' || at >= value.size()) return false;
        for (; at < value.size(); ++at) {
            const unsigned char c = (unsigned char)value[at];
            if (!(std::isalnum(c) || c == '.' || c == '-')) return false;
        }
    }
    if (a) *a = parts[0];
    if (b) *b = parts[1];
    if (c) *c = parts[2];
    return true;
}

bool VersionLess(const std::string& left, const std::string& right) {
    int la = 0, lb = 0, lc = 0, ra = 0, rb = 0, rc = 0;
    if (!Semver(left, &la, &lb, &lc) || !Semver(right, &ra, &rb, &rc)) return false;
    if (la != ra) return la < ra;
    if (lb != rb) return lb < rb;
    return lc < rc;
}

bool ReadFileBytes(const std::wstring& path, std::string& out, std::string& error) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = "cannot open manifest, error=" + std::to_string(GetLastError());
        return false;
    }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 || size.QuadPart > 1024 * 1024) {
        CloseHandle(file);
        error = "manifest must be 1 byte to 1 MiB";
        return false;
    }
    out.resize(static_cast<size_t>(size.QuadPart));
    size_t at = 0;
    while (at < out.size()) {
        const DWORD want = static_cast<DWORD>(std::min<size_t>(out.size() - at, 1u << 20));
        DWORD got = 0;
        if (!ReadFile(file, &out[at], want, &got, nullptr) || got == 0) {
            CloseHandle(file);
            error = "cannot read manifest";
            return false;
        }
        at += got;
    }
    CloseHandle(file);
    return true;
}

}  // namespace

bool ParseManifest(const std::string& json, Manifest& out, std::string& error) {
    out = Manifest();
    error.clear();
    Json root;
    std::string parseError;
    if (!json_mini::Parse(json, root, &parseError) || root.type != Json::Object) {
        error = "manifest is not a valid JSON object";
        return false;
    }
    if (!NonEmptyString(Member(root, "schema"), &out.schema) || out.schema != "seedre-plugin-manifest-1") {
        error = "schema must be seedre-plugin-manifest-1";
        return false;
    }
    if (!NonEmptyString(Member(root, "id"), &out.id) || out.id.size() < 3 || out.id.size() > 64 ||
        !std::all_of(out.id.begin(), out.id.end(), [](unsigned char c) {
            return std::isalnum(c) || c == '.' || c == '_' || c == '-';
        })) {
        error = "invalid plugin id";
        return false;
    }
    if (!LocalizedText(Member(root, "display_name")) ||
        !NonEmptyString(Member(root, "publisher"), &out.publisher) ||
        !NonEmptyString(Member(root, "version"), &out.version) || !Semver(out.version)) {
        error = "invalid display_name, publisher or version";
        return false;
    }
    const Json* hostApi = Member(root, "host_api");
    if (!hostApi || hostApi->type != Json::Object ||
        !NonEmptyString(Member(*hostApi, "min"), &out.hostApiMin) ||
        !NonEmptyString(Member(*hostApi, "max_exclusive"), &out.hostApiMaxExclusive) ||
        !Semver(out.hostApiMin) || !Semver(out.hostApiMaxExclusive) ||
        !VersionLess(out.hostApiMin, out.hostApiMaxExclusive)) {
        error = "invalid host_api range";
        return false;
    }
    const Json* platform = Member(root, "platform");
    if (!platform || platform->type != Json::Object ||
        !StringArray(Member(*platform, "os"), out.os, {"win7", "win10", "win11", "pe"}) ||
        !StringArray(Member(*platform, "arch"), out.arch, {"x86", "x64"}) ||
        !UniqueStrings(out.os) || !UniqueStrings(out.arch)) {
        error = "invalid platform";
        return false;
    }
    if (!StringArray(Member(root, "roles"), out.roles,
                     {"feature", "ui", "service", "boot-provider", "management"}) ||
        !UniqueStrings(out.roles)) {
        error = "invalid roles";
        return false;
    }
    const Json* entry = Member(root, "entry");
    if (!entry || entry->type != Json::Object ||
        !NonEmptyString(Member(*entry, "kind"), &out.entryKind) || out.entryKind != "process" ||
        !NonEmptyString(Member(*entry, "path"), &out.entryPath) || !SafeRelative(out.entryPath) ||
        !NonEmptyString(Member(*entry, "sha256"), &out.entrySha256) || !IsLowerHex64(out.entrySha256) ||
        !NonEmptyString(Member(*entry, "protocol"), &out.protocol) ||
        out.protocol != "seedre-plugin-ipc-1") {
        error = "invalid entry";
        return false;
    }
    if (!StringArray(Member(root, "capabilities"), out.capabilities,
                     {"ui.commands", "job.submit", "plugin.storage", "disk.plan", "boot.request",
                      "service.install", "network.listen", "network.client"}) ||
        !UniqueStrings(out.capabilities)) {
        error = "invalid capabilities";
        return false;
    }
    const Json* data = Member(root, "data");
    if (!data || data->type != Json::Object || !NonEmptyString(Member(*data, "root"), &out.dataRoot) ||
        !SafeRelative(out.dataRoot) || out.dataRoot.find('/') != std::string::npos ||
        !NonEmptyString(Member(*data, "uninstall"), &out.dataUninstall) ||
        (out.dataUninstall != "preserve" && out.dataUninstall != "remove-plugin-data")) {
        error = "invalid data policy";
        return false;
    }
    const Json* boot = Member(root, "boot");
    if (boot) {
        if (boot->type != Json::Object || !NonEmptyString(Member(*boot, "job_schema"), &out.bootJobSchema)) {
            error = "invalid boot object";
            return false;
        }
        const Json* payloads = Member(*boot, "payloads");
        if (!payloads || payloads->type != Json::Array || payloads->array.empty()) {
            error = "boot payloads missing";
            return false;
        }
        std::set<std::string> ids;
        for (const Json& item : payloads->array) {
            if (item.type != Json::Object) { error = "invalid boot payload"; return false; }
            Payload payload;
            if (!NonEmptyString(Member(item, "id"), &payload.id) || !ids.insert(payload.id).second ||
                !NonEmptyString(Member(item, "path"), &payload.path) || !SafeRelative(payload.path) ||
                !NonEmptyString(Member(item, "sha256"), &payload.sha256) || !IsLowerHex64(payload.sha256)) {
                error = "invalid boot payload";
                return false;
            }
            out.payloads.push_back(std::move(payload));
        }
        out.hasBoot = true;
    }
    const bool bootProvider = std::find(out.roles.begin(), out.roles.end(), "boot-provider") != out.roles.end();
    const bool bootRequest = std::find(out.capabilities.begin(), out.capabilities.end(), "boot.request") !=
                             out.capabilities.end();
    if (bootProvider && (!bootRequest || !out.hasBoot || out.payloads.empty())) {
        error = "boot-provider requires boot.request and payloads";
        return false;
    }
    const Json* commands = Member(root, "commands");
    if (commands) {
        if (commands->type != Json::Array) { error = "commands must be an array"; return false; }
        std::set<std::string> ids;
        for (const Json& item : commands->array) {
            if (item.type != Json::Object) { error = "invalid command"; return false; }
            Command command;
            const Json* title = Member(item, "title");
            if (!NonEmptyString(Member(item, "id"), &command.id) || !ids.insert(command.id).second ||
                !LocalizedText(title) ||
                !NonEmptyString(Member(item, "mode"), &command.mode) ||
                !NonEmptyString(Member(item, "risk"), &command.risk)) {
                error = "invalid command";
                return false;
            }
            const Json* titleZh = title->get("zh-CN");
            const Json* titleEn = title->get("en-US");
            if (titleZh && titleZh->type == Json::String) command.titleZh = titleZh->string;
            if (titleEn && titleEn->type == Json::String) command.titleEn = titleEn->string;
            const Json* payloadId = Member(item, "payload_id");
            if (payloadId) {
                if (payloadId->type != Json::String || payloadId->string.empty()) {
                    error = "command payload_id must be a non-empty string";
                    return false;
                }
                command.payloadId = payloadId->string;
            }
            const Json* elevation = Member(item, "requires_elevation");
            const Json* reboot = Member(item, "requires_reboot");
            if (!elevation || elevation->type != Json::Bool || !reboot || reboot->type != Json::Bool) {
                error = "invalid command flags";
                return false;
            }
            command.requiresElevation = elevation->boolean;
            command.requiresReboot = reboot->boolean;
            const bool requiresBootPayload =
                command.mode == "write" || command.requiresElevation ||
                command.requiresReboot;
            if (requiresBootPayload) {
                if (!out.hasBoot || command.payloadId.empty()) {
                    error = "write or elevated command requires a declared boot payload_id";
                    return false;
                }
                const auto payload = std::find_if(
                    out.payloads.begin(), out.payloads.end(),
                    [&](const Payload& entry) {
                        return entry.id == command.payloadId;
                    });
                if (payload == out.payloads.end()) {
                    error = "command payload_id is not declared in boot.payloads";
                    return false;
                }
            }
            out.commands.push_back(std::move(command));
        }
    }
    return true;
}

bool LoadManifestFile(const std::wstring& path, Manifest& out, std::string& error) {
    std::string bytes;
    if (!ReadFileBytes(path, bytes, error)) return false;
    return ParseManifest(bytes, out, error);
}

bool HostApiCompatible(const std::string& min, const std::string& maxExclusive,
                       const std::string& hostApi) {
    if (!Semver(min) || !Semver(maxExclusive) || !Semver(hostApi)) return false;
    return !VersionLess(hostApi, min) && VersionLess(hostApi, maxExclusive);
}

}  // namespace seedrecover::plugin
