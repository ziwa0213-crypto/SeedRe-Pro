#include "boot_broker.h"

#include "../common/json_mini.h"
#include "../common/pathutil.h"

#include <windows.h>
#include <bcrypt.h>
#include <shlobj.h>

#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <set>
#include <utility>
#include <vector>

namespace seedrecover::plugin {
namespace {

constexpr size_t kMaxStateFile = 1024 * 1024;
constexpr size_t kMaxLeases = 1024;
const char kStateSchema[] = "seedre-boot-broker-1";

thread_local std::string g_bootIdentifierForTest;
std::string HexString(const std::string& bytes);

struct BootEnvironmentInformation {
    GUID bootIdentifier;
    ULONG firmwareType;
    ULONG reservedAlignment;
    ULONGLONG bootFlags;
};

std::string CurrentBootIdentifier() {
    if (!g_bootIdentifierForTest.empty()) return g_bootIdentifierForTest;
    using QueryFn = LONG(NTAPI*)(ULONG, PVOID, ULONG, PULONG);
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    const auto query = ntdll
        ? reinterpret_cast<QueryFn>(reinterpret_cast<void*>(
              GetProcAddress(ntdll, "NtQuerySystemInformation")))
        : nullptr;
    BootEnvironmentInformation info{};
    ULONG returned = 0;
    // SYSTEM_BOOT_ENVIRONMENT_INFORMATION (class 90) carries an OS-managed
    // GUID that changes on every boot. It fixes the case where an armed lease
    // never reached the Linux dispatcher and therefore has no attempt marker.
    if (!query || query(90, &info, sizeof(info), &returned) < 0 ||
        returned < sizeof(GUID))
        return std::string();
    const auto* bytes = reinterpret_cast<const char*>(&info.bootIdentifier);
    bool nonzero = false;
    for (size_t i = 0; i < sizeof(GUID); ++i) nonzero |= bytes[i] != 0;
    return nonzero ? HexString(std::string(bytes, sizeof(GUID))) : std::string();
}

using json_mini::Json;

Json StringJson(const std::string& value) {
    Json item;
    item.type = Json::String;
    item.string = value;
    return item;
}

Json BoolJson(bool value) {
    Json item;
    item.type = Json::Bool;
    item.boolean = value;
    return item;
}

Json ObjectJson() {
    Json item;
    item.type = Json::Object;
    return item;
}

Json NullJson() {
    Json item;
    item.type = Json::Null;
    return item;
}

std::string HexString(const std::string& bytes) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (const unsigned char c : bytes) {
        out.push_back(kHex[c >> 4]);
        out.push_back(kHex[c & 15]);
    }
    return out;
}

bool Sha256BytesHex(const std::string& bytes, std::string& hex,
                    std::string& error) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    NTSTATUS status = BCryptOpenAlgorithmProvider(
        &algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
    if (status == 0)
        status = BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0);
    if (status == 0 && !bytes.empty())
        status = BCryptHashData(hash, reinterpret_cast<PUCHAR>(
                                          const_cast<char*>(bytes.data())),
                                static_cast<ULONG>(bytes.size()), 0);
    unsigned char raw[32] = {};
    if (status == 0)
        status = BCryptFinishHash(hash, raw, sizeof(raw), 0);
    if (hash) BCryptDestroyHash(hash);
    if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
    if (status != 0) {
        error = "cannot compute journal SHA-256, status=" +
                std::to_string(static_cast<long long>(status));
        return false;
    }
    hex = HexString(std::string(reinterpret_cast<const char*>(raw), sizeof(raw)));
    return true;
}

bool GetString(const Json& object, const char* key, std::string& out) {
    const Json* value = object.get(key);
    if (!value || value->type != Json::String) return false;
    out = value->string;
    return true;
}

bool GetBool(const Json& object, const char* key, bool& out) {
    const Json* value = object.get(key);
    if (!value || value->type != Json::Bool) return false;
    out = value->boolean;
    return true;
}

bool ActiveState(const std::string& state) {
    return state == "ready" || state == "arming" || state == "armed";
}

bool ValidState(const std::string& state) {
    return ActiveState(state) || state == "cancelled" || state == "success" ||
           state == "failed" || state == "interrupted";
}

bool ParseSequence(const std::string& text, unsigned long long& out) {
    if (text.empty()) return false;
    for (const unsigned char c : text)
        if (c < '0' || c > '9') return false;
    errno = 0;
    char* end = nullptr;
    const unsigned long long value = std::strtoull(text.c_str(), &end, 10);
    if (errno == ERANGE || !end || *end) return false;
    out = value;
    return true;
}

