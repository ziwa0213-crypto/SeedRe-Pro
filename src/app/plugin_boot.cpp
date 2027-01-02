#include "plugin_boot.h"

#include "../boot/bcd.h"
#include "../boot/grub.h"
#include "../boot/uefi.h"
#include "../common/i18n.h"
#include "../common/pathutil.h"
#include "../common/selfarch.h"
#include "../common/update.h"
#include "ops_internal.h"
#include "staged_identity.h"

#include <windows.h>

#include <algorithm>
#include <utility>

namespace seedrecover {
namespace {

bool Fail(std::string& error, const char* code, const std::string& detail) {
    if (!error.empty() && error.back() != '\n') error.push_back('\n');
    error += std::string(code) + ": " + detail + "\n";
    return false;
}

bool SameTextAscii(const std::string& left, const std::string& right) {
    if (left.size() != right.size()) return false;
    for (size_t i = 0; i < left.size(); ++i) {
        unsigned char a = static_cast<unsigned char>(left[i]);
        unsigned char b = static_cast<unsigned char>(right[i]);
        if (a >= 'A' && a <= 'Z') a = static_cast<unsigned char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<unsigned char>(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

bool PlainDirectory(const std::wstring& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES &&
           (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
           (attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
}

bool PlainFile(const std::wstring& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES &&
           (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0 &&
           (attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
}

std::wstring InitramfsPath(const std::wstring& assetDir) {
    return JoinPath(JoinPath(assetDir, L"bootfiles"),
                    L"initramfs-zjrestore.cpio.gz");
}

std::wstring SystemRescuePath() {
    const std::wstring root = ProductRootDir();
    if (root.empty()) return std::wstring();
    return JoinPath(JoinPath(JoinPath(root, L"System"), L"Rescue"),
                    L"initramfs-zjrestore.cpio.gz");
}

bool VerifyDeployedCarrier(const std::wstring& deployedPath,
                           const std::string& expectedSha256, std::string& log) {
    if (!PlainFile(deployedPath))
        return Fail(log, "deployed-payload-missing",
                    "the installed boot payload is missing or not a plain file");
    std::wstring hashError;
    if (!VerifyFileSha256(deployedPath, expectedSha256, hashError))
        return Fail(log, "deployed-carrier-mismatch",
                    "the installed core boot carrier differs from the frozen core SHA-256");
    return true;
}

bool RegisterBios(const plugin::BootLease& lease,
                  const PluginBootRegistrationPlan& plan,
                  const std::string& carrierSha256, std::string& log) {
    std::wstring previous;
    if (!BcdReadBootsequenceValues(previous, log))
        return Fail(log, "bootsequence-read-failed",
                    "cannot snapshot the current one-time boot choice");
    if (!previous.empty())
        return Fail(log, "bootsequence-busy",
                    "another one-time boot choice already exists");

    const std::wstring store = JoinPath(plan.deployRoot, L"Boot\\BCD");
    if (!BcdBackupStoreOrExport(store, plan.backupDir, log))
        return Fail(log, "bcd-backup-failed",
                    "actual BCD store backup did not complete");
    if (!InstallBootLayer(plan.deployRoot, plan.assetDir, log, true))
        return Fail(log, "boot-install-failed",
                    "temporary core boot layer was not installed");
    const std::wstring deployed =
        JoinPath(RescuePayloadDir(plan.deployRoot),
                 L"initramfs-zjrestore.cpio.gz");
    if (!VerifyDeployedCarrier(deployed, carrierSha256, log))
        return false;
    if (!BcdSetBootsequence(TemporaryGuid(), log)) {
        std::string rollback;
        const bool restored = BcdRestoreBootsequenceValues(
            previous, TemporaryGuid(), rollback);
        log += rollback;
        if (!restored)
            return Fail(log, "boot-rollback-incomplete",
                        "bootsequence write failed and original state was not verified");
        return Fail(log, "boot-arm-failed",
                    "bootsequence write or readback failed");
    }
    std::wstring armed;
    if (!BcdReadBootsequenceValues(armed, log) ||
        _wcsicmp(armed.c_str(), TemporaryGuid()) != 0)
        return Fail(log, "boot-arm-verify-failed",
                    "armed bootsequence does not match the temporary entry");

    log += "plugin boot lease armed: plugin=" + lease.pluginId +
           " job=" + lease.jobId + " target=" + lease.targetIdentity + "\n";
    return true;
}

bool RegisterUefi(const plugin::BootLease& lease,
                  const PluginBootRegistrationPlan& plan,
                  const std::string& carrierSha256, std::string& log) {
    int previousNext = -1;
    if (!UefiReadBootNext(previousNext, log))
        return Fail(log, "bootnext-read-failed",
                    "cannot snapshot firmware BootNext");
    if (previousNext >= 0)
        return Fail(log, "bootnext-busy",
                    "another firmware one-time boot choice already exists");
    int existingTemporary = -1;
    if (UefiEntryOnEsp(plan.deployRoot, true, existingTemporary, log))
        return Fail(log, "uefi-temp-entry-busy",
                    "a temporary SeedRecover entry already exists on this ESP");
    if (CurrentSbMode() == SbMode::Bootapp)
        return Fail(log, "uefi-bootapp-unsupported",
                    "plugin boot payloads cannot be substituted through the BCD bootapp path");
    if (CurrentSbMode() == SbMode::Shim && !IsMokEnrolled(plan.assetDir))
        return Fail(log, "uefi-mok-not-enrolled",
                    "the signing key is not enrolled; next boot would enter MokManager instead of the job");

    const std::wstring store = JoinPath(plan.deployRoot,
                                        L"EFI\\Microsoft\\Boot\\BCD");
    if (!BcdBackupStoreOrExport(store, plan.backupDir, log))
        return Fail(log, "bcd-backup-failed",
                    "actual ESP BCD store backup did not complete");

    int installed = -1;
    if (!InstallUefiBootEntry(plan.deployRoot, plan.assetDir, log, true, &installed) ||
        installed < 0) {
        return Fail(log, "boot-install-failed",
                    "temporary UEFI boot entry was not installed");
    }
    // The compact UEFI chain keeps shim/GRUB on the ESP but the kernel and
    // initramfs in <product root>\System\Rescue. Verify that the external
    // carrier is the exact file the firmware will load before arming BootNext.
    const std::wstring deployed = SystemRescuePath();
    if (deployed.empty() ||
        !VerifyDeployedCarrier(deployed, carrierSha256, log)) {
        std::string rollback;
        const bool removed = RemoveUefiBootEntry(rollback, true);
        log += rollback;
        if (!removed)
            return Fail(log, "boot-rollback-incomplete",
                        "installed payload mismatch left the temporary UEFI entry behind");
        return false;
    }
    if (!SetUefiBootNext(log, true, installed)) {
        std::string rollback;
        const bool restored = UefiRestoreBootNext(previousNext, rollback, installed);
        const bool removed = RemoveUefiBootEntry(rollback, true);
        log += rollback;
        if (!restored || !removed)
            return Fail(log, "boot-rollback-incomplete",
                        "BootNext write failed and firmware rollback was not verified");
        return Fail(log, "boot-arm-failed",
                    "firmware BootNext write or readback failed");
    }
    if (!UefiTempBootStateOk(log, installed)) {
        std::string rollback;
        const bool restored = UefiRestoreBootNext(previousNext, rollback, installed);
        const bool removed = RemoveUefiBootEntry(rollback, true);
        log += rollback;
        if (!restored || !removed)
            return Fail(log, "boot-rollback-incomplete",
                        "armed firmware state failed verification and rollback was incomplete");
        return Fail(log, "boot-arm-verify-failed",
                    "firmware BootNext/BootOrder verification failed");
    }

    log += "plugin UEFI boot lease armed: plugin=" + lease.pluginId +
           " job=" + lease.jobId + " bootnum=" + std::to_string(installed) +
           " target=" + lease.targetIdentity + "\n";
    return true;
}

}  // namespace

bool ValidatePluginBootRegistrationPlan(const plugin::BootLease& lease,
                                        const PluginBootRegistrationPlan& plan,
                                        std::string& error) {
    error.clear();
    if (!lease.pluginOwned || lease.pluginId.empty() || lease.pluginVersion.empty() ||
        lease.jobId.empty() || lease.targetIdentity.empty() ||
        lease.bootJobSchema.empty() || lease.payloadId.empty() ||
        lease.payloadPath.empty() || lease.payloadSha256.size() != 64)
        return Fail(error, "lease-invalid", "boot lease metadata is incomplete");
    if (lease.state != "arming")
        return Fail(error, "lease-state-invalid",
                    "boot registrar can only run for an arming lease");
    if (plan.targetIdentity.empty() ||
        !SameTextAscii(plan.targetIdentity, lease.targetIdentity))
        return Fail(error, "target-identity-mismatch",
                    "boot plan target differs from the frozen lease target");
    if (plan.pluginId != lease.pluginId ||
        plan.pluginVersion != lease.pluginVersion ||
        plan.bootJobSchema != lease.bootJobSchema ||
        plan.payloadId != lease.payloadId)
        return Fail(error, "lease-plan-mismatch",
                    "boot plan plugin, version, job schema or payload id differs from the lease");
    const wchar_t rootDrive = plan.deployRoot.empty() ? 0 : plan.deployRoot[0];
    if (plan.deployRoot.size() != 3 || plan.deployRoot[1] != L':' ||
        plan.deployRoot[2] != L'\\' ||
        !((rootDrive >= L'A' && rootDrive <= L'Z') ||
          (rootDrive >= L'a' && rootDrive <= L'z')) ||
        !PlainDirectory(plan.deployRoot))
        return Fail(error, "deploy-root-invalid",
                    "boot deployment root is not a plain drive root");
    if (plan.platform == PluginBootPlatform::Bios &&
        _wcsicmp(plan.deployRoot.c_str(), SystemDrive().c_str()) != 0)
        return Fail(error, "deploy-root-not-system",
                    "BIOS boot lease must target the running system BCD root");
    if (!PlainDirectory(plan.assetDir) ||
        !PlainDirectory(JoinPath(plan.assetDir, L"bootfiles")))
        return Fail(error, "asset-dir-invalid",
                    "boot asset directory or bootfiles subtree is unavailable");
    if (plan.backupDir.empty() || !PlainDirectory(plan.backupDir))
        return Fail(error, "backup-dir-invalid",
                    "BCD backup directory is empty, missing or not a plain directory");
    const std::wstring initramfs = InitramfsPath(plan.assetDir);
    if (!PlainFile(initramfs))
        return Fail(error, "payload-file-missing",
                    "bootfiles\\initramfs-zjrestore.cpio.gz is missing or not a plain file");
    // The core initramfs is the trusted dispatcher carrier. The plugin's own
    // offline payload hash is deliberately different and is verified by that
    // dispatcher against the installed package before switch_root.
    return true;
}

plugin::BootRegistrar MakePluginBootRegistrar(PluginBootRegistrationPlan plan,
                                              PluginBootTargetVerifier verifyTarget) {
    std::string carrierSha256, setupError;
    std::wstring hashError;
    if (!ComputeFileSha256Hex(InitramfsPath(plan.assetDir), carrierSha256,
                              hashError)) {
        setupError = "cannot hash core boot carrier: " + W2U(hashError);
    }
    return [plan = std::move(plan), verifyTarget = std::move(verifyTarget),
            carrierSha256 = std::move(carrierSha256),
            setupError = std::move(setupError)](
               const plugin::BootLease& lease,
               std::string& log) -> plugin::BootRegistrarResult {
        log.clear();
        if (!setupError.empty())
            return Fail(log, "carrier-hash-unavailable", setupError);
        if (!ValidatePluginBootRegistrationPlan(lease, plan, log)) return false;
        if (!verifyTarget)
            return Fail(log, "target-verifier-missing",
                        "no independent target identity verifier is configured");
        if (!verifyTarget(lease, log))
            return Fail(log, "target-identity-recheck-failed",
                        "actual target disk no longer matches the frozen identity");
        std::string currentCarrier;
        std::wstring currentHashError;
        if (!ComputeFileSha256Hex(InitramfsPath(plan.assetDir), currentCarrier,
                                  currentHashError)) {
            return Fail(log, "carrier-hash-unavailable",
                        "cannot re-hash core boot carrier: " +
                            W2U(currentHashError));
        }
        if (currentCarrier != carrierSha256)
            return Fail(log, "carrier-hash-mismatch",
                        "core boot carrier changed after the registrar was created");
        const bool registered = plan.platform == PluginBootPlatform::Uefi
                                    ? RegisterUefi(lease, plan, carrierSha256, log)
                                    : RegisterBios(lease, plan, carrierSha256, log);
        if (registered) return true;
        // Only this explicit code proves that platform rollback did not finish.
        // Other failures were verified as restored and may safely return ready.
        return plugin::BootRegistrarResult(
            false, log.find("boot-rollback-incomplete") != std::string::npos);
    };
}

plugin::BootRegistrar MakePreparedPluginBootRegistrar(
    const PreparedPluginBootTarget& target, EspReader readEsp) {
    auto base = MakePluginBootRegistrar(
        target.plan, MakePluginBootTargetVerifier(target.expectedTarget,
                                                  target.diskSerial));
    const bool uefi = target.plan.platform == PluginBootPlatform::Uefi;
    const std::wstring espRoot = target.plan.deployRoot;
    const EspIdentity expectedEsp = target.espIdentity;
    const bool hasExpectedEsp = target.hasEspIdentity;
    return [base = std::move(base), uefi, espRoot, expectedEsp,
            hasExpectedEsp, readEsp = std::move(readEsp)](
               const plugin::BootLease& lease,
               std::string& log) -> plugin::BootRegistrarResult {
        if (uefi) {
            if (!hasExpectedEsp || !readEsp) {
                log = "uefi-esp-verifier-missing: no frozen ESP identity";
                return false;
            }
            EspIdentity current;
            std::string identityLog;
            if (!readEsp(espRoot, current, identityLog) ||
                !SameEspIdentity(current, expectedEsp)) {
                log = "uefi-esp-identity-mismatch: mounted ESP no longer matches the frozen target";
                if (!identityLog.empty()) log += "\n" + identityLog;
                return false;
            }
        }
        return base(lease, log);
    };
}

PluginBootTargetVerifier MakePluginBootTargetVerifier(
    PartitionInfo expectedTarget, std::wstring diskSerial) {
    const std::string expectedIdentity =
        BuildStagedTargetIdentity(expectedTarget, diskSerial);
    return [expectedTarget = std::move(expectedTarget),
            diskSerial = std::move(diskSerial),
            expectedIdentity](const plugin::BootLease& lease, std::string& error) {
        if (expectedIdentity.empty() ||
            !SameTextAscii(lease.targetIdentity, expectedIdentity)) {
            error = "lease target identity differs from the frozen partition\n";
            return false;
        }
        return RecheckTargetBeforeWrite(expectedTarget, diskSerial,
                                        L"plugin boot arm", error);
    };
}

}  // namespace seedrecover
