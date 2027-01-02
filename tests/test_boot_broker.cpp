#include "tiny_test.h"
#include "common/pathutil.h"
#include "plugin/boot_broker.h"

#include <windows.h>

#include <atomic>
#include <cstring>
#include <memory>
#include <string>

using seedrecover::plugin::BootBroker;
using seedrecover::plugin::BootBrokerError;
using seedrecover::plugin::BootLease;
using seedrecover::plugin::BootBrokerSetBootIdentifierForTest;
using seedrecover::plugin::BootRegistrarResult;
using seedrecover::plugin::Manifest;
using seedrecover::JoinPath;
using seedrecover::MakeDirTree;
using seedrecover::ParentDir;

namespace {

Manifest TestManifest(bool boot = true) {
    Manifest manifest;
    manifest.id = "org.seedre.point-restore";
    manifest.roles = boot ? std::vector<std::string>{"feature", "boot-provider"}
                          : std::vector<std::string>{"feature"};
    manifest.capabilities = boot ? std::vector<std::string>{"boot.request"}
                                 : std::vector<std::string>{"ui.commands"};
    if (boot) {
        manifest.hasBoot = true;
        manifest.bootJobSchema = "point-job-1";
        manifest.payloads.push_back({"offline", "offline/initrd.gz", std::string(64, 'a')});
    }
    return manifest;
}

bool Prepare(BootBroker& broker, const std::string& job, BootLease& lease, BootBrokerError& error) {
    return broker.PrepareLease("org.seedre.point-restore", job, "disk-guid:x",
                               "offline", std::string(64, 'a'), lease, error);
}

struct StateFileFixture {
    std::wstring path;

    StateFileFixture() {
        static std::atomic<unsigned long> sequence{0};
        wchar_t cwd[32768] = {};
        GetCurrentDirectoryW(32768, cwd);
        const std::wstring scratch = JoinPath(JoinPath(cwd, L"temp"), L"scratch");
        MakeDirTree(scratch);
        path = JoinPath(scratch, L"boot-broker-" +
                        std::to_wstring(GetCurrentProcessId()) + L"-" +
                        std::to_wstring(++sequence) + L".json");
    }
    ~StateFileFixture() {
        SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(path.c_str());
    }
};

bool WriteBytes(const std::wstring& path, const char* bytes) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    const DWORD size = static_cast<DWORD>(strlen(bytes));
    DWORD wrote = 0;
    const bool ok = WriteFile(file, bytes, size, &wrote, nullptr) != 0 && wrote == size;
    CloseHandle(file);
    return ok;
}

bool WriteText(const std::wstring& path, const std::string& bytes) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD wrote = 0;
    const bool ok = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()),
                              &wrote, nullptr) != 0 && wrote == bytes.size();
    CloseHandle(file);
    return ok;
}

std::string ReadText(const std::wstring& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0 ||
        size.QuadPart > (1 << 20)) {
        CloseHandle(file);
        return {};
    }
    std::string out(static_cast<size_t>(size.QuadPart), '\0');
    DWORD got = 0;
    const bool ok = ReadFile(file, out.data(), static_cast<DWORD>(out.size()),
                             &got, nullptr) != 0 && got == out.size();
    CloseHandle(file);
    return ok ? out : std::string();
}

}  // namespace

TEST(boot_broker_lease_is_exclusive)
{
    BootBroker broker;
    BootBrokerError error;
    CHECK(broker.RegisterManifest(TestManifest(), error));
    BootLease first, second;
    CHECK(Prepare(broker, "job-1", first, error));
    CHECK_EQ(first.state, std::string("ready"));
    CHECK(!Prepare(broker, "job-2", second, error));
    CHECK_EQ(error.code, std::string("boot-busy"));
}

TEST(boot_broker_core_reservation_blocks_plugins)
{
    BootBroker broker;
    BootBrokerError error;
    CHECK(broker.RegisterManifest(TestManifest(), error));
    BootLease core, plugin;
    CHECK(broker.ReserveCoreBoot("core:wim-restore", "wim-1", "disk-guid:x", core, error));
    CHECK(!core.pluginOwned);
    CHECK(!Prepare(broker, "job-1", plugin, error));
    CHECK_EQ(error.code, std::string("boot-busy"));
    CHECK(broker.CompleteLease(core.leaseId, "success", core, error));
    CHECK(Prepare(broker, "job-1", plugin, error));
}

