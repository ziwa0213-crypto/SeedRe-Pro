#include "tiny_test.h"

#include "common/pathutil.h"
#include "plugin/boot_broker.h"
#include "plugin/package_manager.h"

#include <windows.h>
#include <bcrypt.h>
#include <winioctl.h>

#include <atomic>
#include <cstring>
#include <string>
#include <vector>

using seedrecover::MakeDirTree;
using seedrecover::JoinPath;
using seedrecover::plugin::BootBroker;
using seedrecover::plugin::BootBrokerError;
using seedrecover::plugin::BootLease;
using seedrecover::plugin::PackageError;
using seedrecover::plugin::PackageEnableResult;
using seedrecover::plugin::PackageInstallResult;
using seedrecover::plugin::PackageManager;
using seedrecover::plugin::PackageUninstallResult;
using seedrecover::plugin::PluginRecord;

namespace {

const char kPluginId[] = "org.seedre.point-restore";

void RemoveFixture(const std::wstring& path) {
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
                    RemoveFixture(JoinPath(path, data.cFileName));
            } while (FindNextFileW(find, &data));
            FindClose(find);
        }
    }
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        RemoveDirectoryW(path.c_str());
    } else {
        SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(path.c_str());
    }
}

bool WriteBytes(const std::wstring& path, const std::string& bytes) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written,
                              nullptr) != 0 &&
                    static_cast<size_t>(written) == bytes.size();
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
    std::string bytes(static_cast<size_t>(size.QuadPart), '\0');
    DWORD got = 0;
    const bool ok = bytes.empty() ||
                    (ReadFile(file, &bytes[0], static_cast<DWORD>(bytes.size()), &got,
                              nullptr) != 0 &&
                     static_cast<size_t>(got) == bytes.size());
    CloseHandle(file);
    return ok ? bytes : std::string();
}

bool DirectoryEmptyOrMissing(const std::wstring& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) return true;
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) return false;
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW(JoinPath(path, L"*").c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) return false;
    bool empty = true;
    do {
        if (wcscmp(data.cFileName, L".") != 0 && wcscmp(data.cFileName, L"..") != 0) {
            empty = false;
            break;
        }
    } while (FindNextFileW(find, &data));
    FindClose(find);
    return empty;
}

std::string Sha256Hex(const std::string& bytes) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    unsigned char raw[32] = {};
    bool ok = BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 &&
              BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) == 0 &&
              BCryptHashData(hash, reinterpret_cast<PUCHAR>(
                                        const_cast<char*>(bytes.data())),
                             static_cast<ULONG>(bytes.size()), 0) == 0 &&
              BCryptFinishHash(hash, raw, sizeof(raw), 0) == 0;
    if (hash) BCryptDestroyHash(hash);
    if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
    if (!ok) return {};
    static const char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (const unsigned char b : raw) {
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0x0f]);
    }
    return out;
}

bool MakeJunction(const std::wstring& link, const std::wstring& target) {
    if (!CreateDirectoryW(link.c_str(), nullptr)) return false;
    const std::wstring substitute = L"\\??\\" + target;
    std::vector<unsigned char> buffer(
        16 + (substitute.size() + 1 + target.size() + 1) * sizeof(wchar_t));
    const DWORD tag = static_cast<DWORD>(IO_REPARSE_TAG_MOUNT_POINT);
    const WORD length = static_cast<WORD>(buffer.size() - 8);
    const WORD substituteLength = static_cast<WORD>(substitute.size() * 2);
    const WORD printOffset = static_cast<WORD>((substitute.size() + 1) * 2);
    const WORD printLength = static_cast<WORD>(target.size() * 2);
    std::memcpy(buffer.data(), &tag, 4);
    std::memcpy(buffer.data() + 4, &length, 2);
    std::memcpy(buffer.data() + 10, &substituteLength, 2);
    std::memcpy(buffer.data() + 12, &printOffset, 2);
    std::memcpy(buffer.data() + 14, &printLength, 2);
    std::memcpy(buffer.data() + 16, substitute.c_str(), (substitute.size() + 1) * 2);
    std::memcpy(buffer.data() + 16 + printOffset, target.c_str(), (target.size() + 1) * 2);
    HANDLE handle = CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
                                nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    DWORD returned = 0;
    const bool ok = DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, buffer.data(),
                                    static_cast<DWORD>(buffer.size()), nullptr, 0,
                                    &returned, nullptr) != 0;
    CloseHandle(handle);
    return ok;
}

