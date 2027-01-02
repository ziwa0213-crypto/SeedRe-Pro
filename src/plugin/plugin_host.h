#pragma once
#include "../common/json_mini.h"
#include "boot_broker.h"
#include "plugin_manifest.h"

#include <windows.h>

#include <string>
#include <vector>

namespace seedrecover::plugin {

class PluginProcess;

struct PluginRecord {
    std::wstring packageDir;
    Manifest manifest;
    bool manifestValid = false;
    bool signatureVerified = false;
    bool launchable = false;
    bool disabled = false;
    std::string launchState = "not-implemented";
    std::vector<std::string> reasons;
};

// Read-only discovery. It never launches a plugin process.
bool InspectPluginPackage(const std::wstring& packageDir, const std::string& hostApi,
                          PluginRecord& out, std::string& error);
bool DiscoverPlugins(const std::wstring& root, const std::string& hostApi,
                     std::vector<PluginRecord>& out, std::string& error);
bool LaunchPlugin(const PluginRecord& record, PluginProcess& process, std::string& error);

// Launch an installed, signature-verified plugin only for a command that its
// signed manifest declares as unprivileged, non-reboot, low-risk read-only.
// The live process must also advertise the same command through `describe`.
bool InvokePluginReadOnlyCommand(const PluginRecord& record,
                                 const std::string& commandId,
                                 const json_mini::Json& params,
                                 DWORD timeoutMs,
                                 json_mini::Json& result,
                                 std::string& errorCode,
                                 std::string& error);

struct PluginBootJobReceipt {
    std::string leaseId;
    std::string jobId;
    std::string pluginId;
    std::string pluginVersion;
    std::string payloadId;
    std::string state;
    std::vector<std::string> warnings;
};

// Submit one signed, high-risk, elevated, reboot-requiring plugin command.
// The plugin prepares an immutable job first. The core then freezes that job
// id in the one-shot Boot Broker lease, asks the plugin to publish its
// business request, and finally arms the platform boot entry. Any verified
// pre-arm failure cancels both halves. A registrar that reports uncertainty
// leaves the lease in `arming` and is never rolled back here.
bool SubmitPluginBootJob(const PluginRecord& record,
                         const std::string& commandId,
                         const json_mini::Json& params,
                         const std::string& targetIdentity,
                         BootBroker& broker,
                         DWORD timeoutMs,
                         PluginBootJobReceipt& receipt,
                         std::string& errorCode,
                         std::string& error);

// Protocol-level read/query and cancellation of a prepared or pre-arm job.
// Cancel refuses any armed/arming or foreign lease. A matching ready lease is
// cancelled only after the signed plugin confirms removal of its exact job.
bool QueryPluginJob(const PluginRecord& record, const std::string& jobId,
                    DWORD timeoutMs, json_mini::Json& result,
                    std::string& errorCode, std::string& error);
bool CancelPluginJob(const PluginRecord& record, const std::string& jobId,
                     BootBroker& broker, DWORD timeoutMs,
                     json_mini::Json& result, std::string& errorCode,
                     std::string& error);

}  // namespace seedrecover::plugin