TEST(boot_broker_rejects_missing_capability_and_wrong_hash)
{
    BootBroker noBoot;
    BootBrokerError error;
    CHECK(noBoot.RegisterManifest(TestManifest(false), error));
    BootLease lease;
    CHECK(!Prepare(noBoot, "job-1", lease, error));
    CHECK_EQ(error.code, std::string("boot-capability-missing"));

    BootBroker broker;
    CHECK(broker.RegisterManifest(TestManifest(), error));
    CHECK(!broker.PrepareLease("org.seedre.point-restore", "job-1", "disk-guid:x",
                               "offline", std::string(64, 'f'), lease, error));
    CHECK_EQ(error.code, std::string("payload-hash-mismatch"));
}

TEST(boot_broker_registrar_failure_does_not_arm)
{
    bool fail = false;
    BootBroker broker([&](const BootLease&, std::string& error) {
        if (fail) { error = "simulated failure"; return false; }
        return true;
    });
    BootBrokerError error;
    CHECK(broker.RegisterManifest(TestManifest(), error));
    BootLease lease;
    CHECK(Prepare(broker, "job-1", lease, error));
    CHECK(broker.ArmLease(lease.leaseId, lease, error));
    CHECK_EQ(lease.state, std::string("armed"));
    CHECK(broker.CompleteLease(lease.leaseId, "success", lease, error));
    CHECK(Prepare(broker, "job-2", lease, error));
    fail = true;
    CHECK(!broker.ArmLease(lease.leaseId, lease, error));
    CHECK_EQ(error.code, std::string("registrar-failed"));
    BootLease queried;
    CHECK(broker.QueryLease(lease.leaseId, queried, error));
    CHECK_EQ(queried.state, std::string("ready"));
}

TEST(boot_broker_armed_cannot_be_reported_cancelled)
{
    BootBroker broker([](const BootLease&, std::string& log) {
        log = "registered";
        return true;
    });
    BootBrokerError error;
    CHECK(broker.RegisterManifest(TestManifest(), error));
    BootLease lease;
    CHECK(Prepare(broker, "job-1", lease, error));
    CHECK(broker.ArmLease(lease.leaseId, lease, error));
    CHECK_EQ(lease.registrarLog, std::string("registered"));
    CHECK(!broker.CancelLease(lease.leaseId, lease, error));
    CHECK_EQ(error.code, std::string("armed-cannot-cancel"));
}

TEST(boot_broker_requires_real_registrar_before_arming)
{
    BootBroker broker;
    BootBrokerError error;
    CHECK(broker.RegisterManifest(TestManifest(), error));
    BootLease lease;
    CHECK(Prepare(broker, "job-no-registrar", lease, error));
    CHECK(!broker.ArmLease(lease.leaseId, lease, error));
    CHECK_EQ(error.code, std::string("registrar-not-configured"));
    BootLease queried;
    CHECK(broker.QueryLease(lease.leaseId, queried, error));
    CHECK_EQ(queried.state, std::string("ready"));
}

TEST(boot_broker_success_clears_previous_error)
{
    BootBroker broker([](const BootLease&, std::string&) { return true; });
    BootBrokerError error;
    CHECK(broker.RegisterManifest(TestManifest(), error));
    BootLease first, second;
    CHECK(Prepare(broker, "job-1", first, error));
    CHECK(broker.ArmLease(first.leaseId, first, error));
    CHECK(!Prepare(broker, "job-2", second, error));
    CHECK_EQ(error.code, std::string("boot-busy"));
    CHECK(broker.CompleteLease(first.leaseId, "success", first, error));
    CHECK(error.code.empty());
    CHECK(error.message.empty());
}

