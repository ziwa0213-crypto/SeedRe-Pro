#include "tiny_test.h"

#include "app/plugin_boot.h"
#include "boot/bcd.h"
#include "boot/grub.h"
#include "common/pathutil.h"
#include "app/staged_identity.h"
#include "plugin/boot_broker.h"

#include <windows.h>

#include <atomic>
#include <string>

using seedrecover::TemporaryGuid;
using seedrecover::PluginBootPlatform;
using seedrecover::PluginBootRegistrationPlan;
using seedrecover::PreparedPluginBootTarget;
using seedrecover::MakePluginBootRegistrar;
using seedrecover::MakePreparedPluginBootRegistrar;
using seedrecover::EspIdentity;
using seedrecover::JoinPath;
using seedrecover::MakeDirTree;
using seedrecover::plugin::BootBroker;
using seedrecover::plugin::BootBrokerError;
using seedrecover::plugin::BootLease;
using seedrecover::plugin::Manifest;

namespace {

const std::string kPayloadSha256 =
    "239f59ed55e737c77147cf55ad0c1b030b6d7ee748a7426952f9b852d5a935e5";
std::wstring gEntryGuid;
std::wstring gBootSequence;
bool gFailArm = false;
int gCreateCalls = 0;
int gArmCalls = 0;

std::string Narrow(const std::wstring& text) {
    if (text.empty()) return {};
    const int need = WideCharToMultiByte(CP_UTF8, 0, text.data(),
                                         static_cast<int>(text.size()), nullptr, 0,
                                         nullptr, nullptr);
    std::string out(static_cast<size_t>(need), '\0');
    if (need > 0)
        WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                            out.data(), need, nullptr, nullptr);
    return out;
}

bool Starts(const std::wstring& value, const wchar_t* prefix) {
    return value.rfind(prefix, 0) == 0;
}

int FakeBcdEdit(const std::wstring&, const std::wstring& args, std::string& out) {
    out.clear();
    if (args == L"/enum {bootmgr}") {
        out = "Windows Boot Manager\r\nidentifier {bootmgr}\r\n";
        if (!gBootSequence.empty())
            out += "bootsequence " + Narrow(gBootSequence) + "\r\n";
        return 0;
    }
    if (Starts(args, L"/create ")) {
        const size_t start = args.find(L'{');
        const size_t end = args.find(L'}', start);
        if (start == std::wstring::npos || end == std::wstring::npos) return 1;
        gEntryGuid = args.substr(start, end - start + 1);
        ++gCreateCalls;
        out = "The operation completed successfully.\r\n";
        return 0;
    }
    if (Starts(args, L"/enum ")) {
        const size_t start = args.find(L'{');
        const size_t end = args.find(L'}', start);
        if (start != std::wstring::npos && end != std::wstring::npos &&
            args.substr(start, end - start + 1) == gEntryGuid) {
            out = "identifier " + Narrow(gEntryGuid) +
                  "\r\ndescription SeedRecover Temporary Restore\r\n"
                  "device partition=D:\r\npath \\grldr.mbr\r\n";
        } else {
            out = "The boot configuration data store could not be opened.\r\n";
        }
        return 0;
    }
    if (Starts(args, L"/bootsequence ")) {
        ++gArmCalls;
        if (gFailArm) return 1;
        gBootSequence = args.substr(14);
        out = "The operation completed successfully.\r\n";
        return 0;
    }
    if (args == L"/deletevalue {bootmgr} bootsequence") {
        gBootSequence.clear();
        out = "The operation completed successfully.\r\n";
        return 0;
    }
    out = "The operation completed successfully.\r\n";
    return 0;
}

struct BcdRunnerGuard {
    BcdRunnerGuard() {
        gEntryGuid.clear();
        gBootSequence.clear();
        gFailArm = false;
        gCreateCalls = 0;
        gArmCalls = 0;
        seedrecover::BcdSetToolRunnerForTest(FakeBcdEdit);
    }
    ~BcdRunnerGuard() { seedrecover::BcdSetToolRunnerForTest(nullptr); }
};

void RemoveFixture(const std::wstring& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) return;
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        WIN32_FIND_DATAW data{};
        HANDLE find = FindFirstFileW(JoinPath(path, L"*").c_str(), &data);
        if (find != INVALID_HANDLE_VALUE) {
            do {
                if (wcscmp(data.cFileName, L".") != 0 &&
                    wcscmp(data.cFileName, L"..") != 0)
                    RemoveFixture(JoinPath(path, data.cFileName));
            } while (FindNextFileW(find, &data));
            FindClose(find);
        }
    }
    SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) RemoveDirectoryW(path.c_str());
    else DeleteFileW(path.c_str());
}

bool WriteBytes(const std::wstring& path, const std::string& bytes) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()),
                              &written, nullptr) != 0 &&
                    static_cast<size_t>(written) == bytes.size();
    CloseHandle(file);
    return ok;
}

