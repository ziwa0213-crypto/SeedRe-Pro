#include "tiny_test.h"
#include "common/pathutil.h"
#include "common/process.h"
#include "plugin/plugin_host.h"
#include "plugin/plugin_process.h"

#include <windows.h>
#include <winioctl.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

using seedrecover::json_mini::Json;
using seedrecover::plugin::PluginProcess;
using seedrecover::plugin::PluginProcessOptions;

namespace {

std::wstring ModuleDir() {
    wchar_t module[MAX_PATH] = {};
    DWORD n = GetModuleFileNameW(nullptr, module, MAX_PATH);
    if (!n || n >= MAX_PATH) return {};
    std::wstring path(module, n);
    return path.substr(0, path.find_last_of(L"\\/") + 1);
}

bool WriteZeroStore(const std::wstring& path) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    char zeros[4096] = {};
    DWORD wrote = 0;
    const bool ok = WriteFile(file, zeros, sizeof zeros, &wrote, nullptr) && wrote == sizeof zeros;
    CloseHandle(file);
    return ok;
}

bool WriteSized(const std::wstring& path, size_t bytes, uint8_t fill = 0) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    std::string data(1u << 16, static_cast<char>(fill));
    size_t at = 0;
    while (at < bytes) {
        const DWORD want = static_cast<DWORD>(std::min<size_t>(bytes - at, data.size()));
        DWORD wrote = 0;
        if (!WriteFile(file, data.data(), want, &wrote, nullptr) || wrote != want) {
            CloseHandle(file);
            return false;
        }
        at += wrote;
    }
    const bool ok = FlushFileBuffers(file) != 0;
    CloseHandle(file);
    return ok;
}

bool WritePadded(const std::wstring& path, const std::string& body, size_t bytes) {
    if (body.size() > bytes) return false;
    std::string padded = body;
    padded.append(bytes - body.size(), '\n');
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD wrote = 0;
    const bool ok = WriteFile(file, padded.data(), static_cast<DWORD>(padded.size()),
                              &wrote, nullptr) && wrote == padded.size() &&
                    FlushFileBuffers(file);
    CloseHandle(file);
    return ok;
}

bool WriteAt(const std::wstring& path, uint64_t offset, uint8_t fill,
             DWORD bytes) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER at{};
    at.QuadPart = static_cast<LONGLONG>(offset);
    std::string data(bytes, static_cast<char>(fill));
    DWORD wrote = 0;
    const bool ok = SetFilePointerEx(file, at, nullptr, FILE_BEGIN) &&
                    WriteFile(file, data.data(), bytes, &wrote, nullptr) &&
                    wrote == bytes && FlushFileBuffers(file);
    CloseHandle(file);
    return ok;
}

struct TestPointStoreSizes {
    size_t meta_bytes = 65536;
    std::array<size_t, 4> shard_bytes{{32768, 32768, 32768, 32768}};
};

bool InitTestPointStore(const std::wstring& root,
                        const TestPointStoreSizes& sizes) {
    if (!seedrecover::MakeDirTree(root)) return false;
    const std::wstring manager = root + L"\\Manager";
    if (!seedrecover::MakeDirTree(manager)) return false;
    if (!seedrecover::MakeDirTree(manager + L"\\Jobs")) return false;
    if (!WriteSized(root + L"\\point.bin", sizes.meta_bytes, 0)) return false;
    for (size_t i = 0; i < sizes.shard_bytes.size(); ++i) {
        if (!WriteSized(root + L"\\SystemPoints-" + std::to_wstring(i) +
                            L".blob", sizes.shard_bytes[i], 0))
            return false;
    }
    return true;
}