TEST(boot_broker_registrar_can_query_without_deadlock_and_arming_blocks_cancel)
{
    std::unique_ptr<BootBroker> broker;
    bool queryOk = false;
    bool cancelRejected = false;
    std::string observedState;
    broker = std::make_unique<BootBroker>([&](const BootLease& lease, std::string&) {
        BootLease queried;
        BootBrokerError queryError;
        queryOk = broker->QueryLease(lease.leaseId, queried, queryError);
        observedState = queried.state;
        BootLease cancelled;
        BootBrokerError cancelError;
        cancelRejected = !broker->CancelLease(lease.leaseId, cancelled, cancelError) &&
                         cancelError.code == "invalid-lease-state";
        return true;
    });
    BootBrokerError error;
    CHECK(broker->RegisterManifest(TestManifest(), error));
    BootLease lease;
    CHECK(Prepare(*broker, "job-1", lease, error));
    CHECK(broker->ArmLease(lease.leaseId, lease, error));
    CHECK(queryOk);
    CHECK_EQ(observedState, std::string("arming"));
    CHECK(cancelRejected);
    CHECK_EQ(lease.state, std::string("armed"));
}

TEST(boot_broker_registrar_exception_returns_lease_to_ready)
{
    bool shouldThrow = true;
    BootBroker broker([&](const BootLease&, std::string&) {
        if (shouldThrow) throw 1;
        return true;
    });
    BootBrokerError error;
    CHECK(broker.RegisterManifest(TestManifest(), error));
    BootLease lease;
    CHECK(Prepare(broker, "job-1", lease, error));
    CHECK(!broker.ArmLease(lease.leaseId, lease, error));
    CHECK_EQ(error.code, std::string("registrar-failed"));
    BootLease queried;
    CHECK(broker.QueryLease(lease.leaseId, queried, error));
    CHECK_EQ(queried.state, std::string("ready"));
    shouldThrow = false;
    CHECK(broker.ArmLease(lease.leaseId, lease, error));
    CHECK_EQ(lease.state, std::string("armed"));
}

TEST(boot_broker_uncertain_registrar_keeps_arming_lease_fail_closed)
{
    BootBroker broker([](const BootLease&, std::string&) {
        return BootRegistrarResult(false, true);
    });
    BootBrokerError error;
    CHECK(broker.RegisterManifest(TestManifest(), error));
    BootLease lease;
    CHECK(Prepare(broker, "uncertain-job", lease, error));
    CHECK(!broker.ArmLease(lease.leaseId, lease, error));
    CHECK_EQ(error.code, std::string("registrar-state-uncertain"));

    BootLease queried;
    CHECK(broker.QueryLease(lease.leaseId, queried, error));
    CHECK_EQ(queried.state, std::string("arming"));
    BootLease active;
    CHECK(broker.ActiveLease(active));
    CHECK_EQ(active.leaseId, lease.leaseId);

    BootLease blocked, cancelled;
    CHECK(!Prepare(broker, "next-job", blocked, error));
    CHECK_EQ(error.code, std::string("boot-busy"));
    CHECK(!broker.CancelLease(lease.leaseId, cancelled, error));
    CHECK_EQ(error.code, std::string("invalid-lease-state"));
    CHECK(!broker.ArmLease(lease.leaseId, blocked, error));
    CHECK_EQ(error.code, std::string("invalid-lease-state"));

    CHECK(broker.RecoverInterruptedLease(lease.leaseId, queried, error));
    CHECK_EQ(queried.state, std::string("interrupted"));
    CHECK(!broker.ActiveLease(active));
}

TEST(boot_broker_lease_freezes_manifest_payload_metadata)
{
    BootBroker broker;
    BootBrokerError error;
    Manifest manifest = TestManifest();
    manifest.version = "1.2.3";
    CHECK(broker.RegisterManifest(manifest, error));
    BootLease lease;
    CHECK(Prepare(broker, "job-1", lease, error));
    CHECK_EQ(lease.pluginVersion, std::string("1.2.3"));
    CHECK_EQ(lease.bootJobSchema, std::string("point-job-1"));
    CHECK_EQ(lease.payloadPath, std::string("offline/initrd.gz"));
}

