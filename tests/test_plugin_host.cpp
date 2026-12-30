#include "tiny_test.h"
#include "plugin/plugin_host.h"
#include "plugin/plugin_manifest.h"
#include "plugin/plugin_process.h"

#include <windows.h>

#include <string>
#include <vector>

using seedrecover::plugin::DiscoverPlugins;
using seedrecover::plugin::HostApiCompatible;
using seedrecover::plugin::BootBroker;
using seedrecover::plugin::BootLease;
using seedrecover::plugin::BootRegistrarResult;
using seedrecover::plugin::CancelPluginJob;
using seedrecover::plugin::PluginBootJobReceipt;
using seedrecover::plugin::PluginRecord;
using seedrecover::plugin::PluginProcess;
using seedrecover::plugin::QueryPluginJob;
using seedrecover::plugin::SubmitPluginBootJob;

namespace {

std::wstring ModuleDir() {
    wchar_t module[MAX_PATH] = {};
    DWORD n = GetModuleFileNameW(nullptr, module, MAX_PATH);
    if (!n || n >= MAX_PATH) return {};
    std::wstring path(module, n);
    const size_t slash = path.find_last_of(L"\\/");
    return path.substr(0, slash + 1);
}

PluginRecord MockRecord() {
    PluginRecord record;
    record.packageDir = ModuleDir();
    record.manifestValid = true;
    record.signatureVerified = true;
    record.launchable = true;
    record.manifest.id = "org.seedre.point-restore";
    record.manifest.version = "0.1.0";
    record.manifest.roles = {"feature", "boot-provider"};
    record.manifest.entryPath = "plugin_mock_server.exe";
    record.manifest.hasBoot = true;
    record.manifest.bootJobSchema = "point-job-1";
    record.manifest.payloads.push_back(
        {"offline", "offline/initrd.gz", std::string(64, 'b')});
    record.manifest.capabilities = {"ui.commands", "job.submit", "boot.request"};
    record.manifest.commands.push_back(
        {"preflight", "预检", "Preflight", "read", "low", "", false, false});
    record.manifest.commands.push_back(
        {"save", "保存", "Save", "write", "high", "offline", true, true});
    return record;
}

}  // namespace

TEST(plugin_host_api_range_is_bounded)
{
    CHECK(HostApiCompatible("1.0.0", "2.0.0", "1.0.0"));
    CHECK(HostApiCompatible("1.0.0", "2.0.0", "1.9.9"));
    CHECK(!HostApiCompatible("1.0.0", "2.0.0", "2.0.0"));
    CHECK(!HostApiCompatible("2.0.0", "1.0.0", "1.5.0"));
}

TEST(plugin_host_discovers_verified_files_but_never_launches)
{
    std::vector<PluginRecord> records;
    std::string error;
    CHECK(DiscoverPlugins(L"tests\\fixtures\\plugin_packages", "1.0.0", records, error));
    CHECK_EQ(records.size(), size_t(1));
    CHECK(records[0].manifestValid);
    CHECK_EQ(records[0].manifest.id, std::string("org.seedre.point-restore"));
    CHECK(!records[0].signatureVerified);
    CHECK(!records[0].launchable);
    CHECK_EQ(records[0].launchState, std::string("not-implemented"));
}

TEST(plugin_host_rejects_incompatible_host_api_without_crashing)
{
    std::vector<PluginRecord> records;
    std::string error;
    CHECK(DiscoverPlugins(L"tests\\fixtures\\plugin_packages", "2.0.0", records, error));
    CHECK_EQ(records.size(), size_t(1));
    CHECK(!records[0].manifestValid);
    CHECK(!records[0].reasons.empty());
}

TEST(plugin_host_refuses_launch_until_signature_is_verified)
{
    std::vector<PluginRecord> records;
    std::string error;
    CHECK(DiscoverPlugins(L"tests\\fixtures\\plugin_packages", "1.0.0", records, error));
    CHECK_EQ(records.size(), size_t(1));
    PluginProcess process;
    CHECK(!seedrecover::plugin::LaunchPlugin(records[0], process, error));
    CHECK(error.find("signature") != std::string::npos);
}

TEST(plugin_host_runs_only_declared_low_risk_read_commands)
{
    PluginRecord record = MockRecord();
    seedrecover::json_mini::Json params;
    params.type = seedrecover::json_mini::Json::Object;
    seedrecover::json_mini::Json result;
    std::string code, error;
    CHECK(seedrecover::plugin::InvokePluginReadOnlyCommand(
        record, "preflight", params, 2000, result, code, error));
    CHECK(result.get("status") && result.get("status")->string == "ready");

    CHECK(!seedrecover::plugin::InvokePluginReadOnlyCommand(
        record, "save", params, 2000, result, code, error));
    CHECK_EQ(code, std::string("command-not-readonly"));

    CHECK(!seedrecover::plugin::InvokePluginReadOnlyCommand(
        record, "unknown", params, 2000, result, code, error));
    CHECK_EQ(code, std::string("command-not-declared"));

    record.manifest.capabilities.clear();
    CHECK(!seedrecover::plugin::InvokePluginReadOnlyCommand(
        record, "preflight", params, 2000, result, code, error));
    CHECK_EQ(code, std::string("command-policy-disabled"));
    record.manifest.capabilities.push_back("ui.commands");

    record.signatureVerified = false;
    CHECK(!seedrecover::plugin::InvokePluginReadOnlyCommand(
        record, "preflight", params, 2000, result, code, error));
    CHECK_EQ(code, std::string("launch-failed"));
}

