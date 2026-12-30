#include "plugin_host.h"
#include "plugin_process.h"

#include "../common/pathutil.h"
#include "../common/update.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <map>

namespace seedrecover::plugin {
namespace {

std::wstring FullPath(const std::wstring& path) {
    DWORD need = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
    if (!need) return path;
    std::wstring out(need, L'\0');
    const DWORD got = GetFullPathNameW(path.c_str(), need, &out[0], nullptr);
    if (!got || got >= need) return path;
    out.resize(got);
    return out;
}

bool Utf8ToWide(const std::string& text, std::wstring& out) {
    out.clear();
    if (text.empty()) return true;
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                         (int)text.size(), nullptr, 0);
    if (size <= 0) return false;
    out.resize((size_t)size);
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), (int)text.size(),
                               &out[0], size) == size;
}

bool SafeMember(const std::wstring& package, const std::string& relative,
                const std::string& expected, const std::string& label,
                std::vector<std::string>& reasons) {
    std::wstring wide;
    if (!Utf8ToWide(relative, wide)) {
        reasons.push_back(label + ": path is not valid UTF-8");
        return false;
    }
    std::replace(wide.begin(), wide.end(), L'/', L'\\');
    size_t at = 0;
    std::wstring current = package;
    while (at <= wide.size()) {
        const size_t next = wide.find(L'\\', at);
        const std::wstring part = wide.substr(at, next == std::wstring::npos ? std::wstring::npos : next - at);
        if (part.empty() || part == L"." || part == L"..") {
            reasons.push_back(label + ": unsafe package path");
            return false;
        }
        current = JoinPath(current, part);
        const DWORD attrs = GetFileAttributesW(current.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES) {
            reasons.push_back(label + ": file is missing");
            return false;
        }
        if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) {
            reasons.push_back(label + ": link or reparse point is not allowed");
            return false;
        }
        if (next == std::wstring::npos) break;
        if (!(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
            reasons.push_back(label + ": parent is not a directory");
            return false;
        }
        at = next + 1;
    }
    const DWORD attrs = GetFileAttributesW(current.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY)) {
        reasons.push_back(label + ": not a regular file");
        return false;
    }
    std::wstring verifyError;
    if (!VerifyFileSha256(current, expected, verifyError)) {
        reasons.push_back(label + ": sha256 differs or file is unreadable");
        return false;
    }
    return true;
}