std::wstring MakePackage(const std::wstring& parent, const std::string& version,
                         const std::string& payload) {
    const std::wstring source = JoinPath(parent, L"source-" +
        std::wstring(version.begin(), version.end()));
    MakeDirTree(JoinPath(source, L"bin"));
    MakeDirTree(JoinPath(source, L"offline"));
    const std::string entry = "MZ plugin host";
    WriteBytes(JoinPath(source, L"bin\\point-restore-host.exe"), entry);
    WriteBytes(JoinPath(source, L"offline\\point-restore.cpio.gz"), payload);
    const std::string manifest =
        "{\n"
        "  \"schema\": \"seedre-plugin-manifest-1\",\n"
        "  \"id\": \"org.seedre.point-restore\",\n"
        "  \"display_name\": {\"en-US\": \"Point Restore\"},\n"
        "  \"publisher\": \"SeedRecover\",\n"
        "  \"version\": \"" + version + "\",\n"
        "  \"host_api\": {\"min\": \"1.0.0\", \"max_exclusive\": \"2.0.0\"},\n"
        "  \"platform\": {\"os\": [\"win10\", \"win11\"], \"arch\": [\"x64\", \"x86\"]},\n"
        "  \"roles\": [\"feature\", \"boot-provider\"],\n"
        "  \"entry\": {\"kind\": \"process\", "
        "\"path\": \"bin/point-restore-host.exe\", \"sha256\": \"" +
        Sha256Hex(entry) +
        "\", \"protocol\": \"seedre-plugin-ipc-1\"},\n"
        "  \"capabilities\": [\"ui.commands\", \"job.submit\", "
        "\"plugin.storage\", \"disk.plan\", \"boot.request\"],\n"
        "  \"data\": {\"root\": \"point-restore\", \"uninstall\": \"preserve\"},\n"
        "  \"boot\": {\"job_schema\": \"seedre-point-restore-job-1\", "
        "\"payloads\": [{\"id\": \"point-restore-offline\", "
        "\"path\": \"offline/point-restore.cpio.gz\", \"sha256\": \"" +
        Sha256Hex(payload) +
        "\"}]},\n"
        "  \"commands\": []\n"
        "}\n";
    WriteBytes(JoinPath(source, L"manifest.json"), manifest);
    return source;
}

bool AcceptAll(const PluginRecord&, PackageError&) { return true; }

struct Fixture {
    std::wstring base;
    std::wstring sourceParent;
    std::wstring plugins;
    std::wstring data;

    Fixture() {
        static std::atomic<unsigned long> sequence{0};
        wchar_t cwd[32768] = {};
        GetCurrentDirectoryW(32768, cwd);
        const std::wstring scratch = JoinPath(JoinPath(cwd, L"temp"), L"scratch");
        MakeDirTree(scratch);
        base = JoinPath(scratch, L"package-manager-" +
                          std::to_wstring(GetCurrentProcessId()) + L"-" +
                          std::to_wstring(++sequence));
        MakeDirTree(base);
        sourceParent = JoinPath(base, L"source");
        plugins = JoinPath(base, L"plugins");
        data = JoinPath(base, L"data");
        MakeDirTree(sourceParent);
        MakeDirTree(data);
    }
    ~Fixture() { RemoveFixture(base); }

    std::wstring Installed(std::string id = kPluginId) const {
        return JoinPath(plugins, std::wstring(id.begin(), id.end()));
    }
};

bool CopyPackageTree(const std::wstring& source, const std::wstring& target) {
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW(JoinPath(source, L"*").c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) return false;
    if (!MakeDirTree(target)) { FindClose(find); return false; }
    bool ok = true;
    do {
        if (wcscmp(data.cFileName, L".") == 0 || wcscmp(data.cFileName, L"..") == 0)
            continue;
        const std::wstring from = JoinPath(source, data.cFileName);
        const std::wstring to = JoinPath(target, data.cFileName);
        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            ok = CopyPackageTree(from, to) && ok;
        else
            ok = CopyFileW(from.c_str(), to.c_str(), FALSE) && ok;
    } while (FindNextFileW(find, &data));
    FindClose(find);
    return ok;
}

