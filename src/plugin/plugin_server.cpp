#include "plugin_server.h"

#include <windows.h>
#include <sddl.h>

#include <algorithm>
#include <exception>
#include <vector>

namespace seedrecover::plugin {
namespace {

constexpr char kProtocol[] = "seedre-plugin-ipc-1";
constexpr size_t kMaxFrame = 1024 * 1024;
using json_mini::Json;

#ifndef PIPE_REJECT_REMOTE_CLIENTS
#define PIPE_REJECT_REMOTE_CLIENTS 0x00000008
#endif

Json String(const std::string& value) {
    Json item;
    item.type = Json::String;
    item.string = value;
    return item;
}

Json Object() {
    Json item;
    item.type = Json::Object;
    return item;
}

bool WriteAll(HANDLE pipe, const std::string& data, std::string& error) {
    size_t at = 0;
    while (at < data.size()) {
        DWORD wrote = 0;
        const DWORD want = static_cast<DWORD>(std::min<size_t>(data.size() - at, 1u << 20));
        if (!WriteFile(pipe, data.data() + at, want, &wrote, nullptr) || wrote == 0) {
            error = "plugin response write failed, error=" + std::to_string(GetLastError());
            return false;
        }
        at += wrote;
    }
    return true;
}

bool ReadLine(HANDLE pipe, std::string& buffer, std::string& line, std::string& error) {
    for (;;) {
        const size_t at = buffer.find('\n');
        if (at != std::string::npos) {
            if (at > kMaxFrame) {
                error = "plugin request exceeds frame limit";
                return false;
            }
            line = buffer.substr(0, at);
            buffer.erase(0, at + 1);
            return true;
        }
        if (buffer.size() > kMaxFrame) {
            error = "plugin request exceeds frame limit";
            return false;
        }
        char chunk[4096];
        DWORD got = 0;
        if (!ReadFile(pipe, chunk, sizeof chunk, &got, nullptr) || !got) {
            error = "plugin request pipe closed";
            return false;
        }
        buffer.append(chunk, got);
    }
}

bool Connect(HANDLE pipe, std::string& error) {
    if (ConnectNamedPipe(pipe, nullptr)) return true;
    const DWORD code = GetLastError();
    if (code == ERROR_PIPE_CONNECTED) return true;
    error = "plugin pipe connect failed, error=" + std::to_string(code);
    return false;
}

bool MakePipeSecurityDescriptor(PSECURITY_DESCRIPTOR& descriptor, std::string& error) {
    descriptor = nullptr;
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        error = "cannot open process token for plugin pipe: " + std::to_string(GetLastError());
        return false;
    }
    DWORD needed = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &needed);
    if (needed == 0) {
        error = "cannot size plugin pipe token user: " + std::to_string(GetLastError());
        CloseHandle(token);
        return false;
    }
    std::vector<unsigned char> buffer(needed);
    if (!GetTokenInformation(token, TokenUser, buffer.data(), needed, &needed)) {
        error = "cannot read plugin pipe token user: " + std::to_string(GetLastError());
        CloseHandle(token);
        return false;
    }
    CloseHandle(token);
    const PSID sid = reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid;
    LPWSTR sidText = nullptr;
    if (!ConvertSidToStringSidW(sid, &sidText) || !sidText) {
        error = "cannot format plugin pipe user SID: " + std::to_string(GetLastError());
        if (sidText) LocalFree(sidText);
        return false;
    }
    const std::wstring sddl = L"D:P(A;;GA;;;SY)(A;;GA;;;" + std::wstring(sidText) + L")";
    LocalFree(sidText);
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr)) {
        error = "cannot build plugin pipe security descriptor: " + std::to_string(GetLastError());
        return false;
    }
    return true;
}

