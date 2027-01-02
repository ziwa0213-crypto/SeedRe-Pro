#include "plugin/plugin_server.h"

#include <windows.h>

#include <string>

using seedrecover::json_mini::Json;
using seedrecover::plugin::PluginHandler;
using seedrecover::plugin::PluginReply;

namespace {

Json String(const char* value) {
    Json item;
    item.type = Json::String;
    item.string = value ? value : "";
    return item;
}

Json Object() {
    Json item;
    item.type = Json::Object;
    return item;
}

Json Array() {
    Json item;
    item.type = Json::Array;
    return item;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    std::wstring base;
    std::string delayMethod;
    DWORD delayMs = 0;
    for (int i = 1; i < argc; ++i) {
        if (std::wstring(argv[i]) == L"--plugin-pipe" && i + 1 < argc) base = argv[++i];
        else if (std::wstring(argv[i]) == L"--delay-method" && i + 1 < argc) {
            const std::wstring method = argv[++i];
            delayMethod.assign(method.begin(), method.end());
        } else if (std::wstring(argv[i]) == L"--delay-ms" && i + 1 < argc) {
            delayMs = static_cast<DWORD>(_wtoi(argv[++i]));
        }
    }
    if (base.empty()) return 2;
    PluginHandler handler = [&](const Json& request) {
        PluginReply reply;
        const Json* methodValue = request.get("method");
        const std::string method = methodValue && methodValue->type == Json::String
                                       ? methodValue->string : "";
        if (method == delayMethod && delayMs) Sleep(delayMs);
        if (method == "hello") {
            reply.result.object["protocol"] = String("seedre-plugin-ipc-1");
            reply.result.object["plugin_id"] = String("org.seedre.point-restore");
            reply.result.object["plugin_version"] = String("0.1.0");
            reply.result.object["mode"] = String("mock-no-writes");
        } else if (method == "describe") {
            Json commands = Array();
            Json command = Object();
            command.object["id"] = String("preflight");
            command.object["mode"] = String("read");
            command.object["risk"] = String("low");
            command.object["requires_elevation"].type = Json::Bool;
            command.object["requires_elevation"].boolean = false;
            command.object["requires_reboot"].type = Json::Bool;
            command.object["requires_reboot"].boolean = false;
            commands.array.push_back(std::move(command));
            Json save = Object();
            save.object["id"] = String("save");
            save.object["mode"] = String("write");
            save.object["risk"] = String("high");
            save.object["requires_elevation"].type = Json::Bool;
            save.object["requires_elevation"].boolean = true;
            save.object["requires_reboot"].type = Json::Bool;
            save.object["requires_reboot"].boolean = true;
            commands.array.push_back(std::move(save));
            reply.result.object["commands"] = std::move(commands);
        } else if (method == "preflight") {
            reply.result.object["status"] = String("ready");
            const Json* params = request.get("params");
            const Json* command = params && params->type == Json::Object
                                      ? params->get("command") : nullptr;
            const bool save = command && command->type == Json::String &&
                              command->string == "save";
            if (save) {
                reply.result.object["action"] = String("save");
                reply.result.object["risk"] = String("high");
            }
            reply.result.object["requires_confirmation"].type = Json::Bool;
            reply.result.object["requires_confirmation"].boolean = true;
            reply.result.object["requires_reboot"].type = Json::Bool;
            reply.result.object["requires_reboot"].boolean = save;
        } else if (method == "prepare_job") {
            reply.result.object["job_id"] =
                String(std::string(64, 'c').c_str());
            reply.result.object["payload_id"] = String("offline");
            reply.result.object["state"] = String("prepared");
            reply.result.object["requires_reboot"].type = Json::Bool;
            reply.result.object["requires_reboot"].boolean = true;
        } else if (method == "start_job") {
            const Json* params = request.get("params");
            const Json* job = params && params->type == Json::Object
                                  ? params->get("job_id") : nullptr;
            if (!job || job->type != Json::String) {
                reply.success = false;
                reply.errorCode = "invalid-request";
                reply.errorMessage = "job id is required";
                return reply;
            }
            reply.result.object["job_id"] = *job;
            reply.result.object["started"].type = Json::Bool;
            reply.result.object["started"].boolean = true;
        } else if (method == "cancel_job") {
            reply.result.object["cancelled"].type = Json::Bool;
            reply.result.object["cancelled"].boolean = true;
        } else if (method == "query_job") {
            const Json* params = request.get("params");
            const Json* job = params && params->type == Json::Object
                                  ? params->get("job_id") : nullptr;
            if (!job || job->type != Json::String) {
                reply.success = false;
                reply.errorCode = "invalid-request";
                reply.errorMessage = "job id is required";
                return reply;
            }
            reply.result.object["job_id"] = *job;
            reply.result.object["state"] = String("prepared");
        } else if (method == "shutdown") {
            reply.result.object["closing"].type = Json::Bool;
            reply.result.object["closing"].boolean = true;
            reply.close = true;
        } else {
            reply.success = false;
            reply.errorCode = "unknown-method";
            reply.errorMessage = "unknown plugin method";
        }
        return reply;
    };
    std::string error;
    return seedrecover::plugin::ServePluginPipes(base, handler, error) ? 0 : 3;
}
