#include "plugin_process.h"

#include <bcrypt.h>

#include <algorithm>
#include <vector>

namespace seedrecover::plugin {
namespace {

constexpr char kProtocol[] = "seedre-plugin-ipc-1";
constexpr DWORD kChunk = 65536;
constexpr size_t kMaxFrame = 1024 * 1024;

std::string LastErrorText(const char* what) {
    return std::string(what) + " error=" + std::to_string(GetLastError());
}

bool WriteAll(HANDLE handle, const std::string& text, std::string& error) {
    size_t at = 0;
    while (at < text.size()) {
        DWORD wrote = 0;
        const DWORD want = static_cast<DWORD>(std::min<size_t>(text.size() - at, 1u << 20));
        if (!WriteFile(handle, text.data() + at, want, &wrote, nullptr) || wrote == 0) {
            error = LastErrorText("plugin request write failed");
            return false;
        }
        at += wrote;
    }
    return true;
}

json_mini::Json String(const std::string& value) {
    json_mini::Json item;
    item.type = json_mini::Json::String;
    item.string = value;
    return item;
}

json_mini::Json Number(double value) {
    json_mini::Json item;
    item.type = json_mini::Json::Number;
    item.number = value;
    return item;
}

json_mini::Json Object() {
    json_mini::Json item;
    item.type = json_mini::Json::Object;
    return item;
}

bool OpenPipe(const std::wstring& name, DWORD access, DWORD flags, DWORD timeoutMs,
              HANDLE& out, std::string& error) {
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    for (;;) {
        out = CreateFileW(name.c_str(), access, 0, nullptr, OPEN_EXISTING, flags, nullptr);
        if (out != INVALID_HANDLE_VALUE) return true;
        const DWORD code = GetLastError();
        if (GetTickCount64() >= deadline) {
            error = "plugin pipe connect timeout: " + std::to_string(code);
            return false;
        }
        if (code == ERROR_PIPE_BUSY) WaitNamedPipeW(name.c_str(), 50);
        else Sleep(50);
    }
}

bool RandomPipeNonce(std::wstring& out, std::string& error) {
    unsigned char bytes[16] = {};
    if (BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        error = "cannot generate plugin pipe nonce";
        return false;
    }
    static const wchar_t kHex[] = L"0123456789abcdef";
    out.assign(32, L'0');
    for (size_t i = 0; i < sizeof(bytes); ++i) {
        out[i * 2] = kHex[(bytes[i] >> 4) & 0x0f];
        out[i * 2 + 1] = kHex[bytes[i] & 0x0f];
    }
    return true;
}

bool VerifyPipeServer(HANDLE pipe, HANDLE process, const char* name, std::string& error) {
    if (!pipe || !process) {
        error = std::string(name) + " plugin pipe handle is missing";
        return false;
    }
    const DWORD expected = GetProcessId(process);
    DWORD actual = 0;
    if (!expected || !GetNamedPipeServerProcessId(pipe, &actual) || actual != expected) {
        error = std::string(name) + " plugin pipe server identity mismatch";
        return false;
    }
    return true;
}

}  // namespace

PluginProcess::~PluginProcess() { Close(); }

bool PluginProcess::Start(const PluginProcessOptions& options, std::string& error) {
    Close();
    error.clear();
    if (options.executable.empty()) {
        error = "plugin executable is empty";
        return false;
    }
    std::wstring nonce;
    if (!RandomPipeNonce(nonce, error)) return false;
    const std::wstring base = L"\\\\.\\pipe\\SeedRecover.Plugin." +
                              std::to_wstring(GetCurrentProcessId()) + L"." + nonce;
    std::wstring command = L"\"" + options.executable + L"\"";
    if (!options.arguments.empty()) command += L" " + options.arguments;
    command += L" --plugin-pipe \"" + base + L"\"";
    std::vector<wchar_t> mutableCommand(command.begin(), command.end());
    mutableCommand.push_back(L'\0');
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    const wchar_t* directory = options.workingDirectory.empty() ? nullptr : options.workingDirectory.c_str();
    if (!CreateProcessW(options.executable.c_str(), mutableCommand.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, directory, &startup, &process)) {
        error = LastErrorText("cannot start plugin");
        return false;
    }
    CloseHandle(process.hThread);
    process_ = process.hProcess;
    responseEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!responseEvent_ || !Connect(base, options.connectTimeoutMs, error)) {
        Close();
        return false;
    }
    connected_ = true;
    json_mini::Json params = Object();
    json_mini::Json hello;
    std::string code;
    if (!Request("hello", params, options.connectTimeoutMs, hello, code, error)) {
        Close();
        return false;
    }
    const json_mini::Json* protocol = hello.get("protocol");
    const json_mini::Json* plugin = hello.get("plugin_id");
    if (!protocol || protocol->type != json_mini::Json::String || protocol->string != kProtocol) {
        error = "plugin protocol mismatch";
        Close();
        return false;
    }
    if (!options.expectedPluginId.empty() &&
        (!plugin || plugin->type != json_mini::Json::String || plugin->string != options.expectedPluginId)) {
        error = "plugin identity mismatch";
        Close();
        return false;
    }
    return true;
}