bool WriteCatalogFixture(const std::wstring& path, unsigned count = 1) {
    std::string data(140000, '\0');
    auto put32 = [&](size_t at, uint32_t value) {
        for (unsigned i = 0; i < 4; ++i)
            data[at + i] = static_cast<char>(value >> (i * 8));
    };
    auto put64 = [&](size_t at, uint64_t value) {
        for (unsigned i = 0; i < 8; ++i)
            data[at + i] = static_cast<char>(value >> (i * 8));
    };
    size_t at = 0;
    for (unsigned point = 0; point < count; ++point) {
        const size_t start = at;
        std::memcpy(data.data() + start, "SRBMETA1", 8);
        at += 80;
        std::memcpy(data.data() + at, "SRBMEND2", 8);
        put32(at + 8, 2);
        put64(at + 16, start);
        put64(at + 24, 1);
        put64(at + 32, 4096 + point * 4096);
        for (unsigned i = 0; i < 32; ++i)
            data[at + 40 + i] = static_cast<char>((point + 1) * 32 + i + 1);
        at += 128;
    }
    return WriteSized(path, 0) && [&]() {
        HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        DWORD wrote = 0;
        const bool ok = WriteFile(file, data.data(), static_cast<DWORD>(data.size()),
                                  &wrote, nullptr) && wrote == data.size() &&
                        FlushFileBuffers(file);
        CloseHandle(file);
        return ok;
    }();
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

void RemoveTree(const std::wstring& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) return;
    if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
        WIN32_FIND_DATAW data{};
        HANDLE find = FindFirstFileW((path + L"\\*").c_str(), &data);
        if (find != INVALID_HANDLE_VALUE) {
            do {
                if (wcscmp(data.cFileName, L".") != 0 &&
                    wcscmp(data.cFileName, L"..") != 0)
                    RemoveTree(path + L"\\" + data.cFileName);
            } while (FindNextFileW(find, &data));
            FindClose(find);
        }
        RemoveDirectoryW(path.c_str());
    } else {
        SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(path.c_str());
    }
}

}  // namespace

TEST(point_restore_cpp_sidecar_does_not_publish_incomplete_jobs)
{
    const std::wstring base = L"temp\\scratch\\point-restore-cpp-test-" +
                              std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(L"temp", nullptr);
    CreateDirectoryW(L"temp\\scratch", nullptr);
    CreateDirectoryW(base.c_str(), nullptr);
    const std::wstring store = base + L"\\point.bin";
    CHECK(WriteZeroStore(store));

    PluginProcessOptions options;
    options.executable = ModuleDir() + L"point_restore_sidecar.exe";
    options.arguments = L"--store \"" + store + L"\"";
    options.expectedPluginId = "org.seedre.point-restore";
    PluginProcess process;
    std::string error;
    CHECK(process.Start(options, error));
    Json params;
    params.type = Json::Object;
    Json result;
    std::string code, requestError;
    CHECK(process.Request("read_state", params, 2000, result, code, requestError));
    CHECK(result.get("summary") && result.get("summary")->string == "0:0:0");
    CHECK(result.get("writes_allowed") && !result.get("writes_allowed")->boolean);
    CHECK(!process.Request("prepare_job", params, 2000, result, code, requestError));
    CHECK_EQ(code, std::string("prepare-rejected"));
    params.object["action"].type = Json::String;
    params.object["action"].string = "restore";
    CHECK(process.Request("preflight", params, 2000, result, code, requestError));
    CHECK(result.get("status") && result.get("status")->string == "blocked");
    CHECK(process.Shutdown());
    DeleteFileW(store.c_str());
    RemoveDirectoryW(base.c_str());
}

TEST(point_restore_sidecar_rejects_a_directory_in_place_of_point_store)
{
    const std::wstring base = L"temp\\scratch\\point-restore-bad-store-" +
                              std::to_wstring(GetCurrentProcessId());
    RemoveTree(base);
    CreateDirectoryW(L"temp", nullptr);
    CreateDirectoryW(L"temp\\scratch", nullptr);
    CreateDirectoryW(base.c_str(), nullptr);
    CHECK(CreateDirectoryW((base + L"\\point.bin").c_str(), nullptr) != 0);
    PluginProcessOptions options;
    options.executable = ModuleDir() + L"point_restore_sidecar.exe";
    options.arguments = L"--store \"" + base + L"\"";
    options.expectedPluginId = "org.seedre.point-restore";
    PluginProcess process;
    std::string error;
    CHECK(process.Start(options, error));
    Json params;
    params.type = Json::Object;
    Json result;
    std::string code, requestError;
    CHECK(!process.Request("read_state", params, 3000, result, code, requestError));
    CHECK_EQ(code, std::string("backend-error"));
    CHECK(requestError.find("not a plain file") != std::string::npos);
    CHECK(process.Shutdown());
    RemoveTree(base);
}