Json LeaseJson(const BootLease& lease) {
    Json value = ObjectJson();
    value.object["lease_id"] = StringJson(lease.leaseId);
    value.object["state"] = StringJson(lease.state);
    value.object["plugin_owned"] = BoolJson(lease.pluginOwned);
    value.object["plugin_id"] = StringJson(lease.pluginId);
    value.object["plugin_version"] = StringJson(lease.pluginVersion);
    value.object["job_id"] = StringJson(lease.jobId);
    value.object["target_identity"] = StringJson(lease.targetIdentity);
    value.object["boot_job_schema"] = StringJson(lease.bootJobSchema);
    value.object["payload_id"] = StringJson(lease.payloadId);
    value.object["payload_path"] = StringJson(lease.payloadPath);
    value.object["payload_sha256"] = StringJson(lease.payloadSha256);
    value.object["registrar_log"] =
        StringJson(lease.registrarLog.size() <= 8192
                       ? lease.registrarLog
                       : lease.registrarLog.substr(0, 8192));
    if (!lease.armedBootId.empty())
        value.object["armed_boot_id"] = StringJson(lease.armedBootId);
    return value;
}

// Stable ASCII projection consumed by the pre-boot Linux dispatcher. Every
// free-form field is hexadecimal so the dispatcher never needs a general JSON
// parser; the surrounding journal carries a whole-file SHA-256 and remains the
// authority for leases and state transitions.
Json OfflineLeaseJson(const BootLease& lease) {
    Json value = ObjectJson();
    value.object["lease_id"] = StringJson(lease.leaseId);
    value.object["state"] = StringJson(lease.state);
    value.object["plugin_owned"] = BoolJson(lease.pluginOwned);
    value.object["plugin_id_hex"] = StringJson(HexString(lease.pluginId));
    value.object["plugin_version_hex"] = StringJson(HexString(lease.pluginVersion));
    value.object["job_id_hex"] = StringJson(HexString(lease.jobId));
    value.object["target_identity_hex"] = StringJson(HexString(lease.targetIdentity));
    value.object["boot_job_schema_hex"] = StringJson(HexString(lease.bootJobSchema));
    value.object["payload_id_hex"] = StringJson(HexString(lease.payloadId));
    value.object["payload_path_hex"] = StringJson(HexString(lease.payloadPath));
    value.object["payload_sha256"] = StringJson(lease.payloadSha256);
    return value;
}

bool IsLowerHex64(const std::string& value) {
    return value.size() == 64 &&
           std::all_of(value.begin(), value.end(), [](unsigned char c) {
               return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
           });
}

bool VerifyStateEnvelope(const std::string& raw, std::string& base,
                         std::string& digest, std::string& error) {
    base.clear();
    digest.clear();
    std::string text = raw;
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r'))
        text.pop_back();
    static const std::string kPrefix = ",\"file_sha256\":\"";
    const size_t at = text.rfind(kPrefix);
    if (at == std::string::npos || text.size() != at + kPrefix.size() + 64 + 2 ||
        text[text.size() - 2] != '"' || text.back() != '}') {
        error = "lease journal has no complete SHA-256 envelope";
        return false;
    }
    const std::string stored = text.substr(at + kPrefix.size(), 64);
    if (!IsLowerHex64(stored)) {
        error = "lease journal SHA-256 is malformed";
        return false;
    }
    base = text.substr(0, at);
    base.push_back('}');
    std::string actual, hashError;
    if (!Sha256BytesHex(base, actual, hashError)) {
        error = hashError;
        return false;
    }
    if (actual != stored) {
        error = "lease journal bytes differ from their SHA-256 envelope";
        return false;
    }
    digest = stored;
    return true;
}

bool ReadStateFile(const std::wstring& path, std::string& text, bool& missing,
                   std::string& error);

struct ReconcileRecord {
    std::string schema;
    std::string leaseId;
    std::string journalSha256;
    std::string outcome;
};

bool ReadReconcileRecord(const std::wstring& path, bool resultRecord,
                         ReconcileRecord& out, bool& exists,
                         std::string& error) {
    out = {};
    exists = false;
    std::string text;
    bool missing = false;
    if (!ReadStateFile(path, text, missing, error)) return false;
    if (missing) return true;
    if (text.size() > 16384) {
        error = "plugin boot reconciliation record exceeds 16 KiB";
        return false;
    }
    exists = true;
    Json root;
    if (!json_mini::Parse(text, root, &error) || root.type != Json::Object ||
        !GetString(root, "schema", out.schema) ||
        !GetString(root, "lease_id", out.leaseId) ||
        !GetString(root, "journal_sha256", out.journalSha256)) {
        if (error.empty()) error = "plugin boot reconciliation record is invalid";
        return false;
    }
    const char* schema = resultRecord ? "seedre-plugin-boot-result-1"
                                      : "seedre-plugin-boot-attempt-1";
    if (out.schema != schema || out.leaseId.empty() ||
        !IsLowerHex64(out.journalSha256)) {
        error = "plugin boot reconciliation record has an invalid schema, lease or journal hash";
        return false;
    }
    if (resultRecord) {
        if (!GetString(root, "outcome", out.outcome) ||
            (out.outcome != "success" && out.outcome != "failed")) {
            error = "plugin boot result outcome must be success or failed";
            return false;
        }
    }
    error.clear();
    return true;
}