bool PluginProcess::Connect(const std::wstring& base, DWORD timeoutMs, std::string& error) {
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    for (;;) {
        HANDLE response = INVALID_HANDLE_VALUE;
        HANDLE request = INVALID_HANDLE_VALUE;
        if (!OpenPipe(base + L".rsp", GENERIC_READ,
                      FILE_FLAG_OVERLAPPED, timeoutMs, response, error)) return false;
        const DWORD remaining = GetTickCount64() >= deadline ? 0 : (DWORD)(deadline - GetTickCount64());
        if (!OpenPipe(base + L".req", GENERIC_WRITE, 0, remaining, request, error)) {
            CloseHandle(response);
            return false;
        }
        if (!VerifyPipeServer(response, process_, "response", error) ||
            !VerifyPipeServer(request, process_, "request", error)) {
            CloseHandle(response);
            CloseHandle(request);
            return false;
        }
        response_ = response;
        request_ = request;
        return true;
    }
}

bool PluginProcess::Request(const std::string& method, const json_mini::Json& params,
                            DWORD timeoutMs, json_mini::Json& result,
                            std::string& errorCode, std::string& error) {
    errorCode.clear();
    error.clear();
    if (!connected_ || !request_ || !response_) {
        error = "plugin process is not connected";
        return false;
    }
    const std::string requestId = std::to_string(++sequence_);
    json_mini::Json request = Object();
    request.object["protocol"] = String(kProtocol);
    request.object["kind"] = String("request");
    request.object["id"] = String(requestId);
    request.object["method"] = String(method);
    request.object["params"] = params.type == json_mini::Json::Object ? params : Object();
    request.object["deadline_ms"] = Number((double)timeoutMs);
    const std::string payload = json_mini::Serialize(request) + "\n";
    if (!WriteAll(request_, payload, error)) return false;
    return Receive(requestId, timeoutMs, result, errorCode, error);
}

bool PluginProcess::ReadChunk(DWORD timeoutMs, std::string& error) {
    OVERLAPPED overlapped{};
    overlapped.hEvent = responseEvent_;
    ResetEvent(responseEvent_);
    std::vector<unsigned char> buffer(kChunk);
    DWORD got = 0;
    BOOL ok = ReadFile(response_, buffer.data(), static_cast<DWORD>(buffer.size()), &got, &overlapped);
    if (!ok) {
        const DWORD code = GetLastError();
        if (code != ERROR_IO_PENDING) {
            error = "plugin response read failed: " + std::to_string(code);
            return false;
        }
        const DWORD wait = WaitForSingleObject(responseEvent_, timeoutMs);
        if (wait != WAIT_OBJECT_0) {
            CancelIoEx(response_, &overlapped);
            GetOverlappedResult(response_, &overlapped, &got, TRUE);
            error = wait == WAIT_TIMEOUT ? "plugin response timeout" : "plugin response wait failed";
            return false;
        }
        if (!GetOverlappedResult(response_, &overlapped, &got, FALSE)) {
            error = LastErrorText("plugin response completion failed");
            return false;
        }
    }
    if (!got) {
        error = "plugin response pipe closed";
        return false;
    }
    readBuffer_.append(reinterpret_cast<const char*>(buffer.data()), got);
    return true;
}

