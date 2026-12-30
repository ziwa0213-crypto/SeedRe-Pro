#include "tiny_test.h"
#include "app/plugin_ops.h"
#include "common/pathutil.h"
#include "plugin/boot_broker.h"
#include "plugin/package_signature.h"
#include "plugin/plugin_host.h"

#include <windows.h>
#include <atomic>
#include <string>
#include <vector>

using seedrecover::JoinPath;
using seedrecover::LoadPluginTrustPins;
using seedrecover::MakeDirTree;
using seedrecover::EnsureNoActivePluginBootLeaseAt;
using seedrecover::plugin::BootBroker;
using seedrecover::plugin::BootBrokerError;
using seedrecover::plugin::BootLease;
using seedrecover::plugin::Manifest;

namespace {
struct TrustFixture {
    std::wstring dir;
    TrustFixture() {
        static std::atomic<unsigned long> sequence{0};
        wchar_t cwd[32768] = {};
        GetCurrentDirectoryW(32768, cwd);
        dir = JoinPath(JoinPath(JoinPath(cwd, L"temp"), L"scratch"),
                       L"plugin-trust-" + std::to_wstring(GetCurrentProcessId()) +
                       L"-" + std::to_wstring(++sequence));
        MakeDirTree(dir);
    }
    ~TrustFixture() {
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW(JoinPath(dir, L"*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (wcscmp(fd.cFileName, L".") && wcscmp(fd.cFileName, L".."))
                    DeleteFileW(JoinPath(dir, fd.cFileName).c_str());
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        RemoveDirectoryW(dir.c_str());
    }
};
bool Write(const std::wstring& path, const std::string& s) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD n = 0;
    bool ok = WriteFile(h, s.data(), (DWORD)s.size(), &n, nullptr) && n == s.size();
    CloseHandle(h);
    return ok;
}
}

TEST(plugin_trust_pins_parse_comments_case_and_duplicates) {
    TrustFixture f;
    const std::string a(64, 'A');
    const std::string b(64, '0');
    const std::wstring p = JoinPath(f.dir, L"pins.txt");
    CHECK(Write(p, "# test pins\r\n  " + a + "  \r\n\r\n" + b + "\n" +
                      std::string(64, 'a') + "\n"));
    std::vector<std::string> pins;
    bool exists = false;
    std::string error;
    CHECK(LoadPluginTrustPins(p, pins, exists, error));
    CHECK(exists);
    CHECK_EQ(pins.size(), size_t(2));
    CHECK_EQ(pins[0], std::string(64, 'a'));
    CHECK_EQ(pins[1], b);
}

TEST(plugin_trust_pins_reject_missing_malformed_and_non_plain) {
    TrustFixture f;
    std::vector<std::string> pins;
    bool exists = false;
    std::string error;
    CHECK(LoadPluginTrustPins(JoinPath(f.dir, L"missing.txt"), pins, exists, error));
    CHECK(!exists);
    CHECK(pins.empty());
    const std::wstring bad = JoinPath(f.dir, L"bad.txt");
    CHECK(Write(bad, std::string(63, 'a') + "\n"));
    CHECK(!LoadPluginTrustPins(bad, pins, exists, error));
    CHECK(exists);
    CHECK(error.find("line 1") != std::string::npos);
    CHECK(!LoadPluginTrustPins(f.dir, pins, exists, error));
}

TEST(plugin_boot_lease_gate_blocks_core_arming_until_terminal) {
    TrustFixture f;
    const std::wstring state = JoinPath(f.dir, L"boot-broker.json");
    std::string detail;
    CHECK(EnsureNoActivePluginBootLeaseAt(state, detail)); // missing journal is normal

    Manifest manifest;
    manifest.id = "org.seedre.point-restore";
    manifest.version = "1.0.0";
    manifest.roles = {"feature", "boot-provider"};
    manifest.capabilities = {"boot.request"};
    manifest.hasBoot = true;
    manifest.bootJobSchema = "point-job-1";
    manifest.payloads.push_back({"offline", "offline/initrd.gz", std::string(64, 'a')});
    std::string leaseId;
    {
        BootBroker broker({}, state);
        BootBrokerError be;
        BootLease lease;
        CHECK(broker.RegisterManifest(manifest, be));
        CHECK(broker.PrepareLease(manifest.id, "job-1", "target", "offline",
                                  std::string(64, 'a'), lease, be));
        leaseId = lease.leaseId;
    }
    CHECK(!EnsureNoActivePluginBootLeaseAt(state, detail));
    CHECK(detail.find(leaseId) != std::string::npos);
    CHECK(detail.find("ready") != std::string::npos);
    {
        BootBroker broker({}, state);
        BootBrokerError be;
        BootLease cancelled;
        CHECK(broker.CancelLease(leaseId, cancelled, be));
    }
    CHECK(EnsureNoActivePluginBootLeaseAt(state, detail));
    CHECK(Write(state, "{"));
    CHECK(!EnsureNoActivePluginBootLeaseAt(state, detail));
    CHECK(detail.find("fail-closed") != std::string::npos);
}
