#pragma once

#include "../disk/disk.h"
#include "../boot/esp_identity.h"
#include "../plugin/boot_broker.h"

#include <functional>
#include <string>

namespace seedrecover {

enum class PluginBootPlatform {
    Bios,
    Uefi,
};

// A host-resolved boot plan. The registrar never discovers a target or chooses
// boot assets from user input. `assetDir` supplies the trusted core rescue
// carrier; the plugin's separate business payload SHA-256 stays frozen in the
// BootLease and is verified by the offline dispatcher after the package path
// is resolved.
struct PluginBootRegistrationPlan {
    PluginBootPlatform platform = PluginBootPlatform::Bios;
    std::string pluginId;
    std::string pluginVersion;
    std::string bootJobSchema;
    std::string payloadId;
    std::string targetIdentity;
    std::wstring deployRoot;   // BIOS: C:\ ; UEFI: already-mounted ESP root (S:\)
    std::wstring assetDir;     // directory containing bootfiles\...
    std::wstring backupDir;    // actual BCD store backup destination
};

// Production target context for a plugin boot job that changes the running
// Windows system. UEFI acquires the ESP belonging to the same physical disk;
// the paired registrar re-verifies that exact ESP before the base registrar
// performs any BCD or firmware write.
struct PreparedPluginBootTarget {
    PluginBootRegistrationPlan plan;
    PartitionInfo expectedTarget;
    std::wstring diskSerial;
    EspIdentity espIdentity;
    bool hasEspIdentity = false;
};

bool PrepareCurrentSystemPluginBootTarget(
    PreparedPluginBootTarget& out, std::string& error);
void ReleasePreparedPluginBootTarget(PreparedPluginBootTarget& target);

bool ValidatePluginBootRegistrationPlan(const plugin::BootLease& lease,
                                        const PluginBootRegistrationPlan& plan,
                                        std::string& error);

using PluginBootTargetVerifier =
    std::function<bool(const plugin::BootLease&, std::string& error)>;

// The verifier is mandatory and must re-enumerate/verify the actual target
// disk immediately before any BCD/UEFI write. Tests inject a controlled
// verifier; production callers bind the existing target recheck routine.
plugin::BootRegistrar MakePluginBootRegistrar(PluginBootRegistrationPlan plan,
                                              PluginBootTargetVerifier verifyTarget);

// Wraps MakePluginBootRegistrar with a second UEFI ESP identity check. The
// reader is injectable only so tests can prove the no-write mismatch path.
plugin::BootRegistrar MakePreparedPluginBootRegistrar(
    const PreparedPluginBootTarget& target,
    EspReader readEsp = ReadEspIdentity);

// Production adapter for the existing strict target recheck. The caller
// freezes the exact partition and disk serial before constructing the lease.
PluginBootTargetVerifier MakePluginBootTargetVerifier(
    PartitionInfo expectedTarget, std::wstring diskSerial);

}  // namespace seedrecover