Manifest TestManifest() {
    Manifest manifest;
    manifest.id = "org.seedre.point-restore";
    manifest.version = "1.2.3";
    manifest.roles = {"feature", "boot-provider"};
    manifest.capabilities = {"boot.request"};
    manifest.hasBoot = true;
    manifest.bootJobSchema = "seedre-point-job-1";
    manifest.payloads.push_back(
        {"offline", "offline/point-restore.cpio.gz", kPayloadSha256});
    return manifest;
}

struct BootFixture {
    std::wstring base;
    std::wstring deployRoot;
    std::wstring assetDir;
    std::wstring backupDir;
    PluginBootRegistrationPlan plan;

    BootFixture() {
        static std::atomic<unsigned long> sequence{0};
        wchar_t cwd[32768] = {};
        GetCurrentDirectoryW(32768, cwd);
        const std::wstring scratch = JoinPath(JoinPath(cwd, L"temp"), L"scratch");
        MakeDirTree(scratch);
        base = JoinPath(scratch, L"plugin-boot-" +
                              std::to_wstring(GetCurrentProcessId()) + L"-" +
                              std::to_wstring(++sequence));
        deployRoot = seedrecover::SystemDrive();
        assetDir = JoinPath(base, L"assets");
        backupDir = JoinPath(base, L"backup");
        MakeDirTree(JoinPath(assetDir, L"bootfiles"));
        MakeDirTree(backupDir);
        const std::wstring boot = JoinPath(assetDir, L"bootfiles");
        WriteBytes(JoinPath(boot, L"grldr.mbr"), "mbr");
        WriteBytes(JoinPath(boot, L"grldr"), "grldr");
        WriteBytes(JoinPath(boot, L"vmlinuz-zjrestore"), "kernel");
        WriteBytes(JoinPath(boot, L"initramfs-zjrestore.cpio.gz"), "payload");
        WriteBytes(JoinPath(boot, L"zjrestore-lite.sh"), "#!/bin/sh\n");
        plan.platform = PluginBootPlatform::Bios;
        plan.pluginId = "org.seedre.point-restore";
        plan.pluginVersion = "1.2.3";
        plan.bootJobSchema = "seedre-point-job-1";
        plan.payloadId = "offline";
        plan.targetIdentity = "gpt:ABC1";
        plan.deployRoot = deployRoot;
        plan.assetDir = assetDir;
        plan.backupDir = backupDir;
    }
    ~BootFixture() { RemoveFixture(base); }
};

bool PrepareLease(BootBroker& broker, BootLease& lease, BootBrokerError& error) {
    if (!broker.RegisterManifest(TestManifest(), error)) return false;
    return broker.PrepareLease("org.seedre.point-restore", "job-1", "GPT:abc1",
                               "offline", kPayloadSha256, lease, error);
}

bool AcceptTarget(const BootLease&, std::string&) { return true; }

}  // namespace

TEST(plugin_boot_bios_requires_existing_one_shot_choice_to_be_empty)
{
    BcdRunnerGuard guard;
    BootFixture fixture;
    gBootSequence = L"{11111111-1111-1111-1111-111111111111}";
    BootBroker broker(MakePluginBootRegistrar(fixture.plan, AcceptTarget));
    BootBrokerError error;
    BootLease lease;
    CHECK(PrepareLease(broker, lease, error));
    CHECK(!broker.ArmLease(lease.leaseId, lease, error));
    CHECK_EQ(error.code, std::string("registrar-failed"));
    CHECK(error.message.find("bootsequence-busy") != std::string::npos);
    CHECK_EQ(gCreateCalls, 0);
    CHECK_EQ(gArmCalls, 0);
    BootLease queried;
    CHECK(broker.QueryLease(lease.leaseId, queried, error));
    CHECK_EQ(queried.state, std::string("ready"));
}

TEST(plugin_boot_plan_refuses_non_root_deploy_directory_before_bcd)
{
    BcdRunnerGuard guard;
    BootFixture fixture;
    fixture.plan.deployRoot = JoinPath(fixture.base, L"deploy") + L"\\";
    MakeDirTree(fixture.plan.deployRoot);
    BootBroker broker(MakePluginBootRegistrar(fixture.plan, AcceptTarget));
    BootBrokerError error;
    BootLease lease;
    CHECK(PrepareLease(broker, lease, error));
    CHECK(!broker.ArmLease(lease.leaseId, lease, error));
    CHECK_EQ(error.code, std::string("registrar-failed"));
    CHECK(error.message.find("deploy-root-invalid") != std::string::npos);
    CHECK_EQ(gCreateCalls, 0);
    CHECK_EQ(gArmCalls, 0);
    CHECK(gBootSequence.empty());
}

