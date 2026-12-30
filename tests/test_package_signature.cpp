#include "tiny_test.h"

#include "common/pathutil.h"
#include "plugin/package_manager.h"
#include "plugin/package_signature.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

using seedrecover::JoinPath;
using seedrecover::MakeDirTree;
using seedrecover::plugin::MakePluginPackageSignatureVerifier;
using seedrecover::plugin::PackageEnableResult;
using seedrecover::plugin::PackageError;
using seedrecover::plugin::PackageInstallResult;
using seedrecover::plugin::PackageManager;
using seedrecover::plugin::PluginRecord;

namespace {

const char kTrustedCertSha256[] =
    "c68c756a049decfe4ff1b9701b9c216a14fd876fe67a71df79f01530e1e49b4b";

// Offline test fixture only: detached CMS created by OpenSSL over the exact
// manifest.json bytes in tests/fixtures/plugin_packages/point-restore. The
// private key is not stored in the repository. The matching self-signed
// certificate is embedded in the CMS blob and trusted only by the explicit
// SHA-256 pin above.
const char kDetachedCmsBase64[] =
    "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";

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
        SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        RemoveDirectoryW(path.c_str());
    } else {
        SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(path.c_str());
    }
}

bool WriteAll(const std::wstring& path, const std::string& bytes, bool append);

bool CopyFixture(const std::wstring& source, const std::wstring& target) {
    const std::wstring base = JoinPath(target, L"org.seedre.point-restore");
    if (!MakeDirTree(JoinPath(base, L"bin")) ||
        !MakeDirTree(JoinPath(base, L"offline"))) return false;
    return CopyFileW(JoinPath(source, L"manifest.json").c_str(),
                     JoinPath(base, L"manifest.json").c_str(), TRUE) &&
           // Exact three-byte placeholder covered by the fixture manifest.
           WriteAll(JoinPath(base, L"bin\\host.exe"), "MZ\n", false) &&
           CopyFileW(JoinPath(source, L"offline\\point-restore.cpio.gz").c_str(),
                     JoinPath(base, L"offline\\point-restore.cpio.gz").c_str(), TRUE);
}

std::string DecodeBase64(const char* text) {
    static const int kInvalid = -1;
    auto value = [](unsigned char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        if (c == '=') return -2;
        return kInvalid;
    };
    std::string out;
    int accumulator = 0;
    int bits = 0;
    for (const unsigned char c : std::string(text)) {
        const int digit = value(c);
        if (digit == kInvalid) continue;
        if (digit == -2) break;
        accumulator = (accumulator << 6) | digit;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((accumulator >> bits) & 0xff));
        }
    }
    return out;
}

bool WriteAll(const std::wstring& path, const std::string& bytes, bool append = false) {
    HANDLE file = CreateFileW(path.c_str(), append ? FILE_APPEND_DATA : GENERIC_WRITE,
                              FILE_SHARE_READ, nullptr,
                              append ? OPEN_EXISTING : CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()),
                              &written, nullptr) != 0 &&
                    static_cast<size_t>(written) == bytes.size();
    CloseHandle(file);
    return ok;
}

struct SignatureFixture {
    std::wstring base;
    std::wstring source;
    std::wstring plugins;

    SignatureFixture() {
        static std::atomic<unsigned long> sequence{0};
        wchar_t cwd[32768] = {};
        GetCurrentDirectoryW(32768, cwd);
        const std::wstring scratch =
            JoinPath(JoinPath(cwd, L"temp"), L"scratch");
        MakeDirTree(scratch);
        base = JoinPath(scratch, L"package-signature-" +
                              std::to_wstring(GetCurrentProcessId()) + L"-" +
                              std::to_wstring(++sequence));
        source = JoinPath(base, L"source");
        plugins = JoinPath(base, L"plugins");
        MakeDirTree(source);
        MakeDirTree(plugins);
    }
    ~SignatureFixture() { RemoveFixture(base); }

    bool Prepare() {
        return CopyFixture(L"tests\\fixtures\\plugin_packages\\point-restore", source) &&
               WriteAll(JoinPath(source, L"org.seedre.point-restore\\manifest.sig"),
                        DecodeBase64(kDetachedCmsBase64));
    }
};

}  // namespace

TEST(package_signature_accepts_pinned_valid_cms)
{
    SignatureFixture fixture;
    CHECK(fixture.Prepare());
    PackageManager manager(fixture.plugins, "1.0.0",
                           MakePluginPackageSignatureVerifier({kTrustedCertSha256}));
    PackageInstallResult result;
    PackageError error;
    CHECK(manager.Install(JoinPath(fixture.source, L"org.seedre.point-restore"),
                          result, error));
    CHECK_EQ(result.status, std::string("installed"));

    std::string digest;
    CHECK(seedrecover::plugin::ComputePluginPackageContentSha256(
        result.packageDir, digest, error));
    CHECK_EQ(digest, std::string("e4a41773816e06eac6ae29c4141818d1cf626f2acd8ab78d1e1a970c2d54de61"));

    PluginRecord verified;
    CHECK(manager.VerifyInstalled(result.pluginId, verified, error));
    CHECK(verified.signatureVerified);
    CHECK(verified.launchable);
    CHECK_EQ(verified.launchState, std::string("verified"));
}