bool PlainFile(const std::wstring& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES &&
           (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0 &&
           (attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
}

std::string LowerAscii(std::string text) {
    for (char& c : text)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

std::wstring DisabledMarkerPath(const std::wstring& root, const std::string& id) {
    return JoinPath(JoinPath(root, L".disabled"),
                    std::wstring(id.begin(), id.end()) + L".json");
}

bool JsonString(const json_mini::Json& object, const char* key, std::string& out) {
    const json_mini::Json* value = object.get(key);
    if (!value || value->type != json_mini::Json::String) return false;
    out = value->string;
    return true;
}

bool JsonBool(const json_mini::Json& object, const char* key, bool& out) {
    const json_mini::Json* value = object.get(key);
    if (!value || value->type != json_mini::Json::Bool) return false;
    out = value->boolean;
    return true;
}

bool LowerHex64(const std::string& value) {
    if (value.size() != 64) return false;
    return std::all_of(value.begin(), value.end(), [](unsigned char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

const Payload* FindPayload(const Manifest& manifest, const std::string& id) {
    const auto it = std::find_if(manifest.payloads.begin(), manifest.payloads.end(),
                                 [&](const Payload& payload) {
                                     return payload.id == id;
                                 });
    return it == manifest.payloads.end() ? nullptr : &*it;
}

bool AdvertisesBootWriteCommand(const json_mini::Json& description,
                                const std::string& commandId) {
    const json_mini::Json* commands = description.get("commands");
    if (!commands || commands->type != json_mini::Json::Array) return false;
    for (const auto& item : commands->array) {
        if (item.type != json_mini::Json::Object) continue;
        std::string id, mode, risk;
        bool elevation = false, reboot = false;
        if (!JsonString(item, "id", id) || id != commandId ||
            !JsonString(item, "mode", mode) || mode != "write" ||
            !JsonString(item, "risk", risk) || risk != "high" ||
            !JsonBool(item, "requires_elevation", elevation) || !elevation ||
            !JsonBool(item, "requires_reboot", reboot) || !reboot)
            continue;
        return true;
    }
    return false;
}

}  // namespace

bool InspectPluginPackage(const std::wstring& packageDir, const std::string& hostApi,
                          PluginRecord& out, std::string& error) {
    out = PluginRecord();
    error.clear();
    out.packageDir = packageDir;
    if (packageDir.empty()) {
        error = "package directory is empty";
        return false;
    }
    const DWORD packageAttrs = GetFileAttributesW(packageDir.c_str());
    if (packageAttrs == INVALID_FILE_ATTRIBUTES ||
        (packageAttrs & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (packageAttrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        error = "package path is not a plain directory";
        return false;
    }
    const std::wstring manifestPath = JoinPath(packageDir, L"manifest.json");
    if (!PlainFile(manifestPath)) {
        out.reasons.push_back("manifest: file is missing or not a regular file");
        return true;
    }
    std::string manifestError;
    if (!LoadManifestFile(manifestPath, out.manifest, manifestError)) {
        out.reasons.push_back("manifest: " + manifestError);
        return true;
    }
    if (!HostApiCompatible(out.manifest.hostApiMin, out.manifest.hostApiMaxExclusive, hostApi))
        out.reasons.push_back("host_api: host version is outside plugin range");
    SafeMember(packageDir, out.manifest.entryPath, out.manifest.entrySha256,
               "entry", out.reasons);
    for (size_t i = 0; i < out.manifest.payloads.size(); ++i) {
        const auto& payload = out.manifest.payloads[i];
        SafeMember(packageDir, payload.path, payload.sha256,
                   "boot.payloads[" + std::to_string(i) + "]", out.reasons);
    }
    out.manifestValid = out.reasons.empty();
    return true;
}

bool DiscoverPlugins(const std::wstring& root, const std::string& hostApi,
                     std::vector<PluginRecord>& out, std::string& error) {
    out.clear();
    error.clear();
    const DWORD rootAttrs = GetFileAttributesW(root.c_str());
    if (rootAttrs == INVALID_FILE_ATTRIBUTES) {
        if (GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND) return true;
        error = "cannot inspect plugin root";
        return false;
    }
    if ((rootAttrs & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (rootAttrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        error = "plugin root is not a plain directory";
        return false;
    }
    const std::wstring fullRoot = FullPath(root);
    const std::wstring disabledRoot = JoinPath(fullRoot, L".disabled");
    const DWORD disabledAttrs = GetFileAttributesW(disabledRoot.c_str());
    const bool hasDisabledRoot = disabledAttrs != INVALID_FILE_ATTRIBUTES;
    if (hasDisabledRoot &&
        ((disabledAttrs & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
         (disabledAttrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0)) {
        error = "plugin disabled-state path is not a plain directory";
        return false;
    }
    WIN32_FIND_DATAW data{};
    const std::wstring pattern = JoinPath(fullRoot, L"*");
    HANDLE find = FindFirstFileW(pattern.c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) {
        error = "cannot enumerate plugin root";
        return false;
    }
    std::vector<std::wstring> packages;
    do {
        if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (wcscmp(data.cFileName, L".") == 0 || wcscmp(data.cFileName, L"..") == 0) continue;
        // PackageManager uses this exact directory for staging. It is never a
        // discoverable installed package, even if a previous process stopped
        // while copying a manifest into it.
        if (_wcsicmp(data.cFileName, L".staging") == 0) continue;
        if (_wcsicmp(data.cFileName, L".disabled") == 0) continue;
        packages.push_back(JoinPath(fullRoot, data.cFileName));
    } while (FindNextFileW(find, &data));
    const DWORD enumError = GetLastError();
    FindClose(find);
    if (enumError != ERROR_NO_MORE_FILES) {
        error = "plugin root enumeration failed";
        return false;
    }
    std::sort(packages.begin(), packages.end());
    for (const auto& package : packages) {
        const std::wstring manifestPath = JoinPath(package, L"manifest.json");
        if (GetFileAttributesW(manifestPath.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        PluginRecord record;
        std::string inspectError;
        if (!InspectPluginPackage(package, hostApi, record, inspectError)) {
            record.packageDir = package;
            record.reasons.push_back(inspectError);
            out.push_back(std::move(record));
            continue;
        }
        out.push_back(std::move(record));
    }

    if (hasDisabledRoot) {
        for (auto& record : out) {
            if (record.manifest.id.empty()) continue;
            const DWORD attrs = GetFileAttributesW(
                DisabledMarkerPath(fullRoot, record.manifest.id).c_str());
            if (attrs == INVALID_FILE_ATTRIBUTES) {
                if (GetLastError() != ERROR_FILE_NOT_FOUND &&
                    GetLastError() != ERROR_PATH_NOT_FOUND) {
                    record.manifestValid = false;
                    record.reasons.push_back("disabled marker cannot be inspected");
                }
                continue;
            }
            if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
                (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                record.manifestValid = false;
                record.reasons.push_back("disabled marker is not a plain file");
                continue;
            }
            record.disabled = true;
            record.launchable = false;
            record.launchState = "disabled";
        }
    }

    std::map<std::string, std::vector<size_t>> ids;
    for (size_t i = 0; i < out.size(); ++i)
        if (!out[i].manifest.id.empty()) ids[LowerAscii(out[i].manifest.id)].push_back(i);
    for (const auto& item : ids) {
        if (item.second.size() < 2) continue;
        for (const size_t index : item.second) {
            out[index].manifestValid = false;
            out[index].reasons.push_back("duplicate plugin id: " + item.first);
        }
    }
    return true;
}

bool LaunchPlugin(const PluginRecord& record, PluginProcess& process, std::string& error) {
    error.clear();
    if (!record.manifestValid) {
        error = "plugin manifest or files are invalid";
        return false;
    }
    if (record.disabled) {
        error = "plugin is disabled";
        return false;
    }
    if (!record.signatureVerified || !record.launchable) {
        error = "plugin signature is not verified; launch is disabled";
        return false;
    }
    std::wstring relative;
    if (!Utf8ToWide(record.manifest.entryPath, relative)) {
        error = "plugin entry path is not UTF-8";
        return false;
    }
    std::replace(relative.begin(), relative.end(), L'/', L'\\');
    PluginProcessOptions options;
    options.executable = JoinPath(record.packageDir, relative);
    options.expectedPluginId = record.manifest.id;
    options.workingDirectory = record.packageDir;
    return process.Start(options, error);
}

bool InvokePluginReadOnlyCommand(const PluginRecord& record,
                                 const std::string& commandId,
                                 const json_mini::Json& params,
                                 DWORD timeoutMs,
                                 json_mini::Json& result,
                                 std::string& errorCode,
                                 std::string& error) {
    result = {};
    errorCode.clear();
    error.clear();
    const Command* declared = nullptr;
    for (const auto& command : record.manifest.commands) {
        if (command.id == commandId) {
            declared = &command;
            break;
        }
    }
    if (!declared) {
        errorCode = "command-not-declared";
        error = "plugin command is not declared by its signed manifest";
        return false;
    }
    if (std::find(record.manifest.capabilities.begin(),
                  record.manifest.capabilities.end(), "ui.commands") ==
        record.manifest.capabilities.end()) {
        errorCode = "command-policy-disabled";
        error = "plugin manifest does not grant ui.commands";
        return false;
    }
    const bool readRisk = declared->risk == "none" || declared->risk == "low";
    if (declared->mode != "read" || declared->requiresElevation ||
        declared->requiresReboot || !readRisk) {
        errorCode = "command-not-readonly";
        error = "plugin command is not an unprivileged low-risk read operation";
        return false;
    }

    PluginProcess process;
    if (!LaunchPlugin(record, process, error)) {
        errorCode = "launch-failed";
        return false;
    }
    const auto shutdown = [&]() { process.Shutdown(2000); };
    json_mini::Json empty;
    empty.type = json_mini::Json::Object;
    json_mini::Json description;
    std::string code, message;
    const DWORD describeTimeout = std::min<DWORD>(timeoutMs, 5000);
    if (!process.Request("describe", empty, describeTimeout, description,
                         code, message)) {
        shutdown();
        errorCode = code.empty() ? "describe-failed" : code;
        error = message.empty() ? "plugin did not describe its commands" : message;
        return false;
    }
    bool advertised = false;
    const json_mini::Json* commands = description.get("commands");
    if (commands && commands->type == json_mini::Json::Array) {
        for (const auto& item : commands->array) {
            if (item.type != json_mini::Json::Object) continue;
            const json_mini::Json* id = item.get("id");
            const json_mini::Json* mode = item.get("mode");
            const json_mini::Json* risk = item.get("risk");
            if (!id || id->type != json_mini::Json::String || id->string != commandId ||
                !mode || mode->type != json_mini::Json::String || mode->string != "read") {
                continue;
            }
            if (risk && risk->type == json_mini::Json::String &&
                risk->string != "none" && risk->string != "low") {
                continue;
            }
            advertised = true;
            break;
        }
    }
    if (!advertised) {
        shutdown();
        errorCode = "command-not-advertised";
        error = "plugin process did not advertise the requested read command";
        return false;
    }
    if (!process.Request(commandId, params, timeoutMs, result, code, message)) {
        shutdown();
        errorCode = code.empty() ? "plugin-request-failed" : code;
        error = message.empty() ? "plugin read command failed" : message;
        result = {};
        return false;
    }
    shutdown();
    return true;
}

bool SubmitPluginBootJob(const PluginRecord& record,
                         const std::string& commandId,
                         const json_mini::Json& params,
                         const std::string& targetIdentity,
                         BootBroker& broker,
                         DWORD timeoutMs,
                         PluginBootJobReceipt& receipt,
                         std::string& errorCode,
                         std::string& error) {
    receipt = {};
    errorCode.clear();
    error.clear();
    if (params.type != json_mini::Json::Object) {
        errorCode = "invalid-params";
        error = "plugin job parameters must be a JSON object";
        return false;
    }
    if (targetIdentity.empty()) {
        errorCode = "target-identity-missing";
        error = "plugin boot job requires a frozen target identity";
        return false;
    }
    const Command* declared = nullptr;
    for (const auto& command : record.manifest.commands) {
        if (command.id == commandId) {
            declared = &command;
            break;
        }
    }
    if (!declared) {
        errorCode = "command-not-declared";
        error = "plugin boot command is not declared by its signed manifest";
        return false;
    }
    const auto capability = [&](const char* name) {
        return std::find(record.manifest.capabilities.begin(),
                         record.manifest.capabilities.end(), name) !=
               record.manifest.capabilities.end();
    };
    if (!capability("ui.commands") || !capability("job.submit") ||
        !capability("boot.request")) {
        errorCode = "job-capability-missing";
        error = "plugin manifest lacks ui.commands, job.submit or boot.request";
        return false;
    }
    if (declared->mode != "write" || declared->risk != "high" ||
        !declared->requiresElevation || !declared->requiresReboot ||
        declared->payloadId.empty()) {
        errorCode = "command-not-boot-write";
        error = "plugin command is not a high-risk elevated reboot operation bound to one payload";
        return false;
    }
    const Payload* payload = FindPayload(record.manifest, declared->payloadId);
    if (!record.manifest.hasBoot || !payload || !LowerHex64(payload->sha256)) {
        errorCode = "boot-payload-invalid";
        error = "plugin command payload is missing from the signed boot manifest";
        return false;
    }

    BootBrokerError brokerError;
    if (!broker.Healthy(&brokerError)) {
        errorCode = brokerError.code.empty() ? "boot-broker-unhealthy" : brokerError.code;
        error = brokerError.message.empty() ? "Boot Broker is unavailable" : brokerError.message;
        return false;
    }
    BootLease active;
    if (broker.ActiveLease(active)) {
        errorCode = "boot-busy";
        error = "another next-boot operation is active: " + active.leaseId;
        return false;
    }

    json_mini::Json commandParams = params;
    const json_mini::Json* existingCommand = commandParams.get("command");
    if (existingCommand &&
        (existingCommand->type != json_mini::Json::String ||
         existingCommand->string != commandId)) {
        errorCode = "reserved-param";
        error = "command parameter is reserved for the host";
        return false;
    }
    commandParams.object["command"].type = json_mini::Json::String;
    commandParams.object["command"].string = commandId;

    PluginProcess process;
    if (!LaunchPlugin(record, process, error)) {
        errorCode = "launch-failed";
        return false;
    }
    bool processOpen = true;
    const auto shutdown = [&]() {
        if (!processOpen) return;
        processOpen = false;
        process.Shutdown(2000);
    };
    const auto stopWith = [&](const char* code, const std::string& message) {
        shutdown();
        errorCode = code;
        error = message;
        return false;
    };

    json_mini::Json empty;
    empty.type = json_mini::Json::Object;
    json_mini::Json description;
    std::string code, message;
    if (!process.Request("describe", empty, std::min<DWORD>(timeoutMs, 5000),
                         description, code, message)) {
        return stopWith(code.empty() ? "describe-failed" : code.c_str(),
                        message.empty() ? "plugin did not describe its commands" : message);
    }
    if (!AdvertisesBootWriteCommand(description, commandId)) {
        return stopWith("command-not-advertised",
                        "plugin process did not advertise the signed boot-write command");
    }

    json_mini::Json preflight;
    if (!process.Request("preflight", commandParams, std::min<DWORD>(timeoutMs, 10000),
                         preflight, code, message)) {
        return stopWith(code.empty() ? "preflight-failed" : code.c_str(),
                        message.empty() ? "plugin preflight failed" : message);
    }
    std::string status, action, risk;
    bool confirmation = false, needsReboot = false;
    if (!JsonString(preflight, "status", status) || status != "ready" ||
        !JsonString(preflight, "action", action) || action != commandId ||
        !JsonString(preflight, "risk", risk) || risk != "high" ||
        !JsonBool(preflight, "requires_confirmation", confirmation) || !confirmation ||
        !JsonBool(preflight, "requires_reboot", needsReboot) || !needsReboot) {
        return stopWith("preflight-rejected",
                        "plugin preflight is not ready for a confirmed high-risk reboot operation");
    }

    json_mini::Json prepared;
    if (!process.Request("prepare_job", commandParams, timeoutMs,
                         prepared, code, message)) {
        return stopWith(code.empty() ? "prepare-failed" : code.c_str(),
                        message.empty() ? "plugin could not prepare the boot job" : message);
    }
    std::string jobId, preparedPayload, preparedState;
    bool preparedReboot = false;
    if (!JsonString(prepared, "job_id", jobId) || !LowerHex64(jobId) ||
        !JsonBool(prepared, "requires_reboot", preparedReboot) || !preparedReboot ||
        (prepared.get("payload_id") &&
         (!JsonString(prepared, "payload_id", preparedPayload) ||
          preparedPayload != payload->id)) ||
        (prepared.get("state") &&
         (!JsonString(prepared, "state", preparedState) ||
          preparedState != "prepared"))) {
        return stopWith("prepare-result-invalid",
                        "plugin prepare_job returned an invalid or unbound job identity");
    }
    receipt.jobId = jobId;
    receipt.pluginId = record.manifest.id;
    receipt.pluginVersion = record.manifest.version;
    receipt.payloadId = payload->id;

    const auto cancelPrepared = [&]() -> std::string {
        json_mini::Json cancelParams;
        cancelParams.type = json_mini::Json::Object;
        cancelParams.object["job_id"].type = json_mini::Json::String;
        cancelParams.object["job_id"].string = jobId;
        json_mini::Json cancelled;
        std::string cancelCode, cancelError;
        if (!process.Request("cancel_job", cancelParams,
                             std::min<DWORD>(timeoutMs, 10000), cancelled,
                             cancelCode, cancelError))
            return "cancel_job: " + cancelCode + ": " + cancelError;
        bool ok = false;
        if (!JsonBool(cancelled, "cancelled", ok) || !ok)
            return "cancel_job did not confirm cancellation";
        return {};
    };

    if (!broker.RegisterManifest(record.manifest, brokerError)) {
        const std::string cleanup = cancelPrepared();
        shutdown();
        errorCode = brokerError.code.empty() ? "manifest-register-failed" : brokerError.code;
        error = brokerError.message;
        if (!cleanup.empty()) error += "; " + cleanup;
        return false;
    }
    BootLease lease;
    if (!broker.PrepareLease(record.manifest.id, jobId, targetIdentity,
                             payload->id, payload->sha256, lease, brokerError)) {
        const std::string cleanup = cancelPrepared();
        shutdown();
        errorCode = brokerError.code.empty() ? "lease-prepare-failed" : brokerError.code;
        error = brokerError.message;
        if (!cleanup.empty()) error += "; " + cleanup;
        return false;
    }
    receipt.leaseId = lease.leaseId;
    receipt.state = lease.state;

    json_mini::Json startParams;
    startParams.type = json_mini::Json::Object;
    startParams.object["job_id"].type = json_mini::Json::String;
    startParams.object["job_id"].string = jobId;
    startParams.object["lease_id"].type = json_mini::Json::String;
    startParams.object["lease_id"].string = lease.leaseId;
    json_mini::Json started;
    std::string originalCode, originalError;
    if (!process.Request("start_job", startParams, timeoutMs,
                         started, code, message)) {
        originalCode = code.empty() ? "start-job-failed" : code;
        originalError = message.empty() ? "plugin could not publish the prepared job" : message;
    } else {
        std::string startedJob;
        bool startedOk = false;
        if (!JsonBool(started, "started", startedOk) || !startedOk ||
            !JsonString(started, "job_id", startedJob) || startedJob != jobId) {
            originalCode = "start-result-invalid";
            originalError = "plugin start_job did not confirm the exact prepared job";
        }
    }
    if (!originalCode.empty()) {
        // A timed-out or malformed start cannot be followed by another
        // request on the same pipe: the earlier response may still be in
        // flight. Kill/detach that process, then use a fresh signed-process
        // session to cancel only this exact job and its ready lease.
        process.Close();
        processOpen = false;
        json_mini::Json cancelled;
        std::string cancelCode, cancelError;
        const bool cancelledOk = CancelPluginJob(
            record, jobId, broker, std::min<DWORD>(timeoutMs, 30000),
            cancelled, cancelCode, cancelError);
        receipt.state = cancelledOk ? "cancelled" : "cleanup-incomplete";
        errorCode = originalCode;
        error = originalError;
        if (!cancelledOk)
            error += "; cleanup failed: " + cancelCode + ": " + cancelError;
        return false;
    }

    if (!broker.ArmLease(lease.leaseId, lease, brokerError)) {
        // An uncertain registrar must preserve both halves. A verified
        // pre-arm failure is safe to cancel and leaves no active lease.
        if (brokerError.code == "registrar-state-uncertain") {
            receipt.state = "arming";
            return stopWith("boot-arming-uncertain",
                            "boot registration may be partially present; business request and arming lease were preserved: " +
                                brokerError.message);
        }
        shutdown();
        json_mini::Json cancelled;
        std::string cancelCode, cancelError;
        const bool cancelledOk = CancelPluginJob(
            record, jobId, broker, std::min<DWORD>(timeoutMs, 30000),
            cancelled, cancelCode, cancelError);
        receipt.state = cancelledOk ? "cancelled" : "cleanup-incomplete";
        shutdown();
        errorCode = brokerError.code.empty() ? "boot-arm-failed" : brokerError.code;
        error = brokerError.message;
        if (!cancelledOk)
            error += "; cleanup failed: " + cancelCode + ": " + cancelError;
        return false;
    }

    receipt.leaseId = lease.leaseId;
    receipt.jobId = lease.jobId;
    receipt.pluginId = lease.pluginId;
    receipt.pluginVersion = lease.pluginVersion;
    receipt.payloadId = lease.payloadId;
    receipt.state = lease.state;
    if (!lease.durable) receipt.warnings.push_back("boot lease is not journal-durable");
    shutdown();
    return true;
}

bool QueryPluginJob(const PluginRecord& record, const std::string& jobId,
                    DWORD timeoutMs, json_mini::Json& result,
                    std::string& errorCode, std::string& error) {
    result = {};
    errorCode.clear();
    error.clear();
    if (!LowerHex64(jobId)) {
        errorCode = "invalid-job-id";
        error = "plugin job id must be 64 lowercase hexadecimal characters";
        return false;
    }
    if (std::find(record.manifest.capabilities.begin(),
                  record.manifest.capabilities.end(), "job.submit") ==
        record.manifest.capabilities.end()) {
        errorCode = "job-capability-missing";
        error = "plugin manifest does not grant job.submit";
        return false;
    }
    PluginProcess process;
    if (!LaunchPlugin(record, process, error)) {
        errorCode = "launch-failed";
        return false;
    }
    json_mini::Json params;
    params.type = json_mini::Json::Object;
    params.object["job_id"].type = json_mini::Json::String;
    params.object["job_id"].string = jobId;
    std::string code, message;
    if (!process.Request("query_job", params, timeoutMs, result, code, message)) {
        process.Shutdown(2000);
        errorCode = code.empty() ? "query-job-failed" : code;
        error = message.empty() ? "plugin job query failed" : message;
        return false;
    }
    process.Shutdown(2000);
    return true;
}

bool CancelPluginJob(const PluginRecord& record, const std::string& jobId,
                     BootBroker& broker, DWORD timeoutMs,
                     json_mini::Json& result, std::string& errorCode,
                     std::string& error) {
    result = {};
    errorCode.clear();
    error.clear();
    if (!LowerHex64(jobId)) {
        errorCode = "invalid-job-id";
        error = "plugin job id must be 64 lowercase hexadecimal characters";
        return false;
    }
    if (std::find(record.manifest.capabilities.begin(),
                  record.manifest.capabilities.end(), "job.submit") ==
        record.manifest.capabilities.end()) {
        errorCode = "job-capability-missing";
        error = "plugin manifest does not grant job.submit";
        return false;
    }
    BootBrokerError brokerError;
    if (!broker.Healthy(&brokerError)) {
        errorCode = brokerError.code.empty() ? "boot-broker-unhealthy" : brokerError.code;
        error = brokerError.message.empty() ? "Boot Broker is unavailable" : brokerError.message;
        return false;
    }
    BootLease active;
    const bool hasActive = broker.ActiveLease(active);
    if (hasActive) {
        if (!active.pluginOwned || active.pluginId != record.manifest.id ||
            active.jobId != jobId) {
            errorCode = "boot-busy";
            error = "another boot lease is active: " + active.leaseId;
            return false;
        }
        if (active.state != "ready") {
            errorCode = "boot-lease-not-cancellable";
            error = "an armed or arming boot lease cannot cancel its business request";
            return false;
        }
    }

    PluginProcess process;
    if (!LaunchPlugin(record, process, error)) {
        errorCode = "launch-failed";
        return false;
    }
    json_mini::Json params;
    params.type = json_mini::Json::Object;
    params.object["job_id"].type = json_mini::Json::String;
    params.object["job_id"].string = jobId;
    std::string code, message;
    if (!process.Request("cancel_job", params, timeoutMs, result, code, message)) {
        process.Shutdown(2000);
        errorCode = code.empty() ? "cancel-job-failed" : code;
        error = message.empty() ? "plugin job cancellation failed" : message;
        return false;
    }
    bool cancelled = false;
    if (!JsonBool(result, "cancelled", cancelled) || !cancelled) {
        process.Shutdown(2000);
        errorCode = "cancel-not-confirmed";
        error = "plugin did not confirm cancellation of the exact job";
        return false;
    }
    process.Shutdown(2000);
    if (hasActive) {
        BootLease cancelledLease;
        if (!broker.CancelLease(active.leaseId, cancelledLease, brokerError)) {
            errorCode = brokerError.code.empty() ? "lease-cancel-failed" : brokerError.code;
            error = "plugin job was cleared, but the matching ready boot lease was not cancelled: " +
                    brokerError.message;
            return false;
        }
        result.object["lease_id"].type = json_mini::Json::String;
        result.object["lease_id"].string = cancelledLease.leaseId;
    }
    return true;
}

}  // namespace seedrecover::plugin
