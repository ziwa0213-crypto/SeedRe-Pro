// Disposable-VM-only probe for the production BIOS boot registrar.
// Never run against the developer host: it arms and immediately disarms the
// current Windows BCD bootsequence.
#include "app/plugin_boot.h"
#include "app/staged_identity.h"
#include "boot/bcd.h"
#include "boot/grub.h"
#include "boot/uefi.h"
#include "common/update.h"
#include "disk/disk.h"
#include "plugin/boot_broker.h"

#include <windows.h>
#include <bcrypt.h>

#include <cstdio>
#include <string>

using namespace seedrecover;
using namespace seedrecover::plugin;

namespace {

bool Sha256FileHex(const std::wstring& path, std::string& out) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    bool ok = BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM,
                                          nullptr, 0) == 0 &&
              BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) == 0;
    unsigned char buffer[64 * 1024];
    DWORD got = 0;
    while (ok && ReadFile(file, buffer, sizeof(buffer), &got, nullptr)) {
        if (!got) break;
        ok = BCryptHashData(hash, buffer, got, 0) == 0;
    }
    unsigned char raw[32] = {};
    if (ok) ok = BCryptFinishHash(hash, raw, sizeof(raw), 0) == 0;
    if (hash) BCryptDestroyHash(hash);
    if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
    CloseHandle(file);
    if (!ok) return false;
    static const char kHex[] = "0123456789abcdef";
    out.clear();
    for (unsigned char b : raw) {
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0x0f]);
    }
    return true;
}