bool WriteUpgradeMarker(const Fixture& fixture, const std::string& oldDir,
                        const std::string& newDir, const std::string& oldDigest,
                        const std::string& newDigest) {
    const std::wstring staging = JoinPath(fixture.plugins, L".staging");
    MakeDirTree(staging);
    const std::string json =
        "{\n"
        "  \"schema\": \"seedre-plugin-upgrade-1\",\n"
        "  \"plugin_id\": \"org.seedre.point-restore\",\n"
        "  \"old_version\": \"0.1.0\",\n"
        "  \"new_version\": \"0.2.0\",\n"
        "  \"old_dir\": \"" + oldDir + "\",\n"
        "  \"new_dir\": \"" + newDir + "\",\n"
        "  \"old_digest\": \"" + oldDigest + "\",\n"
        "  \"new_digest\": \"" + newDigest + "\"\n"
        "}\n";
    return WriteBytes(JoinPath(staging, L"upgrade-org.seedre.point-restore.json"), json);
}

}  // namespace

TEST(package_manager_install_and_idempotent_retry)
{
    Fixture fixture;
    PackageManager manager(fixture.plugins, "1.0.0", AcceptAll);
    const std::wstring source = MakePackage(fixture.sourceParent, "0.1.0", "offline payload");
    PackageInstallResult result;
    PackageError error;
    CHECK(manager.Install(source, result, error));
    CHECK_EQ(result.status, std::string("installed"));
    CHECK_EQ(result.pluginId, std::string(kPluginId));
    CHECK_EQ(result.version, std::string("0.1.0"));
    CHECK(GetFileAttributesW(JoinPath(fixture.Installed(), L"manifest.json").c_str()) !=
          INVALID_FILE_ATTRIBUTES);

    CHECK(manager.Install(source, result, error));
    CHECK_EQ(result.status, std::string("already-installed"));
}

TEST(package_manager_different_package_never_overwrites_installed_version)
{
    Fixture fixture;
    PackageManager manager(fixture.plugins, "1.0.0", AcceptAll);
    const std::wstring original = MakePackage(fixture.sourceParent, "0.1.0", "first payload");
    PackageInstallResult result;
    PackageError error;
    CHECK(manager.Install(original, result, error));

    const std::wstring changed = MakePackage(fixture.sourceParent, "0.2.0", "second payload");
    CHECK(!manager.Install(changed, result, error));
    CHECK_EQ(error.code, std::string("already-installed"));
    const std::string installedManifest =
        ReadBytes(JoinPath(fixture.Installed(), L"manifest.json"));
    CHECK(installedManifest.find("\"version\": \"0.1.0\"") != std::string::npos);
    CHECK(installedManifest.find("\"version\": \"0.2.0\"") == std::string::npos);
}

TEST(package_manager_refuses_unsigned_package_by_default)
{
    Fixture fixture;
    PackageManager manager(fixture.plugins, "1.0.0");
    const std::wstring source = MakePackage(fixture.sourceParent, "0.1.0", "offline payload");
    PackageInstallResult result;
    PackageError error;
    CHECK(!manager.Install(source, result, error));
    CHECK_EQ(error.code, std::string("signature-not-verified"));
    CHECK(GetFileAttributesW(fixture.Installed().c_str()) == INVALID_FILE_ATTRIBUTES);
}

TEST(package_manager_hash_mismatch_does_not_publish_or_leave_staging)
{
    Fixture fixture;
    PackageManager manager(fixture.plugins, "1.0.0", AcceptAll);
    const std::wstring source = MakePackage(fixture.sourceParent, "0.1.0", "offline payload");
    CHECK(WriteBytes(JoinPath(source, L"offline\\point-restore.cpio.gz"), "tampered"));
    PackageInstallResult result;
    PackageError error;
    CHECK(!manager.Install(source, result, error));
    CHECK_EQ(error.code, std::string("package-invalid"));
    CHECK(GetFileAttributesW(fixture.Installed().c_str()) == INVALID_FILE_ATTRIBUTES);
    const std::wstring stagingRoot = JoinPath(fixture.plugins, L".staging");
    CHECK(DirectoryEmptyOrMissing(stagingRoot));
}

