#pragma once
#include "plugin_manifest.h"

#include <functional>
#include <map>
#include <mutex>
#include <string>

namespace seedrecover::plugin {

struct BootBrokerError {
    std::string code;
    std::string message;
};

struct BootLease {
    std::string leaseId;
    std::string state;
    bool pluginOwned = true;
    std::string pluginId;
    std::string pluginVersion;
    std::string jobId;
    std::string targetIdentity;
    std::string bootJobSchema;
    std::string payloadId;
    std::string payloadPath;
    std::string payloadSha256;
    std::string registrarLog;
    // OS boot identifier captured when the physical next-boot entry was
    // verified. Loading the journal in a later boot without anything else can
    // distinguish a real reboot from another process in the arming session.
    std::string armedBootId;
    // True only when the latest lease state was committed to the configured
    // journal. A volatile broker with no journal reports false.
    bool durable = false;
};

// Deterministic reboot-reconciliation test seam. Empty restores the native
// SYSTEM_BOOT_ENVIRONMENT_INFORMATION identifier.
void BootBrokerSetBootIdentifierForTest(const std::string& identifier);

// A registrar must report uncertainty separately from a verified rollback.
// `armed=true` means the exact lease is durably armed. `armed=false` with
// `uncertain=false` means the registrar restored (or never changed) the prior
// next-boot state. `uncertain=true` means a partial platform write may remain;
// the broker keeps the lease in `arming`, blocks new work, and requires an
// independent inspection before RecoverInterruptedLease. The implicit bool
// constructor keeps simple test registrars concise without weakening that
// distinction in production.
struct BootRegistrarResult {
    bool armed = false;
    bool uncertain = false;
    BootRegistrarResult() = default;
    BootRegistrarResult(bool value) : armed(value) {}
    BootRegistrarResult(bool value, bool unknown) : armed(value), uncertain(unknown) {}
};

using BootRegistrar = std::function<BootRegistrarResult(const BootLease&, std::string& error)>;

// Machine-wide core state path inside the single product root. Empty means the
// product root is unavailable; never substitute a second state directory.
std::wstring DefaultBootBrokerStateFile();

class BootBroker {
public:
    // stateFile must be an absolute, host-owned path. With a state file, the
    // constructor loads the journal and any read/parse error makes all lease
    // operations fail closed until the corrupted state is handled by an admin.
    explicit BootBroker(BootRegistrar registrar = {}, std::wstring stateFile = {});
    ~BootBroker();
    BootBroker(const BootBroker&) = delete;
    BootBroker& operator=(const BootBroker&) = delete;

    bool Healthy(BootBrokerError* error = nullptr) const;

    bool RegisterManifest(const Manifest& manifest, BootBrokerError& error);
    bool PrepareLease(const std::string& pluginId, const std::string& jobId,
                      const std::string& targetIdentity, const std::string& payloadId,
                      const std::string& payloadSha256, BootLease& out,
                      BootBrokerError& error);
    bool ReserveCoreBoot(const std::string& owner, const std::string& jobId,
                         const std::string& targetIdentity, BootLease& out,
                         BootBrokerError& error);
    bool ArmLease(const std::string& leaseId, BootLease& out, BootBrokerError& error);
    bool CancelLease(const std::string& leaseId, BootLease& out, BootBrokerError& error);
    bool CompleteLease(const std::string& leaseId, const std::string& outcome,
                       BootLease& out, BootBrokerError& error);
    // Only call after independently checking that no plugin boot entry is
    // still able to execute. It never infers that from the journal alone.
    bool RecoverInterruptedLease(const std::string& leaseId, BootLease& out,
                                 BootBrokerError& error);
    bool QueryLease(const std::string& leaseId, BootLease& out,
                    BootBrokerError& error) const;
    bool ActiveLease(BootLease& out) const;

private:
    static bool Fail(BootBrokerError& error, const char* code, const std::string& message);
    bool StorageReady(BootBrokerError& error) const;
    bool PersistLocked(BootBrokerError& error) const;
    bool AcquireStateLock();
    void LoadJournal();
    std::map<std::string, Manifest> manifests_;
    std::map<std::string, BootLease> leases_;
    std::string activeId_;
    BootRegistrar registrar_;
    unsigned long long sequence_ = 0;
    std::wstring stateFile_;
    void* stateLock_ = nullptr;
    BootBrokerError startupError_;
    bool storageReady_ = true;
    mutable std::mutex mutex_;
};

}  // namespace seedrecover::plugin