TEST(plugin_boot_plan_refuses_payload_or_target_mismatch_before_bcd)
{
    BcdRunnerGuard guard;
    BootFixture fixture;
    BootBroker broker(MakePluginBootRegistrar(fixture.plan, AcceptTarget));
    BootBrokerError error;
    BootLease lease;
    CHECK(PrepareLease(broker, lease, error));

    fixture.plan.targetIdentity = "gpt:other";
    BootBroker wrongTarget(MakePluginBootRegistrar(fixture.plan, AcceptTarget));
    BootLease targetLease;
    BootBrokerError targetError;
    CHECK(PrepareLease(wrongTarget, targetLease, targetError));
    CHECK(!wrongTarget.ArmLease(targetLease.leaseId, targetLease, targetError));
    CHECK(targetError.message.find("target-identity-mismatch") != std::string::npos);

    fixture.plan.targetIdentity = "gpt:ABC1";
    fixture.plan.pluginVersion = "9.9.9";
    BootBroker wrongMetadata(MakePluginBootRegistrar(fixture.plan, AcceptTarget));
    BootLease metadataLease;
    BootBrokerError metadataError;
    CHECK(PrepareLease(wrongMetadata, metadataLease, metadataError));
    CHECK(!wrongMetadata.ArmLease(metadataLease.leaseId, metadataLease, metadataError));
    CHECK(metadataError.message.find("lease-plan-mismatch") != std::string::npos);
    CHECK_EQ(gCreateCalls, 0);
    CHECK_EQ(gArmCalls, 0);
}

TEST(plugin_boot_plan_refuses_changed_core_carrier_before_bcd)
{
    BcdRunnerGuard guard;
    BootFixture fixture;
    BootBroker broker(MakePluginBootRegistrar(fixture.plan, AcceptTarget));
    BootBrokerError error;
    BootLease lease;
    CHECK(PrepareLease(broker, lease, error));
    CHECK(WriteBytes(JoinPath(JoinPath(fixture.assetDir, L"bootfiles"),
                              L"initramfs-zjrestore.cpio.gz"),
                     "tampered"));
    CHECK(!broker.ArmLease(lease.leaseId, lease, error));
    CHECK_EQ(error.code, std::string("registrar-failed"));
    CHECK(error.message.find("carrier-hash-mismatch") != std::string::npos);
    CHECK_EQ(gCreateCalls, 0);
    CHECK(gBootSequence.empty());
}

TEST(plugin_boot_requires_target_recheck_before_bcd)
{
    BcdRunnerGuard guard;
    BootFixture fixture;
    BootBroker broker(MakePluginBootRegistrar(fixture.plan,
                                               [](const BootLease&, std::string& log) {
                                                   log = "disk identity changed";
                                                   return false;
                                               }));
    BootBrokerError error;
    BootLease lease;
    CHECK(PrepareLease(broker, lease, error));
    CHECK(!broker.ArmLease(lease.leaseId, lease, error));
    CHECK_EQ(error.code, std::string("registrar-failed"));
    CHECK(error.message.find("target-identity-recheck-failed") != std::string::npos);
    CHECK(error.message.find("disk identity changed") != std::string::npos);
    CHECK_EQ(gCreateCalls, 0);
    CHECK_EQ(gArmCalls, 0);
    CHECK(gBootSequence.empty());
}

TEST(plugin_boot_target_adapter_rejects_identity_mismatch_before_disk_recheck)
{
    seedrecover::PartitionInfo target;
    target.guid = L"00112233-4455-6677-8899-aabbccddeeff";
    target.offsetBytes = 1024 * 1024;
    target.sizeBytes = 100ull * 1024 * 1024;
    const std::string identity =
        seedrecover::BuildStagedTargetIdentity(target, L"SERIAL-1");
    CHECK(!identity.empty());
    auto verify = MakePluginBootTargetVerifier(target, L"SERIAL-1");
    BootLease lease;
    lease.targetIdentity = "different-target";
    std::string error;
    CHECK(!verify(lease, error));
    CHECK(error.find("target identity differs") != std::string::npos);
}

TEST(plugin_boot_prepared_registrar_rechecks_uefi_esp_before_any_write)
{
    BcdRunnerGuard guard;
    BootFixture fixture;
    fixture.plan.platform = PluginBootPlatform::Uefi;
    PreparedPluginBootTarget prepared;
    prepared.plan = fixture.plan;
    prepared.expectedTarget.offsetBytes = 4096;
    prepared.expectedTarget.sizeBytes = 8192;
    prepared.diskSerial = L"SERIAL-1";
    prepared.espIdentity.disk = 0;
    prepared.espIdentity.partition = 1;
    prepared.espIdentity.offset = 1024 * 1024;
    prepared.espIdentity.size = 100ull * 1024 * 1024;
    prepared.espIdentity.guid = L"expected-esp";
    prepared.espIdentity.espType = true;
    prepared.hasEspIdentity = true;
    BootBroker broker(MakePreparedPluginBootRegistrar(
        prepared,
        [](const std::wstring&, EspIdentity& out, std::string&) {
            out = {};
            out.disk = 0;
            out.partition = 2;
            out.offset = 2 * 1024 * 1024;
            out.size = 100ull * 1024 * 1024;
            out.guid = L"other-esp";
            out.espType = true;
            return true;
        }));
    BootBrokerError error;
    BootLease lease;
    CHECK(PrepareLease(broker, lease, error));
    CHECK(!broker.ArmLease(lease.leaseId, lease, error));
    CHECK_EQ(error.code, std::string("registrar-failed"));
    CHECK(error.message.find("uefi-esp-identity-mismatch") != std::string::npos);
    CHECK_EQ(gCreateCalls, 0);
    CHECK_EQ(gArmCalls, 0);
    CHECK(gBootSequence.empty());
}