TEST(plugin_host_submits_boot_job_and_arms_exact_payload)
{
    PluginRecord record = MockRecord();
    seedrecover::json_mini::Json params;
    params.type = seedrecover::json_mini::Json::Object;
    params.object["label"].type = seedrecover::json_mini::Json::String;
    params.object["label"].string = "lesson";
    BootBroker broker([](const BootLease&, std::string&) { return true; });
    PluginBootJobReceipt receipt;
    std::string code, error;
    CHECK(SubmitPluginBootJob(record, "save", params, "gpt:target", broker,
                              3000, receipt, code, error));
    CHECK_EQ(receipt.state, std::string("armed"));
    CHECK_EQ(receipt.jobId, std::string(64, 'c'));
    CHECK_EQ(receipt.payloadId, std::string("offline"));
    BootLease active;
    CHECK(broker.ActiveLease(active));
    CHECK_EQ(active.leaseId, receipt.leaseId);
    CHECK_EQ(active.targetIdentity, std::string("gpt:target"));
    CHECK_EQ(active.state, std::string("armed"));
    BootLease drain;
    seedrecover::plugin::BootBrokerError brokerError;
    CHECK(broker.CompleteLease(active.leaseId, "success", drain, brokerError));

    CHECK(!SubmitPluginBootJob(record, "preflight", params, "gpt:target", broker,
                               3000, receipt, code, error));
    CHECK_EQ(code, std::string("command-not-boot-write"));
}

TEST(plugin_host_cancels_prepared_job_after_verified_arm_failure)
{
    PluginRecord record = MockRecord();
    seedrecover::json_mini::Json params;
    params.type = seedrecover::json_mini::Json::Object;
    BootBroker broker;
    PluginBootJobReceipt receipt;
    std::string code, error;
    CHECK(!SubmitPluginBootJob(record, "save", params, "gpt:target", broker,
                               3000, receipt, code, error));
    CHECK_EQ(code, std::string("registrar-not-configured"));
    CHECK_EQ(receipt.state, std::string("cancelled"));
    BootLease active;
    CHECK(!broker.ActiveLease(active));
}

TEST(plugin_host_preserves_request_when_arm_state_is_uncertain)
{
    PluginRecord record = MockRecord();
    seedrecover::json_mini::Json params;
    params.type = seedrecover::json_mini::Json::Object;
    BootBroker broker([](const BootLease&, std::string&) {
        return BootRegistrarResult(false, true);
    });
    PluginBootJobReceipt receipt;
    std::string code, error;
    CHECK(!SubmitPluginBootJob(record, "save", params, "gpt:target", broker,
                               3000, receipt, code, error));
    CHECK_EQ(code, std::string("boot-arming-uncertain"));
    CHECK_EQ(receipt.state, std::string("arming"));
    BootLease active;
    CHECK(broker.ActiveLease(active));
    CHECK_EQ(active.state, std::string("arming"));
}

TEST(plugin_host_queries_and_cancels_only_pre_arm_job)
{
    PluginRecord record = MockRecord();
    const std::string jobId(64, 'c');
    seedrecover::json_mini::Json result;
    std::string code, error;
    CHECK(QueryPluginJob(record, jobId, 3000, result, code, error));
    CHECK(result.get("state") && result.get("state")->string == "prepared");

    BootBroker broker;
    seedrecover::plugin::BootBrokerError brokerError;
    CHECK(broker.RegisterManifest(record.manifest, brokerError));
    BootLease ready;
    CHECK(broker.PrepareLease(record.manifest.id, jobId, "gpt:target", "offline",
                              std::string(64, 'b'), ready, brokerError));
    CHECK(CancelPluginJob(record, jobId, broker, 3000, result, code, error));
    CHECK(result.get("lease_id") && result.get("lease_id")->string == ready.leaseId);
    BootLease active;
    CHECK(!broker.ActiveLease(active));

    CHECK(broker.PrepareLease(record.manifest.id, jobId, "gpt:target", "offline",
                              std::string(64, 'b'), ready, brokerError));
    BootBroker armed([](const BootLease&, std::string&) { return true; });
    CHECK(armed.RegisterManifest(record.manifest, brokerError));
    BootLease armedLease;
    CHECK(armed.PrepareLease(record.manifest.id, jobId, "gpt:target", "offline",
                             std::string(64, 'b'), armedLease, brokerError));
    CHECK(armed.ArmLease(armedLease.leaseId, armedLease, brokerError));
    CHECK(!CancelPluginJob(record, jobId, armed, 3000, result, code, error));
    CHECK_EQ(code, std::string("boot-lease-not-cancellable"));
    CHECK(armed.ActiveLease(active));
}
