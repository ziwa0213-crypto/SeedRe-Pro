#include "tiny_test.h"
#include "plugin/plugin_process.h"

#include <windows.h>

#include <string>

using seedrecover::json_mini::Json;
using seedrecover::plugin::PluginProcess;
using seedrecover::plugin::PluginProcessOptions;

namespace {

std::wstring MockServerPath() {
    wchar_t module[MAX_PATH] = {};
    DWORD n = GetModuleFileNameW(nullptr, module, MAX_PATH);
    if (!n || n >= MAX_PATH) return {};
    std::wstring path(module, n);
    const size_t slash = path.find_last_of(L"\\/");
    return path.substr(0, slash + 1) + L"plugin_mock_server.exe";
}

PluginProcessOptions Options(const std::wstring& args = L"") {
    PluginProcessOptions options;
    options.executable = MockServerPath();
    options.arguments = args;
    options.expectedPluginId = "org.seedre.point-restore";
    return options;
}

}  // namespace

TEST(plugin_process_roundtrip_and_identity)
{
    PluginProcess process;
    std::string error;
    CHECK(process.Start(Options(), error));
    Json params;
    params.type = Json::Object;
    Json result;
    std::string code, requestError;
    CHECK(process.Request("preflight", params, 2000, result, code, requestError));
    CHECK(result.get("status") && result.get("status")->string == "ready");
    CHECK(process.Shutdown());
}

TEST(plugin_process_rejects_wrong_identity)
{
    PluginProcess process;
    PluginProcessOptions options = Options();
    options.expectedPluginId = "wrong.plugin";
    std::string error;
    CHECK(!process.Start(options, error));
    CHECK(error.find("identity") != std::string::npos);
}

TEST(plugin_process_reports_rpc_error_and_then_shuts_down)
{
    PluginProcess process;
    std::string error;
    CHECK(process.Start(Options(), error));
    Json params;
    params.type = Json::Object;
    Json result;
    std::string code, requestError;
    CHECK(!process.Request("unknown_method", params, 2000, result, code, requestError));
    CHECK_EQ(code, std::string("unknown-method"));
    CHECK(process.Shutdown());
}

TEST(plugin_process_times_out_without_losing_host_control)
{
    PluginProcess process;
    std::string error;
    CHECK(process.Start(Options(L"--delay-method preflight --delay-ms 400"), error));
    Json params;
    params.type = Json::Object;
    Json result;
    std::string code, requestError;
    CHECK(!process.Request("preflight", params, 50, result, code, requestError));
    CHECK(requestError.find("timeout") != std::string::npos);
    process.Close();
}