TEST(package_signature_rechecks_installed_files_before_launch)
{
    SignatureFixture fixture;
    CHECK(fixture.Prepare());
    PackageManager manager(fixture.plugins, "1.0.0",
                           MakePluginPackageSignatureVerifier({kTrustedCertSha256}));
    PackageInstallResult installed;
    PackageError error;
    CHECK(manager.Install(JoinPath(fixture.source, L"org.seedre.point-restore"),
                          installed, error));
    CHECK(WriteAll(JoinPath(installed.packageDir, L"bin\\injected.dll"),
                   "changed after install", false));

    PluginRecord verified;
    CHECK(!manager.VerifyInstalled(installed.pluginId, verified, error));
    CHECK_EQ(error.code, std::string("signature-not-verified"));
    CHECK(!verified.signatureVerified);
    CHECK(!verified.launchable);
}

TEST(package_signature_verifies_files_before_reporting_a_disabled_package)
{
    SignatureFixture fixture;
    CHECK(fixture.Prepare());
    PackageManager manager(fixture.plugins, "1.0.0",
                           MakePluginPackageSignatureVerifier({kTrustedCertSha256}));
    PackageInstallResult installed;
    PackageError error;
    CHECK(manager.Install(JoinPath(fixture.source, L"org.seedre.point-restore"),
                          installed, error));
    PackageEnableResult disabled;
    CHECK(manager.SetEnabled(installed.pluginId, false, nullptr, disabled, error));

    PluginRecord verified;
    CHECK(!manager.VerifyInstalled(installed.pluginId, verified, error));
    CHECK_EQ(error.code, std::string("plugin-disabled"));
    CHECK(verified.signatureVerified);
    CHECK(!verified.launchable);
    CHECK_EQ(verified.launchState, std::string("disabled"));

    CHECK(WriteAll(JoinPath(installed.packageDir, L"bin\\host.exe"),
                   "tampered while disabled", true));
    CHECK(!manager.VerifyInstalled(installed.pluginId, verified, error));
    CHECK_EQ(error.code, std::string("package-invalid"));
    CHECK(!verified.signatureVerified);
    CHECK(!verified.launchable);
}

TEST(package_signature_verify_installed_requires_directory_identity_match)
{
    SignatureFixture fixture;
    CHECK(fixture.Prepare());
    PackageManager manager(fixture.plugins, "1.0.0",
                           MakePluginPackageSignatureVerifier({kTrustedCertSha256}));
    PackageInstallResult installed;
    PackageError error;
    CHECK(manager.Install(JoinPath(fixture.source, L"org.seedre.point-restore"),
                          installed, error));
    const std::wstring wrongDir = JoinPath(fixture.plugins, L"org.seedre.other");
    CHECK(MoveFileExW(installed.packageDir.c_str(), wrongDir.c_str(), 0) != 0);

    PluginRecord record;
    CHECK(!manager.VerifyInstalled("org.seedre.other", record, error));
    CHECK_EQ(error.code, std::string("package-invalid"));
    CHECK(error.message.find("manifest id") != std::string::npos);
    CHECK(!record.launchable);
}

TEST(package_signature_rejects_changed_manifest)
{
    SignatureFixture fixture;
    CHECK(fixture.Prepare());
    CHECK(WriteAll(JoinPath(fixture.source, L"org.seedre.point-restore\\manifest.json"),
                   "\n", true));
    PackageManager manager(fixture.plugins, "1.0.0",
                           MakePluginPackageSignatureVerifier({kTrustedCertSha256}));
    PackageInstallResult result;
    PackageError error;
    CHECK(!manager.Install(JoinPath(fixture.source, L"org.seedre.point-restore"),
                           result, error));
    CHECK_EQ(error.code, std::string("signature-not-verified"));
    CHECK(GetFileAttributesW(JoinPath(fixture.plugins, L"org.seedre.point-restore").c_str()) ==
          INVALID_FILE_ATTRIBUTES);
}

TEST(package_signature_rejects_extra_file_after_signing)
{
    SignatureFixture fixture;
    CHECK(fixture.Prepare());
    CHECK(WriteAll(JoinPath(fixture.source,
                            L"org.seedre.point-restore\\bin\\injected.dll"),
                   "not signed", false));
    PackageManager manager(fixture.plugins, "1.0.0",
                           MakePluginPackageSignatureVerifier({kTrustedCertSha256}));
    PackageInstallResult result;
    PackageError error;
    CHECK(!manager.Install(JoinPath(fixture.source, L"org.seedre.point-restore"),
                           result, error));
    CHECK_EQ(error.code, std::string("signature-not-verified"));
    CHECK(GetFileAttributesW(JoinPath(fixture.plugins, L"org.seedre.point-restore").c_str()) ==
          INVALID_FILE_ATTRIBUTES);
}

TEST(package_signature_rejects_untrusted_and_empty_policy)
{
    SignatureFixture fixture;
    CHECK(fixture.Prepare());
    PackageInstallResult result;
    PackageError error;

    PackageManager untrusted(fixture.plugins, "1.0.0",
                             MakePluginPackageSignatureVerifier({std::string(64, '0')}));
    CHECK(!untrusted.Install(JoinPath(fixture.source, L"org.seedre.point-restore"),
                             result, error));
    CHECK_EQ(error.code, std::string("signature-untrusted"));

    PackageManager empty(fixture.plugins, "1.0.0",
                         MakePluginPackageSignatureVerifier({}));
    CHECK(!empty.Install(JoinPath(fixture.source, L"org.seedre.point-restore"),
                         result, error));
    CHECK_EQ(error.code, std::string("signature-policy-missing"));
}