unsigned long long LeaseSerial(const std::string& id) {
    static const std::string prefix = "boot-lease-";
    unsigned long long serial = 0;
    if (id.rfind(prefix, 0) == 0) ParseSequence(id.substr(prefix.size()), serial);
    return serial;
}

bool ParseLeaseJson(const Json& value, BootLease& out) {
    if (value.type != Json::Object ||
        !GetString(value, "lease_id", out.leaseId) || out.leaseId.empty() ||
        !GetString(value, "state", out.state) || !ValidState(out.state) ||
        !GetBool(value, "plugin_owned", out.pluginOwned) ||
        !GetString(value, "plugin_id", out.pluginId) ||
        !GetString(value, "plugin_version", out.pluginVersion) ||
        !GetString(value, "job_id", out.jobId) ||
        !GetString(value, "target_identity", out.targetIdentity) ||
        !GetString(value, "boot_job_schema", out.bootJobSchema) ||
        !GetString(value, "payload_id", out.payloadId) ||
        !GetString(value, "payload_path", out.payloadPath) ||
        !GetString(value, "payload_sha256", out.payloadSha256) ||
        !GetString(value, "registrar_log", out.registrarLog))
        return false;
    const Json* boot = value.get("armed_boot_id");
    if (boot) {
        if (boot->type != Json::String ||
            (!boot->string.empty() &&
             (boot->string.size() != 32 ||
              boot->string.find_first_not_of("0123456789abcdef") != std::string::npos)))
            return false;
        out.armedBootId = boot->string;
    }
    out.durable = true;
    return true;
}

