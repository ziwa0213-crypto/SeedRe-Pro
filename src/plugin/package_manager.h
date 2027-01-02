#pragma once

#include "boot_broker.h"
#include "plugin_host.h"

#include <functional>
#include <string>
#include <vector>

namespace seedrecover::plugin {

struct PackageError {
    std::string code;
    std::string message;
};

struct PackageInstallResult {
    std::string status;
    std::string pluginId;
    std::string version;
    std::string previousVersion;
    std::wstring packageDir;
    std::vector<std::string> warnings;
};

struct PackageUninstallResult {
    std::string status;
    std::string pluginId;
    bool pluginDataPreserved = true;
};

struct PackageEnableResult {
    std::string status;
    std::string pluginId;
    bool enabled = true;
};

// Deterministic SHA-256 over every plain file in a plugin package except the
// top-level manifest.sig. Each member contributes:
//   UTF-8 relative path with '/' + NUL + file bytes + NUL
// Members are sorted by their UTF-16 relative path. Links/reparse points are
// rejected. The output is lowercase hexadecimal.
bool ComputePluginPackageContentSha256(const std::wstring& packageDir,
                                       std::string& digest,
                                       PackageError& error);

// A real signature verifier must be supplied by the host before package
// installation is enabled. The default is fail-closed. Keeping verification
// injectable also lets package tests exercise staging without weakening the
// production trust decision.
using PackageSignatureVerifier =
    std::function<bool(const PluginRecord&, PackageError&)>;

class PackageManager {
public:
    explicit PackageManager(std::wstring pluginsRoot, std::string hostApi = "1.0.0",
                            PackageSignatureVerifier verifier = {});

    bool Install(const std::wstring& source, PackageInstallResult& out,
                 PackageError& error, const BootBroker* broker = nullptr);
    bool Upgrade(const std::wstring& source, PackageInstallResult& out,
                 PackageError& error, const BootBroker* broker = nullptr);
    bool RecoverPendingUpgrades(PackageError& error,
                                const BootBroker* broker = nullptr);
    bool SetEnabled(const std::string& pluginId, bool enabled,
                    const BootBroker* broker, PackageEnableResult& out,
                    PackageError& error);
    bool Uninstall(const std::string& pluginId, const BootBroker* broker,
                   PackageUninstallResult& out, PackageError& error);
    bool VerifyInstalled(const std::string& pluginId, PluginRecord& out,
                         PackageError& error) const;
    bool ListInstalled(std::vector<PluginRecord>& out, std::string& error) const;

private:
    std::wstring pluginsRoot_;
    std::string hostApi_;
    PackageSignatureVerifier verifier_;
};

}  // namespace seedrecover::plugin