bool ValidRequestEnvelope(const Json& request, std::string& error) {
    const Json* protocol = request.get("protocol");
    const Json* kind = request.get("kind");
    const Json* id = request.get("id");
    const Json* method = request.get("method");
    if (!protocol || protocol->type != Json::String || protocol->string != kProtocol) {
        error = "plugin protocol mismatch";
        return false;
    }
    if (!kind || kind->type != Json::String || kind->string != "request") {
        error = "plugin request kind is invalid";
        return false;
    }
    if (!id || id->type != Json::String) {
        error = "plugin request id is missing";
        return false;
    }
    if (!method || method->type != Json::String || method->string.empty()) {
        error = "plugin request method is missing";
        return false;
    }
    return true;
}

}  // namespace

PluginReply::PluginReply() { result = Object(); }

bool ServePluginPipes(const std::wstring& base, const PluginHandler& handler, std::string& error) {
    error.clear();
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!MakePipeSecurityDescriptor(descriptor, error)) return false;
    SECURITY_ATTRIBUTES attributes{};
    attributes.nLength = sizeof(attributes);
    attributes.lpSecurityDescriptor = descriptor;
    attributes.bInheritHandle = FALSE;
    const DWORD mode = PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT |
                       PIPE_REJECT_REMOTE_CLIENTS;
    HANDLE requestPipe = CreateNamedPipeW((base + L".req").c_str(), PIPE_ACCESS_INBOUND, mode,
                                          1, 65536, 65536, 0, &attributes);
    HANDLE responsePipe = CreateNamedPipeW((base + L".rsp").c_str(), PIPE_ACCESS_OUTBOUND, mode,
                                           1, 65536, 65536, 0, &attributes);
    LocalFree(descriptor);
    if (requestPipe == INVALID_HANDLE_VALUE || responsePipe == INVALID_HANDLE_VALUE) {
        error = "cannot create plugin pipes, error=" + std::to_string(GetLastError());
        if (requestPipe != INVALID_HANDLE_VALUE) CloseHandle(requestPipe);
        if (responsePipe != INVALID_HANDLE_VALUE) CloseHandle(responsePipe);
        return false;
    }
    bool ok = Connect(requestPipe, error) && Connect(responsePipe, error);
    std::string inputBuffer;
    while (ok) {
        std::string line;
        if (!ReadLine(requestPipe, inputBuffer, line, error)) break;
        Json request;
        std::string parseError;
        if (!json_mini::Parse(line, request, &parseError) || request.type != Json::Object) {
            Json reply = Object();
            reply.object["protocol"] = String(kProtocol);
            reply.object["kind"] = String("response");
            reply.object["id"] = String("");
            Json bad = Object();
            bad.object["code"] = String("protocol-error");
            bad.object["message"] = String("invalid JSON request");
            reply.object["error"] = bad;
            WriteAll(responsePipe, json_mini::Serialize(reply) + "\n", error);
            break;
        }
        PluginReply handled;
        std::string envelopeError;
        if (!ValidRequestEnvelope(request, envelopeError)) {
            handled.success = false;
            handled.errorCode = "protocol-error";
            handled.errorMessage = envelopeError;
        } else {
            try {
                handled = handler(request);
            } catch (const std::exception& exc) {
                handled.success = false;
                handled.errorCode = "internal-error";
                handled.errorMessage = exc.what();
            }
        }
        const Json* idValue = request.get("id");
        const std::string id = idValue && idValue->type == Json::String ? idValue->string : "";
        Json reply = Object();
        reply.object["protocol"] = String(kProtocol);
        reply.object["kind"] = String("response");
        reply.object["id"] = String(id);
        if (handled.success) {
            reply.object["result"] = handled.result.type == Json::Object ? handled.result : Object();
        } else {
            Json rejection = Object();
            rejection.object["code"] = String(handled.errorCode.empty() ? "plugin-error" : handled.errorCode);
            rejection.object["message"] = String(handled.errorMessage.empty() ? "plugin request failed" : handled.errorMessage);
            reply.object["error"] = rejection;
        }
        if (!WriteAll(responsePipe, json_mini::Serialize(reply) + "\n", error)) break;
        if (handled.close) break;
    }
    CloseHandle(requestPipe);
    CloseHandle(responsePipe);
    return ok && error.empty();
}

}  // namespace seedrecover::plugin