bool ReadStateFile(const std::wstring& path, std::string& text, bool& missing,
                   std::string& error) {
    text.clear();
    missing = false;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING,
                              FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN,
                              nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD code = GetLastError();
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) {
            missing = true;
            return true;
        }
        error = "cannot open lease journal, error=" + std::to_string(code);
        return false;
    }
    FILE_ATTRIBUTE_TAG_INFO attributes{};
    LARGE_INTEGER size{};
    bool ok = GetFileInformationByHandleEx(file, FileAttributeTagInfo,
                                           &attributes, sizeof(attributes)) &&
              (attributes.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0 &&
              (attributes.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 &&
              GetFileSizeEx(file, &size) && size.QuadPart > 0 &&
              size.QuadPart <= static_cast<LONGLONG>(kMaxStateFile);
    if (!ok) {
        CloseHandle(file);
        error = "lease journal is not a bounded plain file";
        return false;
    }
    text.resize(static_cast<size_t>(size.QuadPart));
    size_t at = 0;
    while (ok && at < text.size()) {
        const DWORD want = static_cast<DWORD>(
            std::min<size_t>(text.size() - at, 1u << 20));
        DWORD got = 0;
        ok = ReadFile(file, text.data() + at, want, &got, nullptr) && got != 0;
        at += got;
    }
    CloseHandle(file);
    if (!ok) error = "cannot read lease journal";
    return ok;
}

bool WriteStateFile(const std::wstring& path, const std::string& text,
                    std::string& error) {
    const std::wstring parent = ParentDir(path);
    if (parent.empty() || !MakeDirTree(parent)) {
        error = "cannot create lease journal directory";
        return false;
    }
    const DWORD parentAttrs = GetFileAttributesW(parent.c_str());
    if (parentAttrs == INVALID_FILE_ATTRIBUTES ||
        (parentAttrs & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (parentAttrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        error = "lease journal directory is not a plain directory";
        return false;
    }
    const DWORD targetAttrs = GetFileAttributesW(path.c_str());
    if (targetAttrs != INVALID_FILE_ATTRIBUTES &&
        ((targetAttrs & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
         (targetAttrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0)) {
        error = "lease journal path is not a plain file";
        return false;
    }
    static volatile LONG sequence = 0;
    const std::wstring temporary = path + L".tmp-" +
        std::to_wstring(GetCurrentProcessId()) + L"-" +
        std::to_wstring(GetTickCount64()) + L"-" +
        std::to_wstring(InterlockedIncrement(&sequence));
    HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        error = "cannot create lease journal temporary file, error=" +
                std::to_string(GetLastError());
        return false;
    }
    size_t at = 0;
    bool ok = true;
    while (at < text.size()) {
        const DWORD want = static_cast<DWORD>(
            std::min<size_t>(text.size() - at, 1u << 20));
        DWORD wrote = 0;
        if (!WriteFile(file, text.data() + at, want, &wrote, nullptr) ||
            wrote != want) {
            ok = false;
            break;
        }
        at += wrote;
    }
    if (ok && !FlushFileBuffers(file)) ok = false;
    CloseHandle(file);
    if (!ok || !MoveFileExW(temporary.c_str(), path.c_str(),
                            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        const DWORD code = GetLastError();
        DeleteFileW(temporary.c_str());
        error = "cannot publish lease journal, error=" + std::to_string(code);
        return false;
    }
    return true;
}

}  // namespace

std::wstring DefaultBootBrokerStateFile() {
    const std::wstring root = ProductRootDir();
    if (root.empty()) return {};
    return JoinPath(JoinPath(root, L"State"), L"boot-broker.json");
}

BootBroker::BootBroker(BootRegistrar registrar, std::wstring stateFile)
    : registrar_(std::move(registrar)), stateFile_(std::move(stateFile)) {
    if (stateFile_.empty()) return;
    if (!AcquireStateLock()) return;
    LoadJournal();
}

BootBroker::~BootBroker() {
    if (stateLock_) CloseHandle(static_cast<HANDLE>(stateLock_));
}

bool BootBroker::AcquireStateLock() {
    const std::wstring parent = ParentDir(stateFile_);
    if (parent.empty() || !MakeDirTree(parent)) {
        startupError_ = {"state-lock-failed", "cannot create lease journal directory"};
        storageReady_ = false;
        return false;
    }
    const DWORD parentAttrs = GetFileAttributesW(parent.c_str());
    if (parentAttrs == INVALID_FILE_ATTRIBUTES ||
        (parentAttrs & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (parentAttrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        startupError_ = {"state-lock-failed",
                         "lease journal directory is not a plain directory"};
        storageReady_ = false;
        return false;
    }
    const std::wstring lockPath = stateFile_ + L".lock";
    const DWORD lockAttrs = GetFileAttributesW(lockPath.c_str());
    if (lockAttrs != INVALID_FILE_ATTRIBUTES &&
        ((lockAttrs & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
         (lockAttrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0)) {
        startupError_ = {"state-lock-failed",
                         "lease journal lock path is not a plain file"};
        storageReady_ = false;
        return false;
    }
    HANDLE lock = CreateFileW(lockPath.c_str(), GENERIC_READ | GENERIC_WRITE | DELETE,
                              0, nullptr, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT |
                                  FILE_FLAG_DELETE_ON_CLOSE,
                              nullptr);
    if (lock == INVALID_HANDLE_VALUE) {
        const DWORD code = GetLastError();
        startupError_ = {code == ERROR_SHARING_VIOLATION ? "state-busy" : "state-lock-failed",
                         code == ERROR_SHARING_VIOLATION
                             ? "another Boot Broker owns the lease journal"
                             : "cannot lock lease journal, error=" + std::to_string(code)};
        storageReady_ = false;
        return false;
    }
    FILE_ATTRIBUTE_TAG_INFO info{};
    if (!GetFileInformationByHandleEx(lock, FileAttributeTagInfo, &info, sizeof(info)) ||
        (info.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0) {
        CloseHandle(lock);
        startupError_ = {"state-lock-failed", "lease journal lock is not a plain file"};
        storageReady_ = false;
        return false;
    }
    stateLock_ = lock;
    return true;
}

bool BootBroker::Fail(BootBrokerError& error, const char* code, const std::string& message) {
    error.code = code;
    error.message = message;
    return false;
}

bool BootBroker::Healthy(BootBrokerError* error) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!storageReady_) {
        if (error) *error = startupError_;
        return false;
    }
    if (error) *error = BootBrokerError();
    return true;
}

bool BootBroker::StorageReady(BootBrokerError& error) const {
    if (storageReady_) return true;
    error = startupError_;
    return false;
}

bool BootBroker::PersistLocked(BootBrokerError& error) const {
    if (stateFile_.empty()) return true;
    if (!StorageReady(error)) return false;
    Json root = ObjectJson();
    root.object["schema"] = StringJson(kStateSchema);
    root.object["sequence"] = StringJson(std::to_string(sequence_));
    root.object["active_id"] = StringJson(activeId_);
    Json leases;
    leases.type = Json::Array;
    std::vector<const BootLease*> terminal;
    for (const auto& item : leases_) {
        if (!activeId_.empty() && item.first == activeId_) continue;
        if (!ActiveState(item.second.state)) terminal.push_back(&item.second);
    }
    std::sort(terminal.begin(), terminal.end(), [](const BootLease* left, const BootLease* right) {
        return LeaseSerial(left->leaseId) > LeaseSerial(right->leaseId);
    });
    if (!activeId_.empty()) {
        auto active = leases_.find(activeId_);
        if (active != leases_.end()) leases.array.push_back(LeaseJson(active->second));
    }
    for (size_t i = 0; i < terminal.size() && i < 32; ++i)
        leases.array.push_back(LeaseJson(*terminal[i]));
    root.object["leases"] = std::move(leases);
    const BootLease* active = nullptr;
    if (!activeId_.empty()) {
        const auto it = leases_.find(activeId_);
        if (it != leases_.end() && it->second.pluginOwned) active = &it->second;
    }
    const std::string offline = json_mini::Serialize(
        active ? OfflineLeaseJson(*active) : NullJson());
    std::string base = json_mini::Serialize(root);
    if (base.empty() || base.front() != '{')
        return Fail(error, "state-serialize-failed",
                    "lease journal serialization is not a JSON object");
    // Keep the only pre-boot projection as the first top-level field. The
    // rescue layer can validate an anchored prefix without losing itself in
    // escaped text inside lease logs; normal JSON parsing still sees the full
    // journal and the SHA-256 envelope below binds both together.
    base.insert(1, "\"offline\":" + offline + ",");
    std::string digest, hashError;
    if (!Sha256BytesHex(base, digest, hashError))
        return Fail(error, "state-hash-failed", hashError);
    std::string serialized = base;
    if (serialized.empty() || serialized.back() != '}')
        return Fail(error, "state-serialize-failed",
                    "lease journal serialization has no closing object");
    serialized.pop_back();
    serialized += ",\"file_sha256\":\"" + digest + "\"}\n";
    if (serialized.size() > kMaxStateFile)
        return Fail(error, "state-too-large", "boot broker journal exceeds 1 MiB");
    std::string detail;
    if (!WriteStateFile(stateFile_, serialized, detail))
        return Fail(error, "state-persist-failed", detail);
    return true;
}

void BootBroker::LoadJournal() {
    std::string text, error;
    bool missing = false;
    if (!ReadStateFile(stateFile_, text, missing, error)) {
        startupError_ = {"state-load-failed", error};
        storageReady_ = false;
        return;
    }
    if (missing) return;
    std::string journal, journalDigest, envelopeError;
    if (!VerifyStateEnvelope(text, journal, journalDigest, envelopeError)) {
        startupError_ = {"state-integrity-failed", envelopeError};
        storageReady_ = false;
        return;
    }
    Json root;
    std::string parseError;
    if (!json_mini::Parse(journal, root, &parseError) || root.type != Json::Object) {
        startupError_ = {"state-load-failed", "lease journal is not a JSON object"};
        storageReady_ = false;
        return;
    }
    std::string schema, sequenceText, active;
    const Json* leasesJson = root.get("leases");
    if (!GetString(root, "schema", schema) || schema != kStateSchema ||
        !GetString(root, "sequence", sequenceText) ||
        !ParseSequence(sequenceText, sequence_) ||
        !GetString(root, "active_id", active) ||
        !leasesJson || leasesJson->type != Json::Array ||
        leasesJson->array.size() > kMaxLeases) {
        startupError_ = {"state-load-failed", "lease journal header is invalid"};
        storageReady_ = false;
        return;
    }
    std::map<std::string, BootLease> loaded;
    for (const Json& item : leasesJson->array) {
        BootLease lease;
        if (!ParseLeaseJson(item, lease) || loaded.find(lease.leaseId) != loaded.end()) {
            startupError_ = {"state-load-failed", "lease journal contains an invalid or duplicate lease"};
            storageReady_ = false;
            return;
        }
        const std::string prefix = "boot-lease-";
        if (lease.leaseId.rfind(prefix, 0) == 0) {
            unsigned long long serial = 0;
            if (ParseSequence(lease.leaseId.substr(prefix.size()), serial) &&
                serial > sequence_)
                sequence_ = serial;
        }
        loaded[lease.leaseId] = lease;
    }
    if (!active.empty()) {
        auto it = loaded.find(active);
        if (it == loaded.end() || !ActiveState(it->second.state)) {
            startupError_ = {"state-load-failed", "lease journal active id is invalid"};
            storageReady_ = false;
            return;
        }
    }
    for (const auto& item : loaded) {
        if (ActiveState(item.second.state) && item.first != active) {
            startupError_ = {"state-load-failed", "lease journal has an unreferenced active lease"};
            storageReady_ = false;
            return;
        }
    }
    leases_ = std::move(loaded);
    activeId_ = std::move(active);

    // The pre-boot dispatcher records an attempt before handing control to a
    // plugin initramfs. On the next Windows start, consume that evidence once:
    // use a matching result when present, otherwise preserve the truth as
    // "interrupted" instead of leaving an armed lease permanently blocking all
    // future Boot Broker work.
    if (!activeId_.empty()) {
        auto activeIt = leases_.find(activeId_);
        if (activeIt != leases_.end() && activeIt->second.pluginOwned &&
            activeIt->second.state == "armed") {
            bool reconciled = false;
            const std::wstring stateDir = ParentDir(stateFile_);
            const std::wstring attemptPath =
                JoinPath(stateDir, L"boot-attempt.json");
            const std::wstring resultPath =
                JoinPath(stateDir, L"boot-plugin-result.json");
            ReconcileRecord attempt;
            bool attemptExists = false;
            std::string reconcileError;
            if (!ReadReconcileRecord(attemptPath, false, attempt, attemptExists,
                                     reconcileError)) {
                startupError_ = {"state-reconcile-failed", reconcileError};
                storageReady_ = false;
                return;
            }
            if (attemptExists && attempt.leaseId == activeId_) {
                if (attempt.journalSha256 != journalDigest) {
                    startupError_ = {"state-reconcile-failed",
                        "boot attempt does not match the current journal SHA-256"};
                    storageReady_ = false;
                    return;
                }
                ReconcileRecord result;
                bool resultExists = false;
                if (!ReadReconcileRecord(resultPath, true, result, resultExists,
                                         reconcileError)) {
                    startupError_ = {"state-reconcile-failed", reconcileError};
                    storageReady_ = false;
                    return;
                }
                std::string nextState = "interrupted";
                if (resultExists && result.leaseId == activeId_) {
                    if (result.journalSha256 != journalDigest) {
                        startupError_ = {"state-reconcile-failed",
                            "plugin boot result does not match the current journal SHA-256"};
                        storageReady_ = false;
                        return;
                    }
                    nextState = result.outcome;
                }
                const std::string previousState = activeIt->second.state;
                const std::string previousActive = activeId_;
                activeIt->second.state = nextState;
                activeId_.clear();
                BootBrokerError persistError;
                if (!PersistLocked(persistError)) {
                    activeIt->second.state = previousState;
                    activeId_ = previousActive;
                    startupError_ = {"state-reconcile-failed",
                        "cannot persist reconciled boot outcome: " +
                            persistError.message};
                    storageReady_ = false;
                    return;
                }
                reconciled = true;
            }
            // If the armed lease carries the OS boot identifier from the
            // process that armed it, a different current identifier proves a
            // reboot happened even when Linux failed before creating an
            // attempt marker. Reconcile that truth instead of leaving a
            // permanent "armed" lease and a dead BootOrder entry. Older
            // journals without this additive field retain the previous
            // attempt-only behavior.
            if (!reconciled && !activeIt->second.armedBootId.empty()) {
                const std::string current = CurrentBootIdentifier();
                if (!current.empty() && current != activeIt->second.armedBootId) {
                    const std::string previousState = activeIt->second.state;
                    const std::string previousActive = activeId_;
                    activeIt->second.state = "interrupted";
                    if (activeIt->second.registrarLog.size() < 7600)
                        activeIt->second.registrarLog +=
                            "boot armed in a previous OS session without plugin attempt; interrupted\n";
                    activeId_.clear();
                    BootBrokerError persistError;
                    if (!PersistLocked(persistError)) {
                        activeIt->second.state = previousState;
                        activeId_ = previousActive;
                        startupError_ = {"state-reconcile-failed",
                            "cannot persist cross-boot interruption: " +
                                persistError.message};
                        storageReady_ = false;
                        return;
                    }
                }
            }
        }
    }
}

bool BootBroker::RegisterManifest(const Manifest& manifest, BootBrokerError& error) {
    error = BootBrokerError();
    if (!StorageReady(error)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (manifest.id.empty()) return Fail(error, "manifest-invalid", "plugin id is empty");
    manifests_[manifest.id] = manifest;
    return true;
}

bool BootBroker::PrepareLease(const std::string& pluginId, const std::string& jobId,
                              const std::string& targetIdentity, const std::string& payloadId,
                              const std::string& payloadSha256, BootLease& out,
                              BootBrokerError& error) {
    error = BootBrokerError();
    if (!StorageReady(error)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!activeId_.empty()) return Fail(error, "boot-busy", "another next-boot operation is armed");
    if (targetIdentity.empty()) return Fail(error, "target-identity-missing", "target identity is required");
    if (jobId.empty()) return Fail(error, "job-id-missing", "job id is required");
    if (jobId.size() > 256 || targetIdentity.size() > 4096 ||
        pluginId.size() > 64)
        return Fail(error, "lease-field-too-large", "boot lease metadata exceeds its bound");
    auto manifestIt = manifests_.find(pluginId);
    if (manifestIt == manifests_.end())
        return Fail(error, "plugin-not-registered", "plugin manifest is not registered");
    const Manifest& manifest = manifestIt->second;
    const bool provider = std::find(manifest.roles.begin(), manifest.roles.end(), "boot-provider") !=
                          manifest.roles.end();
    const bool request = std::find(manifest.capabilities.begin(), manifest.capabilities.end(), "boot.request") !=
                         manifest.capabilities.end();
    if (!provider || !request)
        return Fail(error, "boot-capability-missing", "plugin lacks boot-provider or boot.request");
    auto payload = std::find_if(manifest.payloads.begin(), manifest.payloads.end(),
                                [&](const Payload& item) { return item.id == payloadId; });
    if (payload == manifest.payloads.end())
        return Fail(error, "payload-not-found", "boot payload is not declared");
    if (payload->sha256 != payloadSha256)
        return Fail(error, "payload-hash-mismatch", "boot payload hash differs from manifest");
    if (manifest.version.size() > 128 || manifest.bootJobSchema.size() > 128 ||
        payloadId.size() > 128 || payload->path.size() > 4096 ||
        payloadSha256.size() != 64)
        return Fail(error, "lease-field-too-large", "boot lease metadata exceeds its bound");
    if (sequence_ == std::numeric_limits<unsigned long long>::max())
        return Fail(error, "lease-sequence-exhausted", "boot lease sequence is exhausted");

    const unsigned long long previousSequence = sequence_;
    ++sequence_;
    BootLease lease;
    lease.leaseId = "boot-lease-" + std::to_string(sequence_);
    lease.state = "ready";
    lease.pluginOwned = true;
    lease.pluginId = pluginId;
    lease.pluginVersion = manifest.version;
    lease.jobId = jobId;
    lease.targetIdentity = targetIdentity;
    lease.bootJobSchema = manifest.bootJobSchema;
    lease.payloadId = payloadId;
    lease.payloadPath = payload->path;
    lease.payloadSha256 = payloadSha256;
    leases_[lease.leaseId] = lease;
    activeId_ = lease.leaseId;
    if (!PersistLocked(error)) {
        leases_.erase(lease.leaseId);
        activeId_.clear();
        sequence_ = previousSequence;
        return false;
    }
    lease.durable = !stateFile_.empty();
    leases_[lease.leaseId].durable = lease.durable;
    out = lease;
    return true;
}

bool BootBroker::ReserveCoreBoot(const std::string& owner, const std::string& jobId,
                         const std::string& targetIdentity, BootLease& out,
                         BootBrokerError& error) {
    error = BootBrokerError();
    if (!StorageReady(error)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!activeId_.empty()) return Fail(error, "boot-busy", "another next-boot operation is armed");
    if (owner.empty() || jobId.empty() || targetIdentity.empty())
        return Fail(error, "core-reservation-invalid", "owner, job and target are required");
    if (owner.size() > 128 || jobId.size() > 256 || targetIdentity.size() > 4096)
        return Fail(error, "core-reservation-invalid", "core boot reservation is too large");
    if (sequence_ == std::numeric_limits<unsigned long long>::max())
        return Fail(error, "lease-sequence-exhausted", "boot lease sequence is exhausted");
    const unsigned long long previousSequence = sequence_;
    ++sequence_;
    BootLease lease;
    lease.leaseId = "boot-lease-" + std::to_string(sequence_);
    lease.state = "armed";
    lease.pluginOwned = false;
    lease.pluginId = owner;
    lease.jobId = jobId;
    lease.targetIdentity = targetIdentity;
    leases_[lease.leaseId] = lease;
    activeId_ = lease.leaseId;
    if (!PersistLocked(error)) {
        leases_.erase(lease.leaseId);
        activeId_.clear();
        sequence_ = previousSequence;
        return false;
    }
    lease.durable = !stateFile_.empty();
    leases_[lease.leaseId].durable = lease.durable;
    out = lease;
    return true;
}

bool BootBroker::ArmLease(const std::string& leaseId, BootLease& out, BootBrokerError& error) {
    error = BootBrokerError();
    if (!StorageReady(error)) return false;
    BootLease registrarView;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = leases_.find(leaseId);
        if (it == leases_.end()) return Fail(error, "lease-not-found", "boot lease does not exist");
        if (it->second.state != "ready")
            return Fail(error, "invalid-lease-state", "only a ready lease can be armed");
        if (!registrar_)
            return Fail(error, "registrar-not-configured",
                        "no core boot registrar is configured");
        it->second.state = "arming";
        if (!PersistLocked(error)) {
            it->second.state = "ready";
            return false;
        }
        registrarView = it->second;
    }
    std::string registerError;
    BootRegistrarResult registration;
    try {
        registration = registrar_(registrarView, registerError);
    } catch (...) {
        // Preserve the registered-registrar contract used by existing
        // callers: an exception is treated as a failed registration whose
        // platform transaction left no change. A registrar that genuinely
        // cannot prove rollback must return BootRegistrarResult(false, true).
        registration = BootRegistrarResult();
        registerError = "boot registration threw an exception";
    }
    if (!registration.armed) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = leases_.find(leaseId);
        if (registration.uncertain) {
            if (it != leases_.end() && it->second.state == "arming") {
                it->second.registrarLog =
                    registerError.empty() ? "registrar state is uncertain" : registerError;
                BootBrokerError persistError;
                if (!PersistLocked(persistError)) {
                    it->second.durable = false;
                    storageReady_ = false;
                    startupError_ = persistError;
                }
            }
            return Fail(error, "registrar-state-uncertain",
                        registerError.empty()
                            ? "boot registration may be partially present; inspect before recovery"
                            : registerError);
        }
        if (it != leases_.end() && it->second.state == "arming") {
            it->second.state = "ready";
            BootBrokerError persistError;
            if (!PersistLocked(persistError))
                registerError += "; rollback state not persisted: " + persistError.message;
        }
        return Fail(error, "registrar-failed",
                    registerError.empty() ? "boot registration failed" : registerError);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = leases_.find(leaseId);
    if (it == leases_.end() || it->second.state != "arming")
        return Fail(error, "invalid-lease-state", "boot lease changed while arming");
    it->second.state = "armed";
    it->second.armedBootId = CurrentBootIdentifier();
    it->second.registrarLog = registerError;
    BootBrokerError persistError;
    if (!PersistLocked(persistError)) {
        it->second.durable = false;
        if (!it->second.registrarLog.empty() && it->second.registrarLog.back() != '\n')
            it->second.registrarLog.push_back('\n');
        it->second.registrarLog += "state-persist-failed: " + persistError.message;
        // The physical boot entry is already armed. Keep the in-memory state
        // truthful, but block every new transaction until a process restart
        // reloads and reconciles the durable journal.
        storageReady_ = false;
        startupError_ = persistError;
    } else {
        it->second.durable = !stateFile_.empty();
    }
    out = it->second;
    return true;
}

bool BootBroker::CancelLease(const std::string& leaseId, BootLease& out, BootBrokerError& error) {
    error = BootBrokerError();
    if (!StorageReady(error)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = leases_.find(leaseId);
    if (it == leases_.end()) return Fail(error, "lease-not-found", "boot lease does not exist");
    if (it->second.state == "armed")
        return Fail(error, "armed-cannot-cancel", "armed boot lease cannot be reported as cancelled");
    if (it->second.state == "cancelled") { out = it->second; return true; }
    if (it->second.state != "ready")
        return Fail(error, "invalid-lease-state", "lease cannot be cancelled in its current state");
    const std::string previousState = it->second.state;
    const std::string previousActive = activeId_;
    it->second.state = "cancelled";
    if (activeId_ == leaseId) activeId_.clear();
    if (!PersistLocked(error)) {
        it->second.state = previousState;
        activeId_ = previousActive;
        return false;
    }
    it->second.durable = !stateFile_.empty();
    out = it->second;
    return true;
}

bool BootBroker::CompleteLease(const std::string& leaseId, const std::string& outcome,
                               BootLease& out, BootBrokerError& error) {
    error = BootBrokerError();
    if (!StorageReady(error)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = leases_.find(leaseId);
    if (it == leases_.end()) return Fail(error, "lease-not-found", "boot lease does not exist");
    if (it->second.state != "armed")
        return Fail(error, "invalid-lease-state", "only an armed lease can complete");
    if (outcome != "success" && outcome != "failed" && outcome != "interrupted")
        return Fail(error, "invalid-outcome", "unsupported boot outcome");
    it->second.state = outcome;
    if (activeId_ == leaseId) activeId_.clear();
    BootBrokerError persistError;
    if (!PersistLocked(persistError)) {
        it->second.durable = false;
        if (!it->second.registrarLog.empty() && it->second.registrarLog.back() != '\n')
            it->second.registrarLog.push_back('\n');
        it->second.registrarLog += "state-persist-failed: " + persistError.message;
        storageReady_ = false;
        startupError_ = persistError;
    } else {
        it->second.durable = !stateFile_.empty();
    }
    out = it->second;
    return true;
}

bool BootBroker::RecoverInterruptedLease(const std::string& leaseId, BootLease& out,
                                         BootBrokerError& error) {
    error = BootBrokerError();
    if (!StorageReady(error)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = leases_.find(leaseId);
    if (it == leases_.end()) return Fail(error, "lease-not-found", "boot lease does not exist");
    if (it->second.state != "arming")
        return Fail(error, "invalid-lease-state", "only an interrupted arming lease can be recovered");
    const std::string previousActive = activeId_;
    it->second.state = "interrupted";
    if (activeId_ == leaseId) activeId_.clear();
    if (!PersistLocked(error)) {
        it->second.state = "arming";
        activeId_ = previousActive;
        return false;
    }
    it->second.durable = !stateFile_.empty();
    out = it->second;
    return true;
}

bool BootBroker::QueryLease(const std::string& leaseId, BootLease& out,
                            BootBrokerError& error) const {
    error = BootBrokerError();
    if (!StorageReady(error)) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = leases_.find(leaseId);
    if (it == leases_.end()) return Fail(error, "lease-not-found", "boot lease does not exist");
    out = it->second;
    return true;
}

bool BootBroker::ActiveLease(BootLease& out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!storageReady_) {
        out = BootLease();
        out.state = "state-unavailable";
        return true;
    }
    if (activeId_.empty()) return false;
    out = leases_.at(activeId_);
    return true;
}

void BootBrokerSetBootIdentifierForTest(const std::string& identifier) {
    g_bootIdentifierForTest = identifier;
}

}  // namespace seedrecover::plugin