TEST(boot_broker_persists_reloads_and_completes_armed_lease)
{
    StateFileFixture state;
    BootLease original;
    {
        BootBroker broker([](const BootLease&, std::string&) { return true; }, state.path);
        BootBrokerError error;
        CHECK(broker.Healthy(&error));
        CHECK(broker.RegisterManifest(TestManifest(), error));
        CHECK(Prepare(broker, "durable-job", original, error));
        CHECK(original.durable);
        CHECK(broker.ArmLease(original.leaseId, original, error));
        CHECK(original.durable);
    }
    {
        BootBroker restored({}, state.path);
        BootBrokerError error;
        BootLease active;
        CHECK(restored.Healthy(&error));
        CHECK(restored.ActiveLease(active));
        CHECK_EQ(active.leaseId, original.leaseId);
        CHECK_EQ(active.state, std::string("armed"));
        CHECK_EQ(active.jobId, std::string("durable-job"));
        CHECK_EQ(active.payloadPath, std::string("offline/initrd.gz"));
        CHECK(active.durable);
        CHECK(restored.CompleteLease(active.leaseId, "success", active, error));
        CHECK_EQ(active.state, std::string("success"));
        CHECK(active.durable);
        BootLease none;
        CHECK(!restored.ActiveLease(none));
    }
    {
        BootBroker finalRestore({}, state.path);
        BootBrokerError error;
        BootLease old;
        CHECK(finalRestore.Healthy(&error));
        CHECK(!finalRestore.ActiveLease(old));
        CHECK(finalRestore.QueryLease(original.leaseId, old, error));
        CHECK_EQ(old.state, std::string("success"));
    }
}

TEST(boot_broker_reconciles_armed_lease_after_reboot_without_attempt)
{
    StateFileFixture state;
    const std::wstring attempt = JoinPath(ParentDir(state.path), L"boot-attempt.json");
    const std::wstring result = JoinPath(ParentDir(state.path), L"boot-plugin-result.json");
    DeleteFileW(attempt.c_str());
    DeleteFileW(result.c_str());
    BootLease armed;
    BootBrokerSetBootIdentifierForTest(
        "11111111111111111111111111111111");
    {
        BootBroker broker([](const BootLease&, std::string&) { return true; },
                          state.path);
        BootBrokerError error;
        CHECK(broker.RegisterManifest(TestManifest(), error));
        CHECK(Prepare(broker, "reboot-without-attempt", armed, error));
        CHECK(broker.ArmLease(armed.leaseId, armed, error));
        CHECK_EQ(armed.armedBootId,
                 std::string("11111111111111111111111111111111"));
    }
    BootBrokerSetBootIdentifierForTest(
        "22222222222222222222222222222222");
    {
        BootBroker restored({}, state.path);
        BootBrokerError error;
        BootLease active, old;
        CHECK(restored.Healthy(&error));
        CHECK(!restored.ActiveLease(active));
        CHECK(restored.QueryLease(armed.leaseId, old, error));
        CHECK_EQ(old.state, std::string("interrupted"));
    }
    BootBrokerSetBootIdentifierForTest({});
}

TEST(boot_broker_persists_verifiable_offline_dispatch_contract)
{
    StateFileFixture state;
    Manifest manifest = TestManifest();
    manifest.version = "1.2.3";
    {
        BootBroker broker([](const BootLease&, std::string&) { return true; },
                          state.path);
        BootBrokerError error;
        CHECK(broker.RegisterManifest(manifest, error));
        BootLease lease;
        CHECK(Prepare(broker, "durable-job", lease, error));
        CHECK(broker.ArmLease(lease.leaseId, lease, error));
    }
    const std::string original = ReadText(state.path);
    CHECK(!original.empty());
    CHECK(original.find("\"offline\":{\"boot_job_schema_hex\":\"706f696e742d6a6f622d31\"") !=
          std::string::npos);
    CHECK(original.find("\"job_id_hex\":\"64757261626c652d6a6f62\"") !=
          std::string::npos);
    CHECK(original.find("\"payload_path_hex\":\"6f66666c696e652f696e697472642e677a\"") !=
          std::string::npos);
    CHECK(original.find("\"target_identity_hex\":\"6469736b2d677569643a78\"") !=
          std::string::npos);
    CHECK(original.find(",\"file_sha256\":\"") != std::string::npos);

    std::string changed = original;
    const std::string needle = "64757261626c652d6a6f62";
    const size_t at = changed.find(needle);
    CHECK(at != std::string::npos);
    changed[at + needle.size() - 1] = '3';
    CHECK(WriteText(state.path, changed));
    {
        BootBroker corrupt({}, state.path);
        BootBrokerError error;
        CHECK(!corrupt.Healthy(&error));
        CHECK_EQ(error.code, std::string("state-integrity-failed"));
    }
    CHECK(WriteText(state.path, original));
    {
        BootBroker restored({}, state.path);
        BootBrokerError error;
        BootLease active;
        CHECK(restored.Healthy(&error));
        CHECK(restored.ActiveLease(active));
        CHECK_EQ(active.state, std::string("armed"));
    }
}