TEST(package_manager_uninstall_preserves_data_and_refuses_active_lease)
{
    Fixture fixture;
    PackageManager manager(fixture.plugins, "1.0.0", AcceptAll);
    const std::wstring source = MakePackage(fixture.sourceParent, "0.1.0", "offline payload");
    PackageInstallResult installed;
    PackageError error;
    CHECK(manager.Install(source, installed, error));

    const std::wstring sentinel =
        JoinPath(JoinPath(fixture.data, L"org.seedre.point-restore"), L"point-store.txt");
    MakeDirTree(JoinPath(fixture.data, L"org.seedre.point-restore"));
    CHECK(WriteBytes(sentinel, "keep"));

    PluginRecord record;
    std::string inspectError;
    CHECK(seedrecover::plugin::InspectPluginPackage(fixture.Installed(), "1.0.0", record,
                                                    inspectError));
    CHECK(record.manifestValid);
    BootBroker broker;
    BootBrokerError brokerError;
    CHECK(broker.RegisterManifest(record.manifest, brokerError));
    BootLease lease;
    const auto& payload = record.manifest.payloads[0];
    CHECK(broker.PrepareLease(record.manifest.id, "job-1", "disk-guid:x", payload.id,
                              payload.sha256, lease, brokerError));

    PackageUninstallResult result;
    CHECK(!manager.Uninstall(record.manifest.id, &broker, result, error));
    CHECK_EQ(error.code, std::string("plugin-busy"));
    CHECK(GetFileAttributesW(fixture.Installed().c_str()) != INVALID_FILE_ATTRIBUTES);

    CHECK(broker.CancelLease(lease.leaseId, lease, brokerError));
    CHECK(manager.Uninstall(record.manifest.id, &broker, result, error));
    CHECK_EQ(result.status, std::string("uninstalled"));
    CHECK(result.pluginDataPreserved);
    CHECK(GetFileAttributesW(fixture.Installed().c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK_EQ(ReadBytes(sentinel), std::string("keep"));
}

TEST(package_manager_rejects_reparse_without_touching_external_target)
{
    Fixture fixture;
    PackageManager manager(fixture.plugins, "1.0.0", AcceptAll);
    const std::wstring source = MakePackage(fixture.sourceParent, "0.1.0", "offline payload");
    const std::wstring outside = JoinPath(fixture.base, L"outside");
    MakeDirTree(outside);
    const std::wstring sentinel = JoinPath(outside, L"keep.txt");
    CHECK(WriteBytes(sentinel, "must-survive"));
    CHECK(MakeJunction(JoinPath(source, L"link"), outside));

    PackageInstallResult result;
    PackageError error;
    CHECK(!manager.Install(source, result, error));
    CHECK_EQ(error.code, std::string("package-invalid"));
    CHECK(GetFileAttributesW(fixture.Installed().c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK_EQ(ReadBytes(sentinel), std::string("must-survive"));
}

TEST(package_manager_uninstall_refuses_reparse_package_directory)
{
    Fixture fixture;
    PackageManager manager(fixture.plugins, "1.0.0", AcceptAll);
    const std::wstring outside = JoinPath(fixture.base, L"outside");
    MakeDirTree(outside);
    const std::wstring sentinel = JoinPath(outside, L"keep.txt");
    CHECK(WriteBytes(sentinel, "must-survive"));
    CHECK(MakeDirTree(fixture.plugins));
    CHECK(MakeJunction(fixture.Installed(), outside));

    PackageUninstallResult result;
    PackageError error;
    CHECK(!manager.Uninstall(kPluginId, nullptr, result, error));
    CHECK_EQ(error.code, std::string("invalid-plugin-path"));
    CHECK_EQ(ReadBytes(sentinel), std::string("must-survive"));
}

TEST(package_manager_list_installed_ignores_staging_directory)
{
    Fixture fixture;
    PackageManager manager(fixture.plugins, "1.0.0", AcceptAll);
    const std::wstring source = MakePackage(fixture.sourceParent, "0.1.0", "offline payload");
    const std::wstring staging = JoinPath(fixture.plugins, L".staging");
    CHECK(MakeDirTree(staging));
    CHECK(MoveFileExW(source.c_str(), JoinPath(staging, L"partial").c_str(), 0) != 0);

    std::vector<PluginRecord> records;
    std::string error;
    CHECK(manager.ListInstalled(records, error));
    CHECK(records.empty());
    CHECK(error.empty());
}

TEST(package_manager_reverifies_staged_copy_before_publish)
{
    Fixture fixture;
    int verifyCalls = 0;
    PackageManager manager(fixture.plugins, "1.0.0",
                           [&](const PluginRecord&, PackageError&) {
                               return ++verifyCalls == 1;
                           });
    const std::wstring source = MakePackage(fixture.sourceParent, "0.1.0", "offline payload");
    PackageInstallResult result;
    PackageError error;
    CHECK(!manager.Install(source, result, error));
    CHECK_EQ(error.code, std::string("signature-not-verified"));
    CHECK_EQ(verifyCalls, 2);
    CHECK(GetFileAttributesW(fixture.Installed().c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK(DirectoryEmptyOrMissing(JoinPath(fixture.plugins, L".staging")));
}

TEST(package_manager_install_refuses_active_plugin_lease)
{
    Fixture fixture;
    PackageManager manager(fixture.plugins, "1.0.0", AcceptAll);
    const std::wstring original = MakePackage(fixture.sourceParent, "0.1.0", "first payload");
    PackageInstallResult result;
    PackageError error;
    CHECK(manager.Install(original, result, error));

    PluginRecord record;
    std::string inspectError;
    CHECK(seedrecover::plugin::InspectPluginPackage(fixture.Installed(), "1.0.0", record,
                                                    inspectError));
    CHECK(record.manifestValid);
    BootBroker broker;
    BootBrokerError brokerError;
    CHECK(broker.RegisterManifest(record.manifest, brokerError));
    BootLease lease;
    const auto& payload = record.manifest.payloads[0];
    CHECK(broker.PrepareLease(record.manifest.id, "job-active", "disk-guid:x", payload.id,
                              payload.sha256, lease, brokerError));

    const std::wstring changed = MakePackage(fixture.sourceParent, "0.2.0", "second payload");
    CHECK(!manager.Install(changed, result, error, &broker));
    CHECK_EQ(error.code, std::string("plugin-busy"));
    CHECK(GetFileAttributesW(JoinPath(fixture.Installed(), L"manifest.json").c_str()) !=
          INVALID_FILE_ATTRIBUTES);
}

TEST(package_manager_upgrade_replaces_package_and_preserves_data)
{
    Fixture fixture;
    PackageManager manager(fixture.plugins, "1.0.0", AcceptAll);
    const std::wstring original = MakePackage(fixture.sourceParent, "0.1.0", "old payload");
    const std::wstring replacement = MakePackage(fixture.sourceParent, "0.2.0", "new payload");
    PackageInstallResult installed, upgraded;
    PackageError error;
    CHECK(manager.Install(original, installed, error));
    CHECK(manager.Upgrade(original, upgraded, error));
    CHECK_EQ(upgraded.status, std::string("already-installed"));
    const std::wstring sentinel =
        JoinPath(JoinPath(fixture.data, L"org.seedre.point-restore"), L"point-store.txt");
    MakeDirTree(JoinPath(fixture.data, L"org.seedre.point-restore"));
    CHECK(WriteBytes(sentinel, "keep"));
    CHECK(manager.Upgrade(replacement, upgraded, error));
    CHECK_EQ(upgraded.status, std::string("upgraded"));
    CHECK_EQ(upgraded.previousVersion, std::string("0.1.0"));
    CHECK_EQ(upgraded.version, std::string("0.2.0"));
    PluginRecord record;
    CHECK(manager.VerifyInstalled(kPluginId, record, error));
    CHECK_EQ(record.manifest.version, std::string("0.2.0"));
    CHECK_EQ(ReadBytes(sentinel), std::string("keep"));
    CHECK(DirectoryEmptyOrMissing(JoinPath(fixture.plugins, L".staging")));
}

TEST(package_manager_upgrade_rejects_same_version_and_active_lease)
{
    Fixture fixture;
    PackageManager manager(fixture.plugins, "1.0.0", AcceptAll);
    const std::wstring original = MakePackage(fixture.sourceParent, "0.1.0", "old payload");
    PackageInstallResult installed, changed;
    PackageError error;
    CHECK(manager.Install(original, installed, error));
    const std::wstring sameVersion = MakePackage(fixture.sourceParent, "0.1.0", "different payload");
    CHECK(!manager.Upgrade(sameVersion, changed, error));
    CHECK_EQ(error.code, std::string("same-version"));

    const std::wstring newer = MakePackage(fixture.sourceParent, "0.2.0", "new payload");
    PluginRecord record;
    CHECK(manager.VerifyInstalled(kPluginId, record, error));
    BootBroker broker;
    BootBrokerError brokerError;
    CHECK(broker.RegisterManifest(record.manifest, brokerError));
    BootLease lease;
    CHECK(broker.PrepareLease(record.manifest.id, "upgrade-busy", "disk-guid:x",
                              record.manifest.payloads[0].id,
                              record.manifest.payloads[0].sha256, lease, brokerError));
    CHECK(!manager.Upgrade(newer, changed, error, &broker));
    CHECK_EQ(error.code, std::string("plugin-busy"));
    CHECK(ReadBytes(JoinPath(fixture.Installed(), L"manifest.json")).find(
              "\"version\": \"0.1.0\"") != std::string::npos);
}

TEST(package_manager_recovers_all_interrupted_upgrade_states)
{
    // Interrupted before moving the old tree: staging is removed, old stays.
    {
        Fixture fixture;
        PackageManager manager(fixture.plugins, "1.0.0", AcceptAll);
        const std::wstring oldSource = MakePackage(fixture.sourceParent, "0.1.0", "old payload");
        const std::wstring newSource = MakePackage(fixture.sourceParent, "0.2.0", "new payload");
        PackageInstallResult installed;
        PackageError error;
        CHECK(manager.Install(oldSource, installed, error));
        std::string oldDigest, newDigest;
        CHECK(seedrecover::plugin::ComputePluginPackageContentSha256(
            fixture.Installed(), oldDigest, error));
        CHECK(seedrecover::plugin::ComputePluginPackageContentSha256(
            newSource, newDigest, error));
        const std::wstring staging = JoinPath(fixture.plugins, L".staging");
        CHECK(CopyPackageTree(newSource, JoinPath(staging, L"new-staged")));
        CHECK(WriteUpgradeMarker(fixture, "old-moved", "new-staged", oldDigest, newDigest));
        CHECK(manager.RecoverPendingUpgrades(error));
        CHECK(ReadBytes(JoinPath(fixture.Installed(), L"manifest.json")).find(
                  "\"version\": \"0.1.0\"") != std::string::npos);
        CHECK(GetFileAttributesW(JoinPath(staging, L"new-staged").c_str()) ==
              INVALID_FILE_ATTRIBUTES);
    }

    // Interrupted after moving old aside but before publishing: restore old.
    {
        Fixture fixture;
        PackageManager manager(fixture.plugins, "1.0.0", AcceptAll);
        const std::wstring oldSource = MakePackage(fixture.sourceParent, "0.1.0", "old payload");
        const std::wstring newSource = MakePackage(fixture.sourceParent, "0.2.0", "new payload");
        PackageInstallResult installed;
        PackageError error;
        CHECK(manager.Install(oldSource, installed, error));
        const std::wstring staging = JoinPath(fixture.plugins, L".staging");
        const std::wstring oldMoved = JoinPath(staging, L"old-moved");
        CHECK(CopyPackageTree(fixture.Installed(), oldMoved));
        RemoveFixture(fixture.Installed());
        CHECK(CopyPackageTree(newSource, JoinPath(staging, L"new-staged")));
        std::string oldDigest, newDigest;
        CHECK(seedrecover::plugin::ComputePluginPackageContentSha256(
            oldMoved, oldDigest, error));
        CHECK(seedrecover::plugin::ComputePluginPackageContentSha256(
            newSource, newDigest, error));
        CHECK(WriteUpgradeMarker(fixture, "old-moved", "new-staged", oldDigest, newDigest));
        CHECK(manager.RecoverPendingUpgrades(error));
        CHECK(ReadBytes(JoinPath(fixture.Installed(), L"manifest.json")).find(
                  "\"version\": \"0.1.0\"") != std::string::npos);
        CHECK(GetFileAttributesW(oldMoved.c_str()) == INVALID_FILE_ATTRIBUTES);
    }

    // Interrupted after publish but before cleanup: keep new, remove old.
    {
        Fixture fixture;
        PackageManager manager(fixture.plugins, "1.0.0", AcceptAll);
        const std::wstring oldSource = MakePackage(fixture.sourceParent, "0.1.0", "old payload");
        const std::wstring newSource = MakePackage(fixture.sourceParent, "0.2.0", "new payload");
        PackageInstallResult installed;
        PackageError error;
        CHECK(manager.Install(oldSource, installed, error));
        const std::wstring staging = JoinPath(fixture.plugins, L".staging");
        const std::wstring oldMoved = JoinPath(staging, L"old-moved");
        CHECK(CopyPackageTree(fixture.Installed(), oldMoved));
        RemoveFixture(fixture.Installed());
        CHECK(CopyPackageTree(newSource, fixture.Installed()));
        std::string oldDigest, newDigest;
        CHECK(seedrecover::plugin::ComputePluginPackageContentSha256(
            oldMoved, oldDigest, error));
        CHECK(seedrecover::plugin::ComputePluginPackageContentSha256(
            fixture.Installed(), newDigest, error));
        CHECK(WriteUpgradeMarker(fixture, "old-moved", "new-staged", oldDigest, newDigest));
        CHECK(manager.RecoverPendingUpgrades(error));
        CHECK(ReadBytes(JoinPath(fixture.Installed(), L"manifest.json")).find(
                  "\"version\": \"0.2.0\"") != std::string::npos);
        CHECK(GetFileAttributesW(oldMoved.c_str()) == INVALID_FILE_ATTRIBUTES);
    }
}

TEST(package_manager_ambiguous_upgrade_preserves_all_trees)
{
    Fixture fixture;
    PackageManager manager(fixture.plugins, "1.0.0", AcceptAll);
    const std::wstring source = MakePackage(fixture.sourceParent, "0.1.0", "old payload");
    PackageInstallResult installed;
    PackageError error;
    CHECK(manager.Install(source, installed, error));
    const std::wstring staging = JoinPath(fixture.plugins, L".staging");
    CHECK(CopyPackageTree(source, JoinPath(staging, L"new-staged")));
    std::string digest;
    CHECK(seedrecover::plugin::ComputePluginPackageContentSha256(source, digest, error));
    CHECK(WriteUpgradeMarker(fixture, "missing-old", "new-staged",
                             std::string(64, '1'), std::string(64, '2')));
    CHECK(!manager.RecoverPendingUpgrades(error));
    CHECK_EQ(error.code, std::string("upgrade-recovery-ambiguous"));
    CHECK(GetFileAttributesW(JoinPath(staging, L"new-staged").c_str()) !=
          INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesW(JoinPath(staging,
        L"upgrade-org.seedre.point-restore.json").c_str()) != INVALID_FILE_ATTRIBUTES);
}

TEST(package_manager_disable_enable_and_active_lease_guard)
{
    Fixture fixture;
    PackageManager manager(fixture.plugins, "1.0.0", AcceptAll);
    const std::wstring source = MakePackage(fixture.sourceParent, "0.1.0", "offline payload");
    PackageInstallResult installed;
    PackageError error;
    CHECK(manager.Install(source, installed, error));

    PluginRecord record;
    CHECK(manager.VerifyInstalled(kPluginId, record, error));
    BootBroker broker;
    BootBrokerError brokerError;
    CHECK(broker.RegisterManifest(record.manifest, brokerError));
    BootLease lease;
    CHECK(broker.PrepareLease(record.manifest.id, "disable-busy", "disk-guid:x",
                              record.manifest.payloads[0].id,
                              record.manifest.payloads[0].sha256, lease, brokerError));
    PackageEnableResult state;
    CHECK(!manager.SetEnabled(kPluginId, false, &broker, state, error));
    CHECK_EQ(error.code, std::string("plugin-busy"));
    CHECK(broker.CancelLease(lease.leaseId, lease, brokerError));

    CHECK(manager.SetEnabled(kPluginId, false, &broker, state, error));
    CHECK_EQ(state.status, std::string("disabled"));
    CHECK(!state.enabled);
    std::vector<PluginRecord> listed;
    std::string listError;
    CHECK(manager.ListInstalled(listed, listError));
    CHECK_EQ(listed.size(), size_t(1));
    CHECK(listed[0].disabled);
    CHECK(!listed[0].launchable);
    CHECK(!manager.VerifyInstalled(kPluginId, record, error));
    CHECK_EQ(error.code, std::string("plugin-disabled"));
    CHECK(record.signatureVerified);
    CHECK(!record.launchable);
    CHECK_EQ(record.launchState, std::string("disabled"));

    CHECK(manager.SetEnabled(kPluginId, true, &broker, state, error));
    CHECK_EQ(state.status, std::string("enabled"));
    CHECK(state.enabled);
    CHECK(manager.VerifyInstalled(kPluginId, record, error));
    CHECK(manager.SetEnabled(kPluginId, true, &broker, state, error));
    CHECK_EQ(state.status, std::string("already-enabled"));
}