bool WriteLog(const std::wstring& path, const std::string& text) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD wrote = 0;
    const bool ok = WriteFile(file, text.data(), static_cast<DWORD>(text.size()),
                              &wrote, nullptr) != 0 && wrote == text.size();
    if (ok) FlushFileBuffers(file);
    CloseHandle(file);
    return ok;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 3 && argc != 4) return 2;
    const std::wstring assetDir = argv[1];
    const std::wstring report = argv[2];
    const bool useUefi = argc == 4 && _wcsicmp(argv[3], L"uefi") == 0;
    if (argc == 4 && !useUefi) return 2;
    const std::wstring initramfs = assetDir + L"\\bootfiles\\initramfs-zjrestore.cpio.gz";
    std::string payloadHash;
    if (!Sha256FileHex(initramfs, payloadHash)) return 3;
    std::string log;

    Manifest manifest;
    manifest.id = "org.seedre.vm-probe";
    manifest.version = "0.0.1";
    manifest.roles = {"feature", "boot-provider"};
    manifest.capabilities = {"boot.request"};
    manifest.hasBoot = true;
    manifest.bootJobSchema = "seedre-vm-boot-probe-1";
    manifest.payloads.push_back({"offline", "bootfiles/initramfs-zjrestore.cpio.gz",
                                 payloadHash});
    PluginBootRegistrationPlan plan;
    plan.platform = useUefi ? PluginBootPlatform::Uefi : PluginBootPlatform::Bios;
    plan.pluginId = manifest.id;
    plan.pluginVersion = manifest.version;
    plan.bootJobSchema = manifest.bootJobSchema;
    plan.payloadId = "offline";
    plan.deployRoot = L"";
    plan.assetDir = assetDir;
    plan.backupDir = assetDir + L"\\plugin-boot-backup";
    CreateDirectoryW(plan.backupDir.c_str(), nullptr);

    PartitionInfo target;
    std::wstring diskSerial;
    for (const auto& disk : EnumerateDisks()) {
        for (const auto& part : disk.parts) {
            if ((part.isSystem || part.letter == L"C") && part.letter.size() == 1) {
                target = part;
                target.diskIndex = disk.index;
                diskSerial = disk.serial;
                break;
            }
        }
        if (!diskSerial.empty() || !target.guid.empty() || target.mbrSignature) break;
    }
    plan.targetIdentity = BuildStagedTargetIdentity(target, diskSerial);
    if (plan.targetIdentity.empty()) {
        WriteLog(report, "PLUGIN_BOOT_BIOS_VM=FAIL\nTARGET_IDENTITY_MISSING\n");
        return 4;
    }
    const std::wstring statePath = assetDir + L"\\boot-broker.json";
    DeleteFileW((statePath + L".lock").c_str());
    DeleteFileW(statePath.c_str());

    std::wstring espRoot;
    if (useUefi) {
        espRoot = MountEsp(log);
        if (espRoot.empty()) {
            WriteLog(report, log + "ESP_MOUNT_FAILED\n");
            return 5;
        }
        plan.deployRoot = espRoot;
    } else {
        plan.deployRoot = SystemDrive();
    }
    std::wstring before;
    bool beforeRead = false;
    bool existedBefore = false;
    if (!useUefi) {
        beforeRead = BcdReadBootsequenceValues(before, log);
        std::string queryLog;
        BcdQueryEntry(TemporaryGuid(), existedBefore, queryLog);
        log += queryLog;
    } else {
        int previousNext = -1;
        beforeRead = UefiReadBootNext(previousNext, log) && previousNext < 0;
    }
    const auto verifyTarget = MakePluginBootTargetVerifier(target, diskSerial);
    std::string leaseId;
    bool armed = false;
    {
        BootBroker broker(MakePluginBootRegistrar(plan, verifyTarget), statePath);
        BootBrokerError brokerError;
        BootLease lease;
        const bool prepared = broker.Healthy(&brokerError) &&
            broker.RegisterManifest(manifest, brokerError) &&
            broker.PrepareLease(manifest.id, "vm-job-1", plan.targetIdentity,
                                "offline", payloadHash, lease, brokerError);
        armed = prepared && broker.ArmLease(lease.leaseId, lease, brokerError);
        log += lease.registrarLog;
        if (!prepared || !armed)
            log += brokerError.code + ": " + brokerError.message + "\n";
        leaseId = lease.leaseId;

        if (armed) {
            bool restored = false;
            bool removed = false;
            if (useUefi) {
                int installed = -1;
                const bool seen = UefiEntryOnEsp(espRoot, true, installed, log) &&
                                  installed >= 0 &&
                                  UefiTempBootStateOk(log, installed);
                log += seen ? "ARM_READBACK=PASS\n" : "ARM_READBACK=FAIL\n";
                if (seen) {
                    restored = UefiRestoreBootNext(-1, log, installed);
                    removed = RemoveUefiBootEntry(log, true);
                }
                log += restored ? "RESTORE=PASS\n" : "RESTORE=FAIL\n";
                log += removed ? "DELETE_TEMP_ENTRY=PASS\n" : "DELETE_TEMP_ENTRY=FAIL\n";
                armed = seen;
            } else {
                std::wstring observed;
                std::string vlog;
                const bool seen = BcdReadBootsequenceValues(observed, vlog) &&
                                  _wcsicmp(observed.c_str(), TemporaryGuid()) == 0;
                log += vlog;
                log += seen ? "ARM_READBACK=PASS\n" : "ARM_READBACK=FAIL\n";
                if (seen) {
                    std::string rlog;
                    restored = BcdRestoreBootsequenceValues(before, TemporaryGuid(), rlog);
                    log += rlog;
                    if (!existedBefore) {
                        std::string dlog;
                        removed = BcdDeleteActiveEntry(TemporaryGuid(), dlog);
                        log += dlog;
                    } else {
                        removed = true;
                    }
                }
                log += restored ? "RESTORE=PASS\n" : "RESTORE=FAIL\n";
                log += removed ? "DELETE_TEMP_ENTRY=PASS\n" : "DELETE_TEMP_ENTRY=FAIL\n";
                armed = seen;
            }
            if (!restored || !removed) armed = false;
            if (armed) {
                BootLease completed;
                if (!broker.CompleteLease(leaseId, "success", completed, brokerError))
                    armed = false;
                else
                    log += completed.durable ? "JOURNAL_COMPLETE=PASS\n"
                                             : "JOURNAL_COMPLETE=FAIL\n";
            }
        }
    }
    if (armed) {
        BootBroker reopened({}, statePath);
        BootBrokerError reopenError;
        BootLease none;
        BootLease old;
        const bool healthy = reopened.Healthy(&reopenError);
        const bool cleared = !reopened.ActiveLease(none);
        const bool found = cleared && reopened.QueryLease(leaseId, old, reopenError) &&
                           old.state == "success";
        log += healthy ? "JOURNAL_REOPEN_HEALTHY=PASS\n" : "JOURNAL_REOPEN_HEALTHY=FAIL\n";
        log += cleared ? "JOURNAL_ACTIVE_CLEARED=PASS\n" : "JOURNAL_ACTIVE_CLEARED=FAIL\n";
        log += found ? "JOURNAL_RELOAD_SUCCESS=PASS\n" : "JOURNAL_RELOAD_SUCCESS=FAIL\n";
        if (!healthy || !cleared || !found) armed = false;
    }
    if (useUefi && !espRoot.empty()) UnmountEsp(espRoot, log);
    const char* probeName = useUefi ? "PLUGIN_BOOT_UEFI_VM" : "PLUGIN_BOOT_BIOS_VM";
    log += std::string(probeName) + (armed ? "=PASS\n" : "=FAIL\n");
    WriteLog(report, log);
    return armed && beforeRead ? 0 : 1;
}