TEST(boot_broker_reconciles_offline_attempt_and_result)
{
    StateFileFixture state;
    std::string leaseId, digest;
    {
        BootBroker broker([](const BootLease&, std::string&) { return true; },
                          state.path);
        BootBrokerError error;
        CHECK(broker.RegisterManifest(TestManifest(), error));
        BootLease lease;
        CHECK(Prepare(broker, "offline-job", lease, error));
        CHECK(broker.ArmLease(lease.leaseId, lease, error));
        leaseId = lease.leaseId;
    }
    const std::string journal = ReadText(state.path);
    const std::string prefix = ",\"file_sha256\":\"";
    const size_t at = journal.rfind(prefix);
    CHECK(at != std::string::npos);
    digest = journal.substr(at + prefix.size(), 64);
    CHECK_EQ(digest.size(), size_t(64));

    const std::wstring attempt = JoinPath(ParentDir(state.path), L"boot-attempt.json");
    const std::wstring result = JoinPath(ParentDir(state.path), L"boot-plugin-result.json");
    const std::string attemptJson =
        "{\"schema\":\"seedre-plugin-boot-attempt-1\",\"lease_id\":\"" +
        leaseId + "\",\"journal_sha256\":\"" + digest + "\"}\n";
    CHECK(WriteText(attempt, attemptJson));
    CHECK(WriteText(result,
        "{\"schema\":\"seedre-plugin-boot-result-1\",\"lease_id\":\"boot-lease-old\","
        "\"journal_sha256\":\"" + digest +
        "\",\"outcome\":\"success\"}\n"));
    {
        BootBroker interrupted({}, state.path);
        BootBrokerError error;
        BootLease old;
        CHECK(interrupted.Healthy(&error));
        CHECK(!interrupted.ActiveLease(old));
        CHECK(interrupted.QueryLease(leaseId, old, error));
        CHECK_EQ(old.state, std::string("interrupted"));
    }
    DeleteFileW(attempt.c_str());
    DeleteFileW(result.c_str());

    StateFileFixture successState;
    std::string successLease, successDigest;
    {
        BootBroker broker([](const BootLease&, std::string&) { return true; },
                          successState.path);
        BootBrokerError error;
        CHECK(broker.RegisterManifest(TestManifest(), error));
        BootLease lease;
        CHECK(Prepare(broker, "offline-success", lease, error));
        CHECK(broker.ArmLease(lease.leaseId, lease, error));
        successLease = lease.leaseId;
    }
    const std::string successJournal = ReadText(successState.path);
    const size_t successAt = successJournal.rfind(prefix);
    CHECK(successAt != std::string::npos);
    successDigest = successJournal.substr(successAt + prefix.size(), 64);
    const std::wstring successAttempt =
        JoinPath(ParentDir(successState.path), L"boot-attempt.json");
    const std::wstring successResult =
        JoinPath(ParentDir(successState.path), L"boot-plugin-result.json");
    CHECK(WriteText(successAttempt,
        "{\"schema\":\"seedre-plugin-boot-attempt-1\",\"lease_id\":\"" +
        successLease + "\",\"journal_sha256\":\"" + successDigest + "\"}\n"));
    CHECK(WriteText(successResult,
        "{\"schema\":\"seedre-plugin-boot-result-1\",\"lease_id\":\"" +
        successLease + "\",\"journal_sha256\":\"" + successDigest +
        "\",\"outcome\":\"success\"}\n"));
    {
        BootBroker complete({}, successState.path);
        BootBrokerError error;
        BootLease old;
        CHECK(complete.Healthy(&error));
        CHECK(!complete.ActiveLease(old));
        CHECK(complete.QueryLease(successLease, old, error));
        CHECK_EQ(old.state, std::string("success"));
    }
    DeleteFileW(successAttempt.c_str());
    DeleteFileW(successResult.c_str());

    StateFileFixture invalidState;
    std::string invalidLease, invalidDigest;
    {
        BootBroker broker([](const BootLease&, std::string&) { return true; },
                          invalidState.path);
        BootBrokerError error;
        CHECK(broker.RegisterManifest(TestManifest(), error));
        BootLease lease;
        CHECK(Prepare(broker, "offline-invalid", lease, error));
        CHECK(broker.ArmLease(lease.leaseId, lease, error));
        invalidLease = lease.leaseId;
    }
    const std::string invalidJournal = ReadText(invalidState.path);
    const size_t invalidAt = invalidJournal.rfind(prefix);
    CHECK(invalidAt != std::string::npos);
    invalidDigest = invalidJournal.substr(invalidAt + prefix.size(), 64);
    const std::wstring invalidAttempt =
        JoinPath(ParentDir(invalidState.path), L"boot-attempt.json");
    const std::wstring invalidResult =
        JoinPath(ParentDir(invalidState.path), L"boot-plugin-result.json");
    CHECK(WriteText(invalidAttempt,
        "{\"schema\":\"seedre-plugin-boot-attempt-1\",\"lease_id\":\"" +
        invalidLease + "\",\"journal_sha256\":\"" + invalidDigest + "\"}\n"));
    CHECK(WriteText(invalidResult,
        "{\"schema\":\"seedre-plugin-boot-result-1\",\"lease_id\":\"" +
        invalidLease + "\",\"journal_sha256\":\"" + invalidDigest +
        "\",\"outcome\":\"maybe\"}\n"));
    {
        BootBroker invalid({}, invalidState.path);
        BootBrokerError error;
        CHECK(!invalid.Healthy(&error));
        CHECK_EQ(error.code, std::string("state-reconcile-failed"));
    }
    DeleteFileW(invalidAttempt.c_str());
    DeleteFileW(invalidResult.c_str());
}