TEST(point_restore_sidecar_prepares_and_cancels_boot_job_without_boot_write)
{
    const std::wstring base = L"temp\\scratch\\point-restore-job-test-" +
                              std::to_wstring(GetCurrentProcessId());
    RemoveTree(base);
    CreateDirectoryW(L"temp", nullptr);
    CreateDirectoryW(L"temp\\scratch", nullptr);
    CHECK(CreateDirectoryW(base.c_str(), nullptr) != 0);
    CHECK(CreateDirectoryW((base + L"\\Manager").c_str(), nullptr) != 0);
    const std::wstring store = base + L"\\point.bin";
    CHECK(WriteCatalogFixture(store));
    for (int i = 0; i < 4; ++i)
        CHECK(WriteSized(base + L"\\SystemPoints-" + std::to_wstring(i) + L".blob",
                         131072, static_cast<uint8_t>(i + 1)));

    PluginProcessOptions options;
    options.executable = ModuleDir() + L"point_restore_sidecar.exe";
    options.arguments = L"--store \"" + store + L"\"";
    options.expectedPluginId = "org.seedre.point-restore";
    PluginProcess process;
    std::string error;
    CHECK(process.Start(options, error));
    Json params;
    params.type = Json::Object;
    params.object["command"].type = Json::String;
    params.object["command"].string = "save";
    Json result;
    std::string code, requestError;
    CHECK(process.Request("preflight", params, 3000, result, code, requestError));
    CHECK(result.get("status") && result.get("status")->string == "ready");
    CHECK(result.get("requires_reboot") && result.get("requires_reboot")->boolean);

    HANDLE held = CreateFileW((base + L"\\Manager\\job.lock").c_str(),
                              GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    CHECK(held != INVALID_HANDLE_VALUE);
    CHECK(!process.Request("prepare_job", params, 3000, result, code, requestError));
    CHECK_EQ(code, std::string("prepare-rejected"));
    CHECK(requestError.find("writer") != std::string::npos);
    CloseHandle(held);

    CHECK(process.Request("prepare_job", params, 3000, result, code, requestError));
    CHECK(result.get("job_id") && result.get("job_id")->type == Json::String);
    const std::string jobId = result.get("job_id")->string;
    CHECK_EQ(jobId.size(), size_t(64));
    CHECK(result.get("state") && result.get("state")->string == "prepared");
    CHECK(result.get("payload_id") &&
          result.get("payload_id")->string == "point-restore-offline");
    CHECK(GetFileAttributesW((base + L"\\Manager\\pending.request.json").c_str()) ==
          INVALID_FILE_ATTRIBUTES);
    const std::wstring marker = base + L"\\Manager\\Jobs\\" +
                                std::wstring(jobId.begin(), jobId.end()) + L".json";
    CHECK(GetFileAttributesW(marker.c_str()) != INVALID_FILE_ATTRIBUTES);

    Json cancel;
    cancel.type = Json::Object;
    cancel.object["job_id"].type = Json::String;
    cancel.object["job_id"].string = jobId;
    CHECK(process.Request("cancel_job", cancel, 3000, result, code, requestError));
    CHECK(result.get("cancelled") && result.get("cancelled")->boolean);
    CHECK(GetFileAttributesW(marker.c_str()) == INVALID_FILE_ATTRIBUTES);
    CHECK(process.Shutdown());
    RemoveTree(base);
}

TEST(point_restore_sidecar_allows_the_first_save_on_an_empty_store)
{
    const std::wstring base = L"temp\\scratch\\point-restore-first-save-" +
                              std::to_wstring(GetCurrentProcessId());
    RemoveTree(base);
    CreateDirectoryW(L"temp", nullptr);
    CreateDirectoryW(L"temp\\scratch", nullptr);
    CHECK(CreateDirectoryW(base.c_str(), nullptr) != 0);
    CHECK(CreateDirectoryW((base + L"\\Manager").c_str(), nullptr) != 0);
    const std::wstring store = base + L"\\point.bin";
    CHECK(WriteSized(store, 140000, 0));
    for (int i = 0; i < 4; ++i)
        CHECK(WriteSized(base + L"\\SystemPoints-" + std::to_wstring(i) + L".blob",
                         131072, 0));

    PluginProcessOptions options;
    options.executable = ModuleDir() + L"point_restore_sidecar.exe";
    options.arguments = L"--store \"" + store + L"\"";
    options.expectedPluginId = "org.seedre.point-restore";
    PluginProcess process;
    std::string error, code, requestError;
    CHECK(process.Start(options, error));
    Json empty, listed, save, result;
    empty.type = Json::Object;
    CHECK(process.Request("list_points", empty, 3000, listed, code, requestError));
    CHECK(listed.get("summary") && listed.get("summary")->string == "0:0:0");

    save.type = Json::Object;
    save.object["command"].type = Json::String;
    save.object["command"].string = "save";
    CHECK(process.Request("preflight", save, 3000, result, code, requestError));
    CHECK(result.get("status") && result.get("status")->string == "ready");
    CHECK(process.Request("prepare_job", save, 3000, result, code, requestError));
    CHECK(result.get("job_id") && result.get("job_id")->type == Json::String);
    const std::string jobId = result.get("job_id")->string;
    Json cancel;
    cancel.type = Json::Object;
    cancel.object["job_id"].type = Json::String;
    cancel.object["job_id"].string = jobId;
    CHECK(process.Request("cancel_job", cancel, 3000, result, code, requestError));
    CHECK(result.get("cancelled") && result.get("cancelled")->boolean);
    CHECK(process.Shutdown());
    RemoveTree(base);
}

TEST(point_restore_damaged_empty_catalog_can_be_quarantined_and_recreated)
{
    const std::wstring base = L"temp\\scratch\\point-restore-tombstone-" +
                              std::to_wstring(GetCurrentProcessId());
    RemoveTree(base);
    const std::wstring legacy = base + L"\\old\\Store";
    const std::wstring active = base + L"\\new\\Data\\InstantRestore\\Points";
    TestPointStoreSizes sizes;
    std::string error;
    CHECK(InitTestPointStore(legacy, sizes));
    const std::wstring catalog = legacy + L"\\point.bin";
    // Reproduce the VM symptom: both tombstone page headers contain stale
    // non-zero bytes instead of an explicit all-zero catalogue.
    CHECK(WriteAt(catalog, sizes.meta_bytes - 65536, 0xA5, 64));
    CHECK(WriteAt(catalog, sizes.meta_bytes - 61440, 0x5A, 64));

    PluginProcessOptions options;
    options.executable = ModuleDir() + L"point_restore_sidecar.exe";
    options.arguments = L"--store \"" + catalog + L"\"";
    options.expectedPluginId = "org.seedre.point-restore";
    PluginProcess process;
    std::string code, requestError;
    CHECK(process.Start(options, error));
    Json empty, listed;
    empty.type = Json::Object;
    CHECK(!process.Request("list_points", empty, 3000, listed, code,
                           requestError));
    CHECK_EQ(code, std::string("backend-error"));
    CHECK(requestError.find("both tombstone pages are damaged") !=
          std::string::npos);
    CHECK(process.Shutdown());

    const std::wstring newParent = base + L"\\new\\Data\\InstantRestore";
    CHECK(seedrecover::MakeDirTree(newParent));
    const std::wstring moved = newParent + L"\\LegacyDamaged-1";
    CHECK(MoveFileExW(legacy.c_str(), moved.c_str(), 0) != 0);
    CHECK(moved.find(L"LegacyDamaged-1") != std::wstring::npos);
    CHECK(InitTestPointStore(active, sizes));
    options.arguments = L"--store \"" + active + L"\\point.bin\"";
    PluginProcess recreated;
    CHECK(recreated.Start(options, error));
    CHECK(recreated.Request("list_points", empty, 3000, listed, code,
                            requestError));
    CHECK(listed.get("summary") && listed.get("summary")->string == "0:0:0");
    CHECK(recreated.Shutdown());
    RemoveTree(base);
}

TEST(point_restore_installed_layout_defaults_to_the_single_product_root)
{
    const std::wstring base = L"temp\\scratch\\point-restore-default-root-" +
                              std::to_wstring(GetCurrentProcessId());
    RemoveTree(base);
    const std::wstring product = base + L"\\SeedRecover";
    const std::wstring bin = product +
        L"\\Plugins\\org.seedre.point-restore\\bin";
    CHECK(seedrecover::MakeDirTree(bin));
    const std::wstring host = bin + L"\\point-restore-host.exe";
    CHECK(CopyFileW((ModuleDir() + L"point_restore_sidecar.exe").c_str(),
                    host.c_str(), FALSE) != 0);
    TestPointStoreSizes sizes;
    std::string error;
    CHECK(InitTestPointStore(product + L"\\Data\\InstantRestore\\Points", sizes));
    std::string output;
    const int rc = seedrecover::RunProcess(host, L"list --json", output);
    CHECK_EQ(rc, 0);
    CHECK(output.find("\"summary\":\"0:0:0\"") != std::string::npos);
    RemoveTree(base);
}

TEST(point_restore_sidecar_prepares_delete_job_but_rejects_current_point)
{
    const std::wstring base = L"temp\\scratch\\point-restore-delete-test-" +
                              std::to_wstring(GetCurrentProcessId());
    RemoveTree(base);
    CreateDirectoryW(L"temp", nullptr);
    CreateDirectoryW(L"temp\\scratch", nullptr);
    CHECK(CreateDirectoryW(base.c_str(), nullptr) != 0);
    CHECK(CreateDirectoryW((base + L"\\Manager").c_str(), nullptr) != 0);
    const std::wstring store = base + L"\\point.bin";
    CHECK(WriteCatalogFixture(store, 3));
    for (int i = 0; i < 4; ++i)
        CHECK(WriteSized(base + L"\\SystemPoints-" + std::to_wstring(i) + L".blob",
                         131072, static_cast<uint8_t>(i + 1)));

    PluginProcessOptions options;
    options.executable = ModuleDir() + L"point_restore_sidecar.exe";
    options.arguments = L"--store \"" + store + L"\"";
    options.expectedPluginId = "org.seedre.point-restore";
    PluginProcess process;
    std::string error, code, requestError;
    CHECK(process.Start(options, error));
    Json empty, described, listed;
    empty.type = Json::Object;
    CHECK(process.Request("describe", empty, 3000, described, code, requestError));
    const Json* commands = described.get("commands");
    CHECK(commands && commands->type == Json::Array);
    const auto command = std::find_if(commands->array.begin(), commands->array.end(),
        [](const Json& item) {
            const Json* id = item.get("id");
            return id && id->type == Json::String && id->string == "delete";
        });
    CHECK(command != commands->array.end());
    CHECK(command->get("mode") && command->get("mode")->string == "write");
    CHECK(command->get("requires_reboot") && command->get("requires_reboot")->boolean);

    CHECK(process.Request("list_points", empty, 3000, listed, code, requestError));
    const Json* points = listed.get("points");
    CHECK(points && points->type == Json::Array && points->array.size() == 3);
    const std::string victim = points->array.front().get("manifest")->string;
    const std::string current = points->array.back().get("manifest")->string;

    Json blocked, result;
    blocked.type = Json::Object;
    blocked.object["action"].type = Json::String;
    blocked.object["action"].string = "delete";
    blocked.object["manifest"].type = Json::String;
    blocked.object["manifest"].string = current;
    CHECK(process.Request("preflight", blocked, 3000, result, code, requestError));
    CHECK(result.get("status") && result.get("status")->string == "blocked");
    CHECK(result.get("reason") &&
          result.get("reason")->string == "latest-or-current-point");

    Json prepare, prepared;
    prepare.type = Json::Object;
    prepare.object["command"].type = Json::String;
    prepare.object["command"].string = "delete";
    prepare.object["manifest"].type = Json::String;
    prepare.object["manifest"].string = victim;
    CHECK(process.Request("prepare_job", prepare, 3000, prepared, code, requestError));
    CHECK(prepared.get("job_id") && prepared.get("job_id")->type == Json::String);
    CHECK(prepared.get("operation") && prepared.get("operation")->string == "delete");
    CHECK(prepared.get("payload_id") &&
          prepared.get("payload_id")->string == "point-restore-offline");
    const std::string jobId = prepared.get("job_id")->string;
    Json cancel;
    cancel.type = Json::Object;
    cancel.object["job_id"].type = Json::String;
    cancel.object["job_id"].string = jobId;
    CHECK(process.Request("cancel_job", cancel, 3000, result, code, requestError));
    CHECK(result.get("cancelled") && result.get("cancelled")->boolean);
    CHECK(process.Shutdown());
    RemoveTree(base);
}

TEST(point_restore_sidecar_rejects_reparse_job_directory)
{
    const std::wstring base = L"temp\\scratch\\point-restore-reparse-test-" +
                              std::to_wstring(GetCurrentProcessId());
    RemoveTree(base);
    CreateDirectoryW(L"temp", nullptr);
    CreateDirectoryW(L"temp\\scratch", nullptr);
    CHECK(CreateDirectoryW(base.c_str(), nullptr) != 0);
    CHECK(CreateDirectoryW((base + L"\\Manager").c_str(), nullptr) != 0);
    CHECK(CreateDirectoryW((base + L"\\outside").c_str(), nullptr) != 0);
    CHECK(MakeJunction(base + L"\\Manager\\Jobs", base + L"\\outside"));
    CHECK(WriteCatalogFixture(base + L"\\point.bin"));
    for (int i = 0; i < 4; ++i)
        CHECK(WriteSized(base + L"\\SystemPoints-" + std::to_wstring(i) + L".blob",
                         131072, static_cast<uint8_t>(i + 1)));

    PluginProcessOptions options;
    options.executable = ModuleDir() + L"point_restore_sidecar.exe";
    options.arguments = L"--store \"" + base + L"\\point.bin\"";
    options.expectedPluginId = "org.seedre.point-restore";
    PluginProcess process;
    std::string error;
    CHECK(process.Start(options, error));
    Json params, result;
    params.type = Json::Object;
    params.object["command"].type = Json::String;
    params.object["command"].string = "save";
    std::string code, requestError;
    CHECK(!process.Request("prepare_job", params, 3000, result, code, requestError));
    CHECK_EQ(code, std::string("prepare-rejected"));
    CHECK(requestError.find("not a plain directory") != std::string::npos);
    CHECK(GetFileAttributesW((base + L"\\outside\\marker.json").c_str()) ==
          INVALID_FILE_ATTRIBUTES);
    CHECK(process.Shutdown());
    RemoveTree(base);
}

TEST(point_restore_sidecar_reconciles_only_matching_completed_request)
{
    const std::wstring base = L"temp\\scratch\\point-restore-reconcile-test-" +
                              std::to_wstring(GetCurrentProcessId());
    RemoveTree(base);
    CreateDirectoryW(L"temp", nullptr);
    CreateDirectoryW(L"temp\\scratch", nullptr);
    CHECK(CreateDirectoryW(base.c_str(), nullptr) != 0);
    CHECK(CreateDirectoryW((base + L"\\Manager").c_str(), nullptr) != 0);
    const std::wstring store = base + L"\\point.bin";
    CHECK(WriteCatalogFixture(store));
    for (int i = 0; i < 4; ++i)
        CHECK(WriteSized(base + L"\\SystemPoints-" + std::to_wstring(i) + L".blob",
                         131072, static_cast<uint8_t>(i + 1)));

    PluginProcessOptions options;
    options.executable = ModuleDir() + L"point_restore_sidecar.exe";
    options.arguments = L"--store \"" + store + L"\"";
    options.expectedPluginId = "org.seedre.point-restore";
    PluginProcess process;
    std::string error;
    CHECK(process.Start(options, error));
    Json params, result;
    params.type = Json::Object;
    std::string code, requestError;
    CHECK(process.Request("list_points", params, 3000, result, code, requestError));
    CHECK(result.get("points") && result.get("points")->type == Json::Array &&
          result.get("points")->array.size() == 1);
    const std::string manifest = result.get("points")->array[0].get("manifest")->string;

    params.object["command"].type = Json::String;
    params.object["command"].string = "save";
    CHECK(process.Request("prepare_job", params, 3000, result, code, requestError));
    const std::string jobId = result.get("job_id")->string;
    const std::string request =
        "{\n  \"schema\": \"seedre-point-request-1\",\n"
        "  \"operation\": \"save\",\n  \"task_id\": \"" + jobId + "\",\n"
        "  \"current_manifest\": \"" + manifest + "\",\n"
        "  \"target_manifest\": \"\",\n  \"label\": \"\",\n"
        "  \"plan_file\": \"next.plan\",\n  \"plan_sha256\": \"" +
        std::string(64, 'a') + "\"\n}\n";
    const std::string done =
        "{\n  \"schema\": \"seedre-point-request-done-2\",\n"
        "  \"operation\": \"save\",\n  \"current_manifest\": \"" + manifest + "\",\n"
        "  \"target_manifest\": \"\",\n  \"manifest_sha256\": \"" +
        std::string(64, 'b') + "\"\n}\n";
    CHECK(WritePadded(base + L"\\Manager\\pending.request.json", request, 64u << 10));
    CHECK(WritePadded(base + L"\\Manager\\offline.done.json",
                      done.substr(0, done.find("save")) + "restore" +
                          done.substr(done.find("save") + 4), 64u << 10));
    CHECK(WriteSized(base + L"\\Manager\\next.plan", 1u << 20));

    CHECK(process.Request("read_state", params, 3000, result, code, requestError));
    CHECK(result.get("state") && result.get("state")->string == "pending-request");
    CHECK(process.Request("preflight", params, 3000, result, code, requestError));
    CHECK(result.get("status") && result.get("status")->string == "blocked" &&
          result.get("reason") && result.get("reason")->string == "pending-request");
    CHECK(!process.Request("prepare_job", params, 3000, result, code, requestError));
    CHECK(GetFileAttributesW((base + L"\\Manager\\pending.request.json").c_str()) !=
          INVALID_FILE_ATTRIBUTES);

    CHECK(WritePadded(base + L"\\Manager\\offline.done.json", done, 64u << 10));
    CHECK(process.Request("read_state", params, 3000, result, code, requestError));
    CHECK(result.get("state") && result.get("state")->string == "completed-pending");
    CHECK(result.get("completed_pending") && result.get("completed_pending")->boolean);

    Json job;
    job.type = Json::Object;
    job.object["job_id"].type = Json::String;
    job.object["job_id"].string = jobId;
    CHECK(process.Request("query_job", job, 3000, result, code, requestError));
    CHECK(result.get("state") && result.get("state")->string == "completed");
    CHECK(process.Request("preflight", params, 3000, result, code, requestError));
    CHECK(result.get("status") && result.get("status")->string == "ready");

    CHECK(process.Request("prepare_job", params, 3000, result, code, requestError));
    CHECK(result.get("state") && result.get("state")->string == "prepared");
    CHECK(GetFileAttributesW((base + L"\\Manager\\pending.request.json").c_str()) ==
          INVALID_FILE_ATTRIBUTES);
    CHECK(GetFileAttributesW((base + L"\\Manager\\next.plan").c_str()) ==
          INVALID_FILE_ATTRIBUTES);
    const std::string nextJob = result.get("job_id")->string;
    job.object["job_id"].string = nextJob;
    CHECK(process.Request("cancel_job", job, 3000, result, code, requestError));
    CHECK(process.Shutdown());
    RemoveTree(base);
}