bool PluginProcess::Receive(const std::string& requestId, DWORD timeoutMs,
                            json_mini::Json& result, std::string& errorCode, std::string& error) {
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    for (;;) {
        const size_t newline = readBuffer_.find('\n');
        if (newline != std::string::npos) {
            if (newline > kMaxFrame) {
                error = "plugin response exceeds frame limit";
                return false;
            }
            const std::string line = readBuffer_.substr(0, newline);
            readBuffer_.erase(0, newline + 1);
            json_mini::Json reply;
            std::string parseError;
            if (!json_mini::Parse(line, reply, &parseError) || reply.type != json_mini::Json::Object) {
                error = "plugin returned invalid JSON";
                return false;
            }
            const json_mini::Json* protocol = reply.get("protocol");
            const json_mini::Json* id = reply.get("id");
            const json_mini::Json* kind = reply.get("kind");
            if (!protocol || protocol->type != json_mini::Json::String || protocol->string != kProtocol ||
                !id || id->type != json_mini::Json::String || id->string != requestId ||
                !kind || kind->type != json_mini::Json::String) {
                error = "plugin response envelope mismatch";
                return false;
            }
            if (kind->string == "event") continue;
            if (kind->string != "response") {
                error = "plugin response kind is invalid";
                return false;
            }
            const json_mini::Json* errorObject = reply.get("error");
            if (errorObject && errorObject->type == json_mini::Json::Object) {
                const json_mini::Json* code = errorObject->get("code");
                const json_mini::Json* message = errorObject->get("message");
                errorCode = code && code->type == json_mini::Json::String ? code->string : "plugin-error";
                error = message && message->type == json_mini::Json::String ? message->string : "plugin request failed";
                return false;
            }
            const json_mini::Json* value = reply.get("result");
            if (!value || value->type != json_mini::Json::Object) {
                error = "plugin response result must be an object";
                return false;
            }
            result = *value;
            return true;
        }
        if (readBuffer_.size() > kMaxFrame) {
            error = "plugin response exceeds frame limit";
            return false;
        }
        const ULONGLONG now = GetTickCount64();
        if (now >= deadline) {
            error = "plugin response timeout";
            return false;
        }
        if (!ReadChunk(static_cast<DWORD>(deadline - now), error)) return false;
    }
}

bool PluginProcess::Shutdown(DWORD timeoutMs) {
    if (!connected_) return true;
    json_mini::Json result;
    std::string code, error;
    Request("shutdown", Object(), timeoutMs, result, code, error);
    CloseHandles();
    connected_ = false;
    if (process_) {
        if (WaitForSingleObject(process_, timeoutMs) == WAIT_TIMEOUT) {
            TerminateProcess(process_, 0);
            WaitForSingleObject(process_, timeoutMs);
        }
        CloseHandle(process_);
        process_ = nullptr;
    }
    return true;
}

void PluginProcess::CloseHandles() {
    if (request_) { CloseHandle(request_); request_ = nullptr; }
    if (response_) { CloseHandle(response_); response_ = nullptr; }
    if (responseEvent_) { CloseHandle(responseEvent_); responseEvent_ = nullptr; }
    readBuffer_.clear();
}

void PluginProcess::Close() {
    CloseHandles();
    connected_ = false;
    if (process_) {
        if (WaitForSingleObject(process_, 100) == WAIT_TIMEOUT) TerminateProcess(process_, 0);
        WaitForSingleObject(process_, 1000);
        CloseHandle(process_);
        process_ = nullptr;
    }
}

}  // namespace seedrecover::plugin