TEST(boot_broker_restart_from_arming_requires_explicit_recovery)
{
    StateFileFixture state;
    const std::wstring crashImage = state.path + L".crash";
    DeleteFileW(crashImage.c_str());
    BootLease armed;
    {
        bool copied = false;
        BootBroker broker([&](const BootLease&, std::string&) {
            copied = CopyFileW(state.path.c_str(), crashImage.c_str(), FALSE) != 0;
            return true;
        }, state.path);
        BootBrokerError error;
        CHECK(broker.RegisterManifest(TestManifest(), error));
        BootLease ready;
        CHECK(Prepare(broker, "crash-job", ready, error));
        CHECK(broker.ArmLease(ready.leaseId, armed, error));
        CHECK(copied);
    }
    {
        BootBroker recovered({}, crashImage);
        BootBrokerError error;
        BootLease active;
        CHECK(recovered.Healthy(&error));
        CHECK(recovered.ActiveLease(active));
        CHECK_EQ(active.state, std::string("arming"));
        BootLease changed;
        CHECK(!recovered.ArmLease(active.leaseId, changed, error));
        CHECK_EQ(error.code, std::string("invalid-lease-state"));
        CHECK(!recovered.CancelLease(active.leaseId, changed, error));
        CHECK_EQ(error.code, std::string("invalid-lease-state"));
        CHECK(recovered.RecoverInterruptedLease(active.leaseId, changed, error));
        CHECK_EQ(changed.state, std::string("interrupted"));
        BootLease none;
        CHECK(!recovered.ActiveLease(none));
    }
    DeleteFileW(crashImage.c_str());
}

