#include "common/pathutil.h"
#include "plugin/boot_broker.h"
#include "plugin/package_manager.h"
#include "plugin/package_signature.h"
#include "plugin/plugin_host.h"
#include "plugin/plugin_process.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using seedrecover::JoinPath;
using seedrecover::MakeDirTree;
using seedrecover::plugin::BootBroker;
using seedrecover::plugin::BootLease;
using seedrecover::plugin::PackageEnableResult;
using seedrecover::plugin::PackageError;
using seedrecover::plugin::PackageInstallResult;
using seedrecover::plugin::PackageManager;
using seedrecover::plugin::PackageUninstallResult;
using seedrecover::plugin::PluginRecord;

namespace {

const char kPluginId[] = "org.seedre.point-restore";

std::wstring Wide(const std::string& value) {
    if (value.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                                         static_cast<int>(value.size()), nullptr, 0);
    if (size <= 0) return {};
    std::wstring out(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                        static_cast<int>(value.size()), &out[0], size);
    return out;
}

void Require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

void RemoveTree(const std::wstring& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) return;
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
        (attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0) {
        WIN32_FIND_DATAW data{};
        HANDLE find = FindFirstFileW(JoinPath(path, L"*").c_str(), &data);
        if (find != INVALID_HANDLE_VALUE) {
            do {
                if (wcscmp(data.cFileName, L".") != 0 &&
                    wcscmp(data.cFileName, L"..") != 0)
                    RemoveTree(JoinPath(path, data.cFileName));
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
    DWORD wrote = 0;
    const bool ok = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()),
                              &wrote, nullptr) && wrote == bytes.size();
    CloseHandle(file);
    return ok;
}

std::string ReadBytes(const std::wstring& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 || size.QuadPart > 4 * 1024 * 1024) {
        CloseHandle(file);
        return {};
    }
    std::string out(static_cast<size_t>(size.QuadPart), '\0');
    DWORD got = 0;
    const bool ok = out.empty() ||
        (ReadFile(file, &out[0], static_cast<DWORD>(out.size()), &got, nullptr) &&
         got == out.size());
    CloseHandle(file);
    return ok ? out : std::string();
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 5) {
        std::fprintf(stderr, "usage: plugin_package_e2e_probe <020-package> <021-package> <pin> <result-json>\n");
        return 2;
    }
    const std::wstring package020 = Wide(argv[1]);
    const std::wstring package021 = Wide(argv[2]);
    const std::string pin = argv[3];
    const std::wstring resultPath = Wide(argv[4]);
    wchar_t cwd[32768] = {};
    if (!GetCurrentDirectoryW(32768, cwd)) {
        std::fprintf(stderr, "PLUGIN-PACKAGE-LIFECYCLE=FAIL:cannot read working directory\n");
        return 1;
    }
    const std::wstring base = JoinPath(JoinPath(JoinPath(cwd, L"temp"), L"scratch"),
                                       L"plugin-package-probe-" +
                                           std::to_wstring(GetCurrentProcessId()));
    const std::wstring plugins = JoinPath(base, L"plugins");
    const std::wstring storeDir = JoinPath(base, L"Store");
    const std::wstring storeFile = JoinPath(storeDir, L"point.bin");
    const std::wstring plugData = JoinPath(base, L"data");
    const std::wstring sentinel = JoinPath(plugData, L"point-store.txt");
    const std::wstring evidence = JoinPath(base, L"result.json");
    RemoveTree(base);
    MakeDirTree(plugins);
    MakeDirTree(JoinPath(storeDir, L"Manager"));
    MakeDirTree(plugData);
    std::string error;
    try {
        Require(!package020.empty() && !package021.empty() && pin.size() == 64,
                "probe arguments are invalid");
        Require(WriteBytes(storeFile, std::string(4096, '\0')),
                "cannot write point store fixture");
        Require(WriteBytes(sentinel, "preserve-this-point-store"),
                "cannot write preserved-data sentinel");
        const std::string sentinelBefore = ReadBytes(sentinel);

        PackageManager manager(plugins, "1.0.0",
            seedrecover::plugin::MakePluginPackageSignatureVerifier({pin}));
        PackageInstallResult install;
        PackageError packageError;
        const bool installed = manager.Install(package020, install, packageError);
        Require(installed && install.status == "installed" && !install.version.empty(),
                "signed base install failed: " + packageError.code + ": " + packageError.message);
        const std::string installedVersion = install.version;

        PluginRecord record;
        const bool verifiedInitial = manager.VerifyInstalled(kPluginId, record, packageError);
        Require(verifiedInitial && record.signatureVerified && record.launchable,
                "installed package did not reverify");
        seedrecover::plugin::PluginProcess sidecar;
        seedrecover::plugin::PluginProcessOptions processOptions;
        processOptions.executable = JoinPath(record.packageDir, L"bin\\point-restore-host.exe");
        processOptions.arguments = L"--store \"" + storeFile + L"\"";
        processOptions.expectedPluginId = kPluginId;
        processOptions.workingDirectory = record.packageDir;
        Require(sidecar.Start(processOptions, error),
                "real sidecar process handshake failed: " + error);
        seedrecover::json_mini::Json params, query;
        params.type = seedrecover::json_mini::Json::Object;
        std::string code;
        const bool readOk = sidecar.Request("read_state", params, 4000, query, code, error);
        Require(readOk,
                "real sidecar read_state failed: " + code + ": " + error);
        Require(query.get("summary") && query.get("summary")->string == "0:0:0",
                "real sidecar did not read the isolated point store");
        params.object["command"].type = seedrecover::json_mini::Json::String;
        params.object["command"].string = "save";
        const bool preflightOk = sidecar.Request("preflight", params, 4000, query, code, error);
        Require(preflightOk,
                "real sidecar preflight command failed: " + code + ": " + error);
        Require(query.get("status") && query.get("status")->string == "blocked" &&
                    query.get("reason") && query.get("reason")->string == "store-not-ready",
                "incomplete point store was not blocked by real preflight");
        Require(sidecar.Shutdown(), "real sidecar did not shut down");

        Require(WriteBytes(JoinPath(record.packageDir, L"bin\\injected.dll"), "x"),
                "cannot inject post-signature fixture");
        const bool tamperRejected = manager.VerifyInstalled(kPluginId, record, packageError);
        Require(!tamperRejected && packageError.code == "signature-not-verified",
                "signed-tree extra file was not rejected");
        DeleteFileW(JoinPath(record.packageDir, L"bin\\injected.dll").c_str());
        const bool recovered = manager.VerifyInstalled(kPluginId, record, packageError);
        Require(recovered,
                "package did not recover after removing the injected file");

        BootBroker broker;
        seedrecover::plugin::BootBrokerError brokerError;
        Require(broker.RegisterManifest(record.manifest, brokerError),
                "cannot register manifest in isolated Boot Broker");
        BootLease active;
        const auto& payload = record.manifest.payloads.at(0);
        Require(broker.PrepareLease(kPluginId, std::string(64, 'a'), "probe-target",
                                    payload.id, payload.sha256, active, brokerError),
                "cannot prepare isolated active lease");
        PackageUninstallResult removed;
        PackageEnableResult enabled;
        const bool blockedUninstall = manager.Uninstall(kPluginId, &broker, removed, packageError);
        Require(!blockedUninstall && packageError.code == "plugin-busy",
                "active lease did not block uninstall");
        const bool blockedDisable = manager.SetEnabled(kPluginId, false, &broker, enabled, packageError);
        Require(!blockedDisable && packageError.code == "plugin-busy",
                "active lease did not block disable");
        const bool blockedUpgrade = manager.Upgrade(package021, install, packageError, &broker);
        Require(!blockedUpgrade && packageError.code == "plugin-busy",
                "active lease did not block upgrade");
        Require(broker.CancelLease(active.leaseId, active, brokerError),
                "cannot cancel isolated lease");

        const bool upgraded = manager.Upgrade(package021, install, packageError, &broker);
        Require(upgraded && install.status == "upgraded" && !install.version.empty() &&
                    install.version != installedVersion,
                "signed upgrade failed: " + packageError.code + ": " + packageError.message);
        const std::string upgradedVersion = install.version;
        const bool disabled = manager.SetEnabled(kPluginId, false, &broker, enabled, packageError);
        Require(disabled && !enabled.enabled,
                "disable failed");
        const bool disabledVerify = manager.VerifyInstalled(kPluginId, record, packageError);
        Require(!disabledVerify && packageError.code == "plugin-disabled",
                "disabled plugin was still launchable");
        const bool reenabled = manager.SetEnabled(kPluginId, true, &broker, enabled, packageError);
        Require(reenabled && enabled.enabled,
                "enable failed");
        const bool verifiedUpgrade = manager.VerifyInstalled(kPluginId, record, packageError);
        Require(verifiedUpgrade && record.manifest.version == upgradedVersion,
                "enabled upgraded package did not reverify");
        const bool uninstalled = manager.Uninstall(kPluginId, &broker, removed, packageError);
        Require(uninstalled && removed.pluginDataPreserved,
                "uninstall failed: " + packageError.code + ": " + packageError.message);
        const bool absentAfterUninstall = manager.VerifyInstalled(kPluginId, record, packageError);
        Require(!absentAfterUninstall,
                "uninstalled package remained launchable");
        Require(ReadBytes(sentinel) == sentinelBefore && sentinelBefore == "preserve-this-point-store",
                "point-store sentinel was modified by uninstall");

        const std::string result =
            "{\n"
            "  \"schema\": \"seedre-point-restore-plugin-lifecycle-1\",\n"
            "  \"verdict\": \"PASS\",\n"
            "  \"installed_version\": \"" + installedVersion + "\",\n"
            "  \"upgraded_version\": \"" + upgradedVersion + "\",\n"
            "  \"signature_verified\": true,\n"
            "  \"real_sidecar_read\": true,\n"
            "  \"preflight_blocked_incomplete_store\": true,\n"
            "  \"active_lease_blocked\": [\"uninstall\",\"disable\",\"upgrade\"],\n"
            "  \"disable_enable\": true,\n"
            "  \"uninstall_preserved_data\": true,\n"
            "  \"note\": \"Formal release certificate is not this temporary test signer.\"\n"
            "}\n";
        MakeDirTree(evidence.substr(0, evidence.find_last_of(L"\\")));
        Require(WriteBytes(evidence, result), "cannot write probe evidence");
        MakeDirTree(resultPath.substr(0, resultPath.find_last_of(L"\\")));
        Require(CopyFileW(evidence.c_str(), resultPath.c_str(), FALSE) != 0,
                "cannot publish probe result");
        std::printf("PLUGIN-PACKAGE-LIFECYCLE=PASS\n");
        RemoveTree(base);
        return 0;
    } catch (const std::exception& exc) {
        std::fprintf(stderr, "PLUGIN-PACKAGE-LIFECYCLE=FAIL:%s\n", exc.what());
        // Preserve the failed isolated tree for diagnosis instead of hiding it.
        return 1;
    }
}