TEST(boot_broker_corrupt_journal_is_fail_closed)
{
    StateFileFixture state;
    CHECK(WriteBytes(state.path, "{"));
    BootBroker restored({}, state.path);
    BootBrokerError error;
    CHECK(!restored.Healthy(&error));
    CHECK_EQ(error.code, std::string("state-integrity-failed"));
    CHECK(!restored.RegisterManifest(TestManifest(), error));
    BootLease unavailable;
    CHECK(restored.ActiveLease(unavailable));
    CHECK_EQ(unavailable.state, std::string("state-unavailable"));
}

TEST(boot_broker_persist_failure_rolls_back_prepare)
{
    StateFileFixture state;
    BootBroker broker([](const BootLease&, std::string&) { return true; }, state.path);
    BootBrokerError error;
    CHECK(broker.RegisterManifest(TestManifest(), error));
    BootLease first;
    CHECK(Prepare(broker, "first", first, error));
    CHECK(broker.ArmLease(first.leaseId, first, error));
    CHECK(broker.CompleteLease(first.leaseId, "success", first, error));

    HANDLE lock = CreateFileW(state.path.c_str(), GENERIC_READ, 0, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(lock != INVALID_HANDLE_VALUE);
    BootLease blocked;
    CHECK(!Prepare(broker, "blocked", blocked, error));
    CHECK_EQ(error.code, std::string("state-persist-failed"));
    BootLease active;
    CHECK(!broker.ActiveLease(active));
    CloseHandle(lock);

    BootLease retried;
    CHECK(Prepare(broker, "retried", retried, error));
    CHECK_EQ(retried.leaseId, std::string("boot-lease-2"));
}

TEST(boot_broker_journal_has_single_process_owner)
{
    StateFileFixture state;
    const std::wstring lockPath = state.path + L".lock";
    {
        BootBroker first({}, state.path);
        BootBrokerError error;
        CHECK(first.Healthy(&error));
        BootBroker second({}, state.path);
        CHECK(!second.Healthy(&error));
        CHECK_EQ(error.code, std::string("state-busy"));
        CHECK(!second.RegisterManifest(TestManifest(), error));
        CHECK_EQ(error.code, std::string("state-busy"));
    }
    CHECK(GetFileAttributesW(lockPath.c_str()) == INVALID_FILE_ATTRIBUTES);
    BootBroker next({}, state.path);
    BootBrokerError error;
    CHECK(next.Healthy(&error));
}

TEST(boot_broker_post_arm_persist_failure_keeps_armed_truth)
{
    StateFileFixture state;
    HANDLE blocker = INVALID_HANDLE_VALUE;
    BootLease armed;
    {
        BootBroker broker([&](const BootLease&, std::string&) {
            blocker = CreateFileW(state.path.c_str(), GENERIC_READ, 0, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            return blocker != INVALID_HANDLE_VALUE;
        }, state.path);
        BootBrokerError error;
        CHECK(broker.RegisterManifest(TestManifest(), error));
        BootLease ready;
        CHECK(Prepare(broker, "post-arm-persist-failure", ready, error));
        CHECK(broker.ArmLease(ready.leaseId, armed, error));
        CHECK_EQ(armed.state, std::string("armed"));
        CHECK(!armed.durable);
        CHECK(armed.registrarLog.find("state-persist-failed") != std::string::npos);
        CHECK(!broker.Healthy(&error));
        CHECK_EQ(error.code, std::string("state-persist-failed"));
        CloseHandle(blocker);
    }
    BootBroker restored({}, state.path);
    BootBrokerError error;
    BootLease persisted;
    CHECK(restored.Healthy(&error));
    CHECK(restored.ActiveLease(persisted));
    CHECK_EQ(persisted.leaseId, armed.leaseId);
    CHECK_EQ(persisted.state, std::string("arming"));
}

TEST(boot_broker_bounds_lease_metadata_before_journaling)
{
    StateFileFixture state;
    BootBroker broker({}, state.path);
    BootBrokerError error;
    CHECK(broker.RegisterManifest(TestManifest(), error));
    BootLease lease;
    CHECK(!broker.PrepareLease("org.seedre.point-restore", std::string(257, 'x'),
                               "disk-guid:x", "offline", std::string(64, 'a'),
                               lease, error));
    CHECK_EQ(error.code, std::string("lease-field-too-large"));
    BootLease active;
    CHECK(!broker.ActiveLease(active));
}
