#include "package_manager.h"

#include "../common/json_mini.h"
#include "../common/pathutil.h"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cwchar>
#include <string>
#include <utility>
#include <vector>

namespace seedrecover::plugin {
namespace {

constexpr size_t kCopyBuffer = 64 * 1024;

struct TreeEntry {
    std::wstring relative;
    std::wstring full;
    bool directory = false;
};

struct FileHandle {
    HANDLE value = INVALID_HANDLE_VALUE;

    FileHandle() = default;
    explicit FileHandle(HANDLE handle) : value(handle) {}
    ~FileHandle() {
        if (value != INVALID_HANDLE_VALUE) CloseHandle(value);
    }
    FileHandle(const FileHandle&) = delete;
    FileHandle& operator=(const FileHandle&) = delete;
};

struct FindHandle {
    HANDLE value = INVALID_HANDLE_VALUE;

    explicit FindHandle(HANDLE handle) : value(handle) {}
    ~FindHandle() {
        if (value != INVALID_HANDLE_VALUE) FindClose(value);
    }
    FindHandle(const FindHandle&) = delete;
    FindHandle& operator=(const FindHandle&) = delete;
};

bool Fail(PackageError& error, const char* code, std::string message) {
    error.code = code;
    error.message = std::move(message);
    return false;
}

bool MissingPath(DWORD value) {
    return value == ERROR_FILE_NOT_FOUND || value == ERROR_PATH_NOT_FOUND;
}

bool WideToUtf8(const std::wstring& text, std::string& out) {
    out.clear();
    if (text.empty()) return true;
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
                                         text.data(), static_cast<int>(text.size()),
                                         nullptr, 0, nullptr, nullptr);
    if (size <= 0) return false;
    out.resize(static_cast<size_t>(size));
    return WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
                               static_cast<int>(text.size()), &out[0], size,
                               nullptr, nullptr) == size;
}

std::string DisplayPath(const std::wstring& path) {
    std::string text;
    return WideToUtf8(path, text) ? text : "<non-UTF-8-path>";
}

bool SafePluginId(const std::string& id) {
    if (id.size() < 3 || id.size() > 64 || id.back() == '.') return false;
    for (const unsigned char c : id) {
        const bool alpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        const bool digit = c >= '0' && c <= '9';
        if (!(alpha || digit || c == '.' || c == '_' || c == '-')) return false;
    }
    std::string base = id.substr(0, id.find('.'));
    for (char& c : base)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - ('a' - 'A'));
    if (base == "CON" || base == "PRN" || base == "AUX" || base == "NUL") return false;
    if (base.size() == 4 &&
        (base.compare(0, 3, "COM") == 0 || base.compare(0, 3, "LPT") == 0) &&
        base[3] >= '1' && base[3] <= '9') return false;
    return true;
}

std::wstring AsciiWide(const std::string& text) {
    return std::wstring(text.begin(), text.end());
}

std::wstring LeafName(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

std::wstring DisabledMarkerPath(const std::wstring& pluginsRoot,
                                const std::string& pluginId) {
    return JoinPath(JoinPath(pluginsRoot, L".disabled"),
                    std::wstring(pluginId.begin(), pluginId.end()) + L".json");
}

bool ReadDisabledState(const std::wstring& pluginsRoot, const std::string& pluginId,
                       bool& disabled, PackageError& error) {
    disabled = false;
    const std::wstring disabledRoot = JoinPath(pluginsRoot, L".disabled");
    DWORD attrs = GetFileAttributesW(disabledRoot.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        if (MissingPath(GetLastError())) return true;
        return Fail(error, "plugin-state-invalid", "cannot inspect disabled-state directory");
    }
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        return Fail(error, "plugin-state-invalid",
                    "disabled-state path is not a plain directory");
    attrs = GetFileAttributesW(DisabledMarkerPath(pluginsRoot, pluginId).c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        if (MissingPath(GetLastError())) return true;
        return Fail(error, "plugin-state-invalid", "cannot inspect disabled marker");
    }
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
        (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        return Fail(error, "plugin-state-invalid", "disabled marker is not a plain file");
    disabled = true;
    return true;
}

std::string JoinReasons(const std::vector<std::string>& reasons) {
    std::string joined;
    for (const auto& reason : reasons) {
        if (!joined.empty()) joined += "; ";
        joined += reason;
    }
    return joined.empty() ? "package manifest or files are invalid" : joined;
}

bool EnsurePlainDirectory(const std::wstring& path, const char* code,
                          PackageError& error) {
    DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES) {
        if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
            (attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0) return true;
        return Fail(error, code, "path is not a plain directory: " + DisplayPath(path));
    }
    const DWORD inspectError = GetLastError();
    if (!MissingPath(inspectError))
        return Fail(error, code, "cannot inspect directory: " + DisplayPath(path));
    if (!MakeDirTree(path))
        return Fail(error, code, "cannot create directory: " + DisplayPath(path));
    attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        return Fail(error, code, "directory is not plain after creation: " + DisplayPath(path));
    return true;
}

bool CollectTreeRecursive(const std::wstring& dir, const std::wstring& relative,
                          std::vector<TreeEntry>& entries, PackageError& error) {
    const std::wstring pattern = JoinPath(dir, L"*");
    WIN32_FIND_DATAW data{};
    FindHandle find(FindFirstFileW(pattern.c_str(), &data));
    if (find.value == INVALID_HANDLE_VALUE) {
        const DWORD enumError = GetLastError();
        if (MissingPath(enumError)) return true;
        return Fail(error, "package-invalid",
                    "cannot enumerate package directory: " + DisplayPath(dir));
    }
    for (;;) {
        if (wcscmp(data.cFileName, L".") != 0 && wcscmp(data.cFileName, L"..") != 0) {
            const std::wstring name = data.cFileName;
            const std::wstring childRelative =
                relative.empty() ? name : relative + L"\\" + name;
            const std::wstring full = JoinPath(dir, name);
            const DWORD attrs = GetFileAttributesW(full.c_str());
            if (attrs == INVALID_FILE_ATTRIBUTES)
                return Fail(error, "package-invalid",
                            "cannot inspect package member: " + DisplayPath(childRelative));
            if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
                return Fail(error, "package-invalid",
                            "package contains a link or reparse point: " +
                                DisplayPath(childRelative));
            const bool isDirectory = (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
            entries.push_back(TreeEntry{childRelative, full, isDirectory});
            if (isDirectory &&
                !CollectTreeRecursive(full, childRelative, entries, error)) return false;
        }
        if (!FindNextFileW(find.value, &data)) {
            const DWORD enumError = GetLastError();
            if (enumError != ERROR_NO_MORE_FILES)
                return Fail(error, "package-invalid",
                            "package directory enumeration failed: " + DisplayPath(dir));
            break;
        }
    }
    return true;
}

bool CollectTree(const std::wstring& root, std::vector<TreeEntry>& entries,
                 PackageError& error) {
    entries.clear();
    const DWORD attrs = GetFileAttributesW(root.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES)
        return Fail(error, "package-invalid",
                    "cannot inspect package directory: " + DisplayPath(root));
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        return Fail(error, "package-invalid",
                    "package path is not a plain directory: " + DisplayPath(root));
    if (!CollectTreeRecursive(root, L"", entries, error)) return false;
    std::sort(entries.begin(), entries.end(),
              [](const TreeEntry& left, const TreeEntry& right) {
                  return left.relative < right.relative;
              });
    return true;
}

bool PlainFileAttributes(HANDLE file, DWORD& attributes) {
    FILE_ATTRIBUTE_TAG_INFO info{};
    if (!GetFileInformationByHandleEx(file, FileAttributeTagInfo, &info, sizeof(info)))
        return false;
    attributes = info.FileAttributes;
    return true;
}

std::string HexDigest(const unsigned char digest[32]) {
    static const char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (int i = 0; i < 32; ++i) {
        out.push_back(kHex[digest[i] >> 4]);
        out.push_back(kHex[digest[i] & 0x0f]);
    }
    return out;
}

bool HashTree(const std::wstring& root, bool includeRootSignature,
              std::string& digest, PackageError& error) {
    digest.clear();
    std::vector<TreeEntry> entries;
    if (!CollectTree(root, entries, error)) return false;

    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0)
        return Fail(error, "package-verify-failed", "cannot open SHA-256 provider");
    if (BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) != 0) {
        BCryptCloseAlgorithmProvider(algorithm, 0);
        return Fail(error, "package-verify-failed", "cannot start SHA-256 calculation");
    }

    bool ok = true;
    std::vector<unsigned char> buffer(kCopyBuffer);
    const unsigned char separator = 0;
    for (const auto& entry : entries) {
        if (entry.directory) continue;
        if (!includeRootSignature && _wcsicmp(entry.relative.c_str(), L"manifest.sig") == 0) continue;
        std::string relativeUtf8;
        if (!WideToUtf8(entry.relative, relativeUtf8)) {
            ok = Fail(error, "package-invalid", "package path is not valid UTF-16");
            break;
        }
        std::replace(relativeUtf8.begin(), relativeUtf8.end(), '\\', '/');
        if (BCryptHashData(hash, reinterpret_cast<PUCHAR>(&relativeUtf8[0]),
                           static_cast<ULONG>(relativeUtf8.size()), 0) != 0 ||
            BCryptHashData(hash, const_cast<PUCHAR>(&separator), 1, 0) != 0) {
            ok = Fail(error, "package-verify-failed", "cannot hash package path");
            break;
        }
        FileHandle file(CreateFileW(
            entry.full.c_str(), GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
            OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN,
            nullptr));
        if (file.value == INVALID_HANDLE_VALUE) {
            ok = Fail(error, "package-invalid",
                      "cannot open package file: " + DisplayPath(entry.relative));
            break;
        }
        DWORD attributes = 0;
        if (!PlainFileAttributes(file.value, attributes) ||
            (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
            (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            ok = Fail(error, "package-invalid",
                      "package member changed into a link or directory: " +
                          DisplayPath(entry.relative));
            break;
        }
        for (;;) {
            DWORD got = 0;
            if (!ReadFile(file.value, buffer.data(), static_cast<DWORD>(buffer.size()),
                          &got, nullptr)) {
                ok = Fail(error, "package-invalid",
                          "cannot read package file: " + DisplayPath(entry.relative));
                break;
            }
            if (got == 0) break;
            if (BCryptHashData(hash, buffer.data(), got, 0) != 0) {
                ok = Fail(error, "package-verify-failed", "cannot hash package file");
                break;
            }
        }
        if (!ok) break;
        if (BCryptHashData(hash, const_cast<PUCHAR>(&separator), 1, 0) != 0) {
            ok = Fail(error, "package-verify-failed", "cannot finish package path hash");
            break;
        }
    }

    unsigned char raw[32] = {};
    if (ok && BCryptFinishHash(hash, raw, sizeof(raw), 0) != 0)
        ok = Fail(error, "package-verify-failed", "cannot finish package SHA-256");
    BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (ok) digest = HexDigest(raw);
    return ok;
}

bool CopyPlainFile(const std::wstring& source, const std::wstring& target,
                   PackageError& error) {
    FileHandle input(CreateFileW(
        source.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr));
    if (input.value == INVALID_HANDLE_VALUE)
        return Fail(error, "install-copy-failed",
                    "cannot open package file for copy: " + DisplayPath(source));
    DWORD attributes = 0;
    if (!PlainFileAttributes(input.value, attributes) ||
        (attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) != 0)
        return Fail(error, "package-invalid",
                    "package member is not a plain file: " + DisplayPath(source));

    FileHandle output(CreateFileW(target.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                  FILE_ATTRIBUTE_NORMAL, nullptr));
    if (output.value == INVALID_HANDLE_VALUE)
        return Fail(error, "install-copy-failed",
                    "cannot create staged package file: " + DisplayPath(target));

    std::vector<unsigned char> buffer(kCopyBuffer);
    bool ok = true;
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(input.value, buffer.data(), static_cast<DWORD>(buffer.size()), &got,
                      nullptr)) {
            ok = Fail(error, "install-copy-failed",
                      "cannot read package file: " + DisplayPath(source));
            break;
        }
        if (got == 0) break;
        DWORD written = 0;
        if (!WriteFile(output.value, buffer.data(), got, &written, nullptr) || written != got) {
            ok = Fail(error, "install-copy-failed",
                      "cannot write staged package file: " + DisplayPath(target));
            break;
        }
    }
    if (ok && !FlushFileBuffers(output.value))
        ok = Fail(error, "install-copy-failed", "cannot flush staged package file");
    if (!ok) {
        CloseHandle(output.value);
        output.value = INVALID_HANDLE_VALUE;
        DeleteFileW(target.c_str());
    }
    return ok;
}

bool CopyTree(const std::wstring& source, const std::wstring& target,
              PackageError& error) {
    std::vector<TreeEntry> entries;
    if (!CollectTree(source, entries, error)) return false;
    for (const auto& entry : entries) {
        if (!entry.directory) continue;
        const std::wstring destination = JoinPath(target, entry.relative);
        if (!CreateDirectoryW(destination.c_str(), nullptr))
            return Fail(error, "install-copy-failed",
                        "cannot create staged package directory: " +
                            DisplayPath(entry.relative));
    }
    for (const auto& entry : entries) {
        if (entry.directory) continue;
        const std::wstring destination = JoinPath(target, entry.relative);
        if (!CopyPlainFile(entry.full, destination, error)) return false;
    }
    return true;
}

bool RemoveTreeNoFollow(const std::wstring& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) return MissingPath(GetLastError());
    if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) return false;
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        return DeleteFileW(path.c_str()) != false;
    }
    WIN32_FIND_DATAW data{};
    const std::wstring pattern = JoinPath(path, L"*");
    FindHandle find(FindFirstFileW(pattern.c_str(), &data));
    if (find.value != INVALID_HANDLE_VALUE) {
        for (;;) {
            if (wcscmp(data.cFileName, L".") != 0 && wcscmp(data.cFileName, L"..") != 0) {
                const std::wstring child = JoinPath(path, data.cFileName);
                if (!RemoveTreeNoFollow(child)) return false;
            }
            if (!FindNextFileW(find.value, &data)) {
                if (GetLastError() != ERROR_NO_MORE_FILES) return false;
                break;
            }
        }
    } else if (!MissingPath(GetLastError())) {
        return false;
    }
    SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
    return RemoveDirectoryW(path.c_str()) != false;
}

struct UpgradeMarker {
    std::string pluginId;
    std::string oldVersion;
    std::string newVersion;
    std::wstring oldDir;
    std::wstring newDir;
    std::string oldDigest;
    std::string newDigest;
};

bool SafeBaseName(const std::wstring& name) {
    if (name.empty() || name == L"." || name == L"..") return false;
    return name.find_first_of(L"\\/:") == std::wstring::npos;
}

bool PathDirectoryState(const std::wstring& path, bool& exists,
                        PackageError& error, const char* code) {
    exists = false;
    const DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        if (MissingPath(GetLastError())) return true;
        return Fail(error, code, "cannot inspect directory: " + DisplayPath(path));
    }
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        return Fail(error, code, "path is not a plain directory: " + DisplayPath(path));
    exists = true;
    return true;
}

bool ReadSmallText(const std::wstring& path, std::string& text, bool& exists,
                   PackageError& error, const char* code) {
    text.clear();
    exists = false;
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD inspect = GetLastError();
        if (MissingPath(inspect)) return true;
        return Fail(error, code, "cannot open state file: " + DisplayPath(path));
    }
    FILE_ATTRIBUTE_TAG_INFO attrs{};
    LARGE_INTEGER size{};
    bool ok = GetFileInformationByHandleEx(file, FileAttributeTagInfo, &attrs,
                                           sizeof(attrs)) &&
              (attrs.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0 &&
              (attrs.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 &&
              GetFileSizeEx(file, &size) && size.QuadPart > 0 &&
              size.QuadPart <= 65536;
    if (ok) {
        text.resize(static_cast<size_t>(size.QuadPart));
        DWORD got = 0;
        ok = ReadFile(file, &text[0], static_cast<DWORD>(text.size()), &got, nullptr) &&
             got == text.size();
    }
    CloseHandle(file);
    if (!ok) return Fail(error, code, "state file is not a bounded plain file");
    exists = true;
    return true;
}

bool WriteAtomicText(const std::wstring& path, const std::string& text,
                     PackageError& error, const char* code) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES &&
        ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
         (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0))
        return Fail(error, code, "state path is not a plain file");
    static std::atomic<unsigned long long> sequence{0};
    const std::wstring temporary = path + L".tmp-" +
        std::to_wstring(GetCurrentProcessId()) + L"-" +
        std::to_wstring(GetTickCount64()) + L"-" +
        std::to_wstring(++sequence);
    HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return Fail(error, code, "cannot create transaction state file");
    DWORD wrote = 0;
    bool ok = WriteFile(file, text.data(), static_cast<DWORD>(text.size()),
                        &wrote, nullptr) && wrote == text.size() && FlushFileBuffers(file);
    CloseHandle(file);
    if (!ok || !MoveFileExW(temporary.c_str(), path.c_str(),
                            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temporary.c_str());
        return Fail(error, code, "cannot publish transaction state file");
    }
    return true;
}

std::wstring UpgradeMarkerPath(const std::wstring& stagingRoot,
                               const std::string& pluginId) {
    return JoinPath(stagingRoot, L"upgrade-" + AsciiWide(pluginId) + L".json");
}

bool SaveUpgradeMarker(const std::wstring& path, const UpgradeMarker& marker,
                       PackageError& error) {
    json_mini::Json root;
    root.type = json_mini::Json::Object;
    auto text = [](const std::string& value) {
        json_mini::Json item;
        item.type = json_mini::Json::String;
        item.string = value;
        return item;
    };
    root.object["schema"] = text("seedre-plugin-upgrade-1");
    root.object["plugin_id"] = text(marker.pluginId);
    root.object["old_version"] = text(marker.oldVersion);
    root.object["new_version"] = text(marker.newVersion);
    root.object["old_dir"] = text(DisplayPath(marker.oldDir));
    root.object["new_dir"] = text(DisplayPath(marker.newDir));
    root.object["old_digest"] = text(marker.oldDigest);
    root.object["new_digest"] = text(marker.newDigest);
    return WriteAtomicText(path, json_mini::Serialize(root) + "\n", error,
                           "upgrade-marker-write-failed");
}

bool Utf8Exact(const std::string& text, std::wstring& out) {
    out.clear();
    if (text.empty()) return true;
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                         static_cast<int>(text.size()), nullptr, 0);
    if (size <= 0) return false;
    out.resize(static_cast<size_t>(size));
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                               static_cast<int>(text.size()), &out[0], size) == size;
}

bool LoadUpgradeMarker(const std::wstring& path, UpgradeMarker& out, bool& exists,
                       PackageError& error) {
    out = UpgradeMarker();
    std::string bytes;
    if (!ReadSmallText(path, bytes, exists, error, "upgrade-marker-invalid")) return false;
    if (!exists) return true;
    json_mini::Json root;
    if (!json_mini::Parse(bytes, root) || root.type != json_mini::Json::Object)
        return Fail(error, "upgrade-marker-invalid", "upgrade marker is not a JSON object");
    auto stringField = [&](const char* key, std::string& value) {
        const json_mini::Json* item = root.get(key);
        if (!item || item->type != json_mini::Json::String) return false;
        value = item->string;
        return true;
    };
    std::string schema, oldDir, newDir;
    if (!stringField("schema", schema) || schema != "seedre-plugin-upgrade-1" ||
        !stringField("plugin_id", out.pluginId) ||
        !stringField("old_version", out.oldVersion) ||
        !stringField("new_version", out.newVersion) ||
        !stringField("old_dir", oldDir) || !stringField("new_dir", newDir) ||
        !stringField("old_digest", out.oldDigest) ||
        !stringField("new_digest", out.newDigest) ||
        !Utf8Exact(oldDir, out.oldDir) || !Utf8Exact(newDir, out.newDir) ||
        !SafeBaseName(out.oldDir) || !SafeBaseName(out.newDir) ||
        out.oldDigest.size() != 64 || out.newDigest.size() != 64)
        return Fail(error, "upgrade-marker-invalid", "upgrade marker fields are invalid");
    return true;
}

bool DirectoryDigestIfExists(const std::wstring& path, bool& exists,
                             std::string& digest, PackageError& error) {
    digest.clear();
    if (!PathDirectoryState(path, exists, error, "upgrade-recovery-invalid")) return false;
    if (!exists) return true;
    return HashTree(path, true, digest, error);
}

bool RecoverUpgradeMarker(const std::wstring& pluginsRoot,
                          const std::wstring& stagingRoot,
                          const std::string& pluginId, PackageError& error) {
    bool stagingExists = false;
    if (!PathDirectoryState(stagingRoot, stagingExists, error, "upgrade-recovery-invalid"))
        return false;
    if (!stagingExists) return true;
    const std::wstring markerPath = UpgradeMarkerPath(stagingRoot, pluginId);
    UpgradeMarker marker;
    bool markerExists = false;
    if (!LoadUpgradeMarker(markerPath, marker, markerExists, error)) return false;
    if (!markerExists) return true;
    if (marker.pluginId != pluginId)
        return Fail(error, "upgrade-marker-invalid",
                    "upgrade marker plugin id does not match its filename");

    const std::wstring target = JoinPath(pluginsRoot, AsciiWide(pluginId));
    const std::wstring oldPath = JoinPath(stagingRoot, marker.oldDir);
    const std::wstring newPath = JoinPath(stagingRoot, marker.newDir);
    bool targetExists = false, oldExists = false, newExists = false;
    std::string targetDigest, oldDigest, newDigest;
    if (!DirectoryDigestIfExists(target, targetExists, targetDigest, error) ||
        !DirectoryDigestIfExists(oldPath, oldExists, oldDigest, error) ||
        !DirectoryDigestIfExists(newPath, newExists, newDigest, error))
        return false;

    bool safe = false;
    if (targetExists && targetDigest == marker.newDigest) {
        // Publish completed. Remove only the exact verified old tree.
        if (oldExists) {
            if (!RemoveTreeNoFollow(oldPath))
                return Fail(error, "upgrade-cleanup-failed",
                            "cannot remove verified old package tree");
        }
        if (newExists && !RemoveTreeNoFollow(newPath))
            return Fail(error, "upgrade-cleanup-failed",
                        "cannot remove duplicate staged package");
        safe = true;
    } else if (targetExists && targetDigest == marker.oldDigest) {
        // Publication never happened. Keep the installed old tree.
        if (oldExists) return Fail(error, "upgrade-recovery-ambiguous",
                                   "both installed and rollback trees match old package");
        if (newExists && newDigest != marker.newDigest)
            return Fail(error, "upgrade-recovery-ambiguous",
                        "staging directory contents changed; preserved");
        if (newExists && !RemoveTreeNoFollow(newPath))
            return Fail(error, "upgrade-cleanup-failed",
                        "cannot remove abandoned upgrade staging");
        safe = true;
    } else if (!targetExists && oldExists && oldDigest == marker.oldDigest) {
        // The old tree was moved aside, but the new tree was not published.
        if (newExists && newDigest != marker.newDigest)
            return Fail(error, "upgrade-recovery-ambiguous",
                        "staging directory contents changed; preserved");
        if (!MoveFileExW(oldPath.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH))
            return Fail(error, "upgrade-recovery-failed",
                        "cannot restore installed package from rollback directory");
        if (newExists && !RemoveTreeNoFollow(newPath))
            return Fail(error, "upgrade-cleanup-failed",
                        "restored old package but staging cleanup is incomplete");
        safe = true;
    }
    if (!safe)
        return Fail(error, "upgrade-recovery-ambiguous",
                    "upgrade marker matches no verified old/new package state; all trees preserved");
    if (!DeleteFileW(markerPath.c_str()) &&
        GetFileAttributesW(markerPath.c_str()) != INVALID_FILE_ATTRIBUTES)
        return Fail(error, "upgrade-cleanup-failed", "cannot remove completed upgrade marker");
    return true;
}

bool CreateStagingDirectory(const std::wstring& stagingRoot, std::wstring& out,
                            PackageError& error) {
    static std::atomic<unsigned long long> sequence{0};
    const unsigned long processId = static_cast<unsigned long>(GetCurrentProcessId());
    for (int attempt = 0; attempt < 256; ++attempt) {
        const unsigned long long serial = ++sequence;
        const std::wstring name = L"install-" + std::to_wstring(processId) + L"-" +
                                  std::to_wstring(serial);
        const std::wstring candidate = JoinPath(stagingRoot, name);
        if (CreateDirectoryW(candidate.c_str(), nullptr)) {
            out = candidate;
            return true;
        }
        if (GetLastError() != ERROR_ALREADY_EXISTS)
            return Fail(error, "staging-failed",
                        "cannot create package staging directory: " +
                            DisplayPath(candidate));
    }
    return Fail(error, "staging-failed", "cannot allocate a unique package staging directory");
}

void AppendCleanupFailure(PackageError& error, const std::wstring& staging) {
    if (!RemoveTreeNoFollow(staging)) {
        if (!error.message.empty()) error.message += "; ";
        error.message += "staging cleanup incomplete: " + DisplayPath(staging);
    }
}

bool VerifySignature(const PackageSignatureVerifier& verifier, const PluginRecord& record,
                     PackageError& error) {
    if (!verifier)
        return Fail(error, "signature-not-verified",
                    "package signature verification is not configured");
    if (verifier(record, error)) return true;
    if (error.code.empty()) error.code = "signature-not-verified";
    if (error.message.empty()) error.message = "package signature was not verified";
    return false;
}

}  // namespace

bool ComputePluginPackageContentSha256(const std::wstring& packageDir,
                                       std::string& digest,
                                       PackageError& error) {
    error = PackageError();
    return HashTree(packageDir, false, digest, error);
}

PackageManager::PackageManager(std::wstring pluginsRoot, std::string hostApi,
                               PackageSignatureVerifier verifier)
    : pluginsRoot_(std::move(pluginsRoot)),
      hostApi_(std::move(hostApi)),
      verifier_(std::move(verifier)) {}

bool PackageManager::Install(const std::wstring& source, PackageInstallResult& out,
                             PackageError& error, const BootBroker* broker) {
    out = PackageInstallResult();
    error = PackageError();
    if (pluginsRoot_.empty())
        return Fail(error, "install-root-invalid", "plugin root is empty");
    if (source.empty())
        return Fail(error, "package-invalid", "package source is empty");

    PluginRecord sourceRecord;
    std::string inspectError;
    if (!InspectPluginPackage(source, hostApi_, sourceRecord, inspectError))
        return Fail(error, "package-invalid", inspectError);
    if (!sourceRecord.manifestValid)
        return Fail(error, "package-invalid", JoinReasons(sourceRecord.reasons));
    if (!SafePluginId(sourceRecord.manifest.id))
        return Fail(error, "package-invalid", "plugin id is not a safe Windows directory name");
    if (!VerifySignature(verifier_, sourceRecord, error)) return false;
    if (broker != nullptr) {
        BootBrokerError brokerError;
        if (!broker->Healthy(&brokerError))
            return Fail(error, "broker-unavailable",
                        "boot broker state is unavailable: " + brokerError.message);
    }
    if (broker != nullptr) {
        BootLease active;
        if (broker->ActiveLease(active) && active.pluginOwned &&
            active.pluginId == sourceRecord.manifest.id)
            return Fail(error, "plugin-busy",
                        "plugin has an active or ready boot lease");
    }

    std::string sourceDigest;
    if (!HashTree(source, true, sourceDigest, error)) return false;
    if (!EnsurePlainDirectory(pluginsRoot_, "install-root-invalid", error)) return false;

    const std::wstring pluginDirName = AsciiWide(sourceRecord.manifest.id);
    const std::wstring target = JoinPath(pluginsRoot_, pluginDirName);
    const std::wstring stagingRoot = JoinPath(pluginsRoot_, L".staging");
    if (!RecoverUpgradeMarker(pluginsRoot_, stagingRoot,
                              sourceRecord.manifest.id, error)) return false;
    DWORD targetAttrs = GetFileAttributesW(target.c_str());
    if (targetAttrs != INVALID_FILE_ATTRIBUTES) {
        if ((targetAttrs & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
            (targetAttrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
            return Fail(error, "already-installed",
                        "target plugin path exists but is not a plain package directory");
        std::string installedDigest;
        if (!HashTree(target, true, installedDigest, error)) return false;
        if (installedDigest == sourceDigest) {
            out.status = "already-installed";
            out.pluginId = sourceRecord.manifest.id;
            out.version = sourceRecord.manifest.version;
            out.packageDir = target;
            return true;
        }
        return Fail(error, "already-installed",
                    "different package version is already installed; use upgrade flow");
    }
    if (!MissingPath(GetLastError()))
        return Fail(error, "install-root-invalid",
                    "cannot inspect installed plugin path: " + DisplayPath(target));

    if (!EnsurePlainDirectory(stagingRoot, "install-root-invalid", error)) return false;
    std::wstring staging;
    if (!CreateStagingDirectory(stagingRoot, staging, error)) return false;

    bool publish = false;
    if (CopyTree(source, staging, error)) {
        PluginRecord stagedRecord;
        std::string stagedInspectError;
        if (!InspectPluginPackage(staging, hostApi_, stagedRecord, stagedInspectError))
            Fail(error, "package-invalid", stagedInspectError);
        else if (!stagedRecord.manifestValid)
            Fail(error, "package-invalid", JoinReasons(stagedRecord.reasons));
        else if (!VerifySignature(verifier_, stagedRecord, error))
            ;  // Verify the copied bytes, not only the mutable source tree.
        else if (stagedRecord.manifest.id != sourceRecord.manifest.id ||
                 stagedRecord.manifest.version != sourceRecord.manifest.version)
            Fail(error, "package-invalid", "copied package manifest differs from source");
        else {
            std::string stagedDigest;
            if (!HashTree(staging, true, stagedDigest, error)) {
                // Error is already populated.
            } else if (stagedDigest != sourceDigest) {
                Fail(error, "package-invalid", "copied package differs from source");
            } else if (!MoveFileExW(staging.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH)) {
                Fail(error, "publish-failed",
                     "cannot publish staged package: " + DisplayPath(target));
            } else {
                publish = true;
            }
        }
    }
    if (!publish) {
        AppendCleanupFailure(error, staging);
        return false;
    }

    out.status = "installed";
    out.pluginId = sourceRecord.manifest.id;
    out.version = sourceRecord.manifest.version;
    out.packageDir = target;
    return true;
}

bool PackageManager::Upgrade(const std::wstring& source, PackageInstallResult& out,
                             PackageError& error, const BootBroker* broker) {
    out = PackageInstallResult();
    error = PackageError();
    if (pluginsRoot_.empty())
        return Fail(error, "install-root-invalid", "plugin root is empty");
    if (source.empty())
        return Fail(error, "package-invalid", "package source is empty");

    PluginRecord sourceRecord;
    std::string inspectError;
    if (!InspectPluginPackage(source, hostApi_, sourceRecord, inspectError))
        return Fail(error, "package-invalid", inspectError);
    if (!sourceRecord.manifestValid)
        return Fail(error, "package-invalid", JoinReasons(sourceRecord.reasons));
    if (!SafePluginId(sourceRecord.manifest.id))
        return Fail(error, "package-invalid", "plugin id is not a safe Windows directory name");
    if (!VerifySignature(verifier_, sourceRecord, error)) return false;
    if (broker != nullptr) {
        BootBrokerError brokerError;
        if (!broker->Healthy(&brokerError))
            return Fail(error, "broker-unavailable",
                        "boot broker state is unavailable: " + brokerError.message);
        BootLease active;
        if (broker->ActiveLease(active) && active.pluginOwned &&
            active.pluginId == sourceRecord.manifest.id)
            return Fail(error, "plugin-busy", "plugin has an active or ready boot lease");
    }

    if (!EnsurePlainDirectory(pluginsRoot_, "install-root-invalid", error)) return false;
    const std::wstring target = JoinPath(pluginsRoot_, AsciiWide(sourceRecord.manifest.id));
    const std::wstring stagingRoot = JoinPath(pluginsRoot_, L".staging");
    if (!RecoverUpgradeMarker(pluginsRoot_, stagingRoot,
                              sourceRecord.manifest.id, error)) return false;

    PluginRecord installedRecord;
    std::string installedInspectError;
    if (!InspectPluginPackage(target, hostApi_, installedRecord, installedInspectError))
        return Fail(error, "not-installed", installedInspectError);
    if (!installedRecord.manifestValid || installedRecord.manifest.id != sourceRecord.manifest.id)
        return Fail(error, "installed-package-invalid",
                    "the installed package is invalid or has a different plugin id");
    if (!VerifySignature(verifier_, installedRecord, error))
        return Fail(error, "installed-package-invalid",
                    "the installed package signature is not valid: " + error.message);

    std::string sourceDigest, installedDigest;
    if (!HashTree(source, true, sourceDigest, error) ||
        !HashTree(target, true, installedDigest, error)) return false;
    if (sourceDigest == installedDigest) {
        out.status = "already-installed";
        out.pluginId = sourceRecord.manifest.id;
        out.version = sourceRecord.manifest.version;
        out.packageDir = target;
        return true;
    }
    if (installedRecord.manifest.version == sourceRecord.manifest.version)
        return Fail(error, "same-version",
                    "upgrade requires a different package version when content changed");

    if (!EnsurePlainDirectory(stagingRoot, "install-root-invalid", error)) return false;
    std::wstring staging;
    if (!CreateStagingDirectory(stagingRoot, staging, error)) return false;
    PluginRecord stagedRecord;
    std::string stagedInspectError;
    bool staged = CopyTree(source, staging, error);
    if (staged)
        staged = InspectPluginPackage(staging, hostApi_, stagedRecord, stagedInspectError);
    if (staged && !stagedRecord.manifestValid)
        staged = Fail(error, "package-invalid", JoinReasons(stagedRecord.reasons));
    if (staged)
        staged = VerifySignature(verifier_, stagedRecord, error);
    if (staged && (stagedRecord.manifest.id != sourceRecord.manifest.id ||
                   stagedRecord.manifest.version != sourceRecord.manifest.version))
        staged = Fail(error, "package-invalid", "copied package manifest differs from source");
    std::string stagedDigest;
    if (staged) staged = HashTree(staging, true, stagedDigest, error);
    if (staged && stagedDigest != sourceDigest)
        staged = Fail(error, "package-invalid", "copied package differs from source");
    if (!staged) {
        AppendCleanupFailure(error, staging);
        return false;
    }

    const std::wstring oldPath = staging + L".old";
    if (GetFileAttributesW(oldPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
        AppendCleanupFailure(error, staging);
        return Fail(error, "upgrade-staging-conflict", "upgrade rollback path already exists");
    }
    UpgradeMarker marker;
    marker.pluginId = sourceRecord.manifest.id;
    marker.oldVersion = installedRecord.manifest.version;
    marker.newVersion = sourceRecord.manifest.version;
    marker.oldDir = LeafName(oldPath);
    marker.newDir = LeafName(staging);
    marker.oldDigest = installedDigest;
    marker.newDigest = stagedDigest;
    const std::wstring markerPath = UpgradeMarkerPath(stagingRoot, marker.pluginId);
    if (!SaveUpgradeMarker(markerPath, marker, error)) {
        AppendCleanupFailure(error, staging);
        return false;
    }
    if (!MoveFileExW(target.c_str(), oldPath.c_str(), MOVEFILE_WRITE_THROUGH)) {
        const std::string publishError = error.message;
        PackageError cleanup;
        if (!RecoverUpgradeMarker(pluginsRoot_, stagingRoot, marker.pluginId, cleanup))
            return Fail(error, "upgrade-staging-failed",
                        (publishError.empty() ? std::string("cannot move installed package aside") : publishError) +
                            "; recovery: " + cleanup.message);
        return Fail(error, "upgrade-publish-failed",
                    publishError.empty() ? "cannot move installed package aside" : publishError);
    }
    if (!MoveFileExW(staging.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH)) {
        const std::string publishError = "cannot publish staged upgrade";
        if (!MoveFileExW(oldPath.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH))
            return Fail(error, "upgrade-rollback-failed",
                        publishError + "; original package remains in rollback directory");
        PackageError cleanup;
        if (!RecoverUpgradeMarker(pluginsRoot_, stagingRoot, marker.pluginId, cleanup))
            return Fail(error, "upgrade-cleanup-failed",
                        publishError + "; recovery: " + cleanup.message);
        return Fail(error, "upgrade-publish-failed", publishError);
    }

    out.status = "upgraded";
    out.pluginId = marker.pluginId;
    out.version = marker.newVersion;
    out.previousVersion = marker.oldVersion;
    out.packageDir = target;
    if (!RemoveTreeNoFollow(oldPath)) {
        out.warnings.push_back("old package cleanup is incomplete; retained for safe recovery");
        return true;
    }
    if (!DeleteFileW(markerPath.c_str()) &&
        GetFileAttributesW(markerPath.c_str()) != INVALID_FILE_ATTRIBUTES) {
        out.warnings.push_back("upgrade completed but marker cleanup is incomplete");
    }
    return true;
}

bool PackageManager::Uninstall(const std::string& pluginId, const BootBroker* broker,
                               PackageUninstallResult& out, PackageError& error) {
    out = PackageUninstallResult();
    out.pluginId = pluginId;
    error = PackageError();
    if (!SafePluginId(pluginId))
        return Fail(error, "invalid-plugin-id", "plugin id cannot be used as a package directory");
    if (broker != nullptr) {
        BootBrokerError brokerError;
        if (!broker->Healthy(&brokerError))
            return Fail(error, "broker-unavailable",
                        "boot broker state is unavailable: " + brokerError.message);
        BootLease active;
        if (broker->ActiveLease(active) && active.pluginOwned && active.pluginId == pluginId)
            return Fail(error, "plugin-busy", "plugin has an active or ready boot lease");
    }
    if (pluginsRoot_.empty())
        return Fail(error, "invalid-plugin-path", "plugin root is empty");
    const DWORD rootAttrs = GetFileAttributesW(pluginsRoot_.c_str());
    if (rootAttrs == INVALID_FILE_ATTRIBUTES) {
        if (MissingPath(GetLastError()))
            return Fail(error, "not-installed", "plugin is not installed");
        return Fail(error, "invalid-plugin-path", "cannot inspect plugin root");
    }
    if ((rootAttrs & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (rootAttrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        return Fail(error, "invalid-plugin-path", "plugin root is not a plain directory");

    if (!RecoverUpgradeMarker(pluginsRoot_, JoinPath(pluginsRoot_, L".staging"),
                              pluginId, error)) return false;
    const std::wstring target = JoinPath(pluginsRoot_, AsciiWide(pluginId));
    const DWORD targetAttrs = GetFileAttributesW(target.c_str());
    if (targetAttrs == INVALID_FILE_ATTRIBUTES) {
        if (MissingPath(GetLastError()))
            return Fail(error, "not-installed", "plugin is not installed");
        return Fail(error, "invalid-plugin-path", "cannot inspect plugin package path");
    }
    if ((targetAttrs & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (targetAttrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        return Fail(error, "invalid-plugin-path", "plugin path is not a plain package directory");

    std::vector<TreeEntry> entries;
    if (!CollectTree(target, entries, error)) {
        error.code = "invalid-plugin-path";
        return false;
    }
    if (!RemoveTreeNoFollow(target)) {
        if (GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES)
            return Fail(error, "uninstall-failed", "cannot remove plugin package directory");
    }
    if (GetFileAttributesW(target.c_str()) != INVALID_FILE_ATTRIBUTES)
        return Fail(error, "uninstall-failed", "plugin package directory still exists after removal");

    out.status = "uninstalled";
    out.pluginDataPreserved = true;
    return true;
}

bool PackageManager::ListInstalled(std::vector<PluginRecord>& out,
                                   std::string& error) const {
    return DiscoverPlugins(pluginsRoot_, hostApi_, out, error);
}

bool PackageManager::VerifyInstalled(const std::string& pluginId, PluginRecord& out,
                                     PackageError& error) const {
    out = PluginRecord();
    error = PackageError();
    if (!SafePluginId(pluginId))
        return Fail(error, "invalid-plugin-id", "plugin id cannot be used as a package directory");
    if (pluginsRoot_.empty())
        return Fail(error, "invalid-plugin-path", "plugin root is empty");
    const std::wstring packageDir = JoinPath(pluginsRoot_, AsciiWide(pluginId));
    std::string inspectError;
    if (!InspectPluginPackage(packageDir, hostApi_, out, inspectError))
        return Fail(error, "package-invalid", inspectError);
    if (!out.manifestValid)
        return Fail(error, "package-invalid", JoinReasons(out.reasons));
    if (out.manifest.id != pluginId)
        return Fail(error, "package-invalid",
                    "installed manifest id differs from the requested plugin id");
    if (!VerifySignature(verifier_, out, error)) return false;
    out.signatureVerified = true;
    out.launchable = true;
    out.launchState = "verified";
    bool disabled = false;
    if (!ReadDisabledState(pluginsRoot_, pluginId, disabled, error)) return false;
    if (disabled) {
        out.launchable = false;
        out.launchState = "disabled";
        return Fail(error, "plugin-disabled", "plugin is disabled by the host");
    }
    return true;
}

bool PackageManager::RecoverPendingUpgrades(PackageError& error,
                                            const BootBroker* broker) {
    error = PackageError();
    if (pluginsRoot_.empty())
        return Fail(error, "install-root-invalid", "plugin root is empty");
    const DWORD rootAttrs = GetFileAttributesW(pluginsRoot_.c_str());
    if (rootAttrs == INVALID_FILE_ATTRIBUTES) {
        if (MissingPath(GetLastError())) return true;
        return Fail(error, "install-root-invalid", "cannot inspect plugin root");
    }
    if ((rootAttrs & FILE_ATTRIBUTE_DIRECTORY) == 0 ||
        (rootAttrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        return Fail(error, "install-root-invalid", "plugin root is not a plain directory");
    const std::wstring stagingRoot = JoinPath(pluginsRoot_, L".staging");
    bool stagingExists = false;
    if (!PathDirectoryState(stagingRoot, stagingExists, error, "upgrade-recovery-invalid"))
        return false;
    if (!stagingExists) return true;
    if (broker != nullptr) {
        BootBrokerError brokerError;
        if (!broker->Healthy(&brokerError))
            return Fail(error, "broker-unavailable",
                        "boot broker state is unavailable: " + brokerError.message);
    }

    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW(JoinPath(stagingRoot, L"upgrade-*.json").c_str(), &data);
    std::vector<std::string> pluginIds;
    if (find != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring name = data.cFileName;
            const std::wstring prefix = L"upgrade-";
            const std::wstring suffix = L".json";
            if (name.size() <= prefix.size() + suffix.size() ||
                name.compare(0, prefix.size(), prefix) != 0 ||
                name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0)
                continue;
            if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
                (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                FindClose(find);
                return Fail(error, "upgrade-marker-invalid",
                            "upgrade marker is not a plain file");
            }
            const std::wstring idWide = name.substr(prefix.size(),
                name.size() - prefix.size() - suffix.size());
            std::string id;
            bool ascii = true;
            for (wchar_t c : idWide) {
                if (c <= 0 || c > 0x7f) { ascii = false; break; }
                id.push_back(static_cast<char>(c));
            }
            if (!ascii || !SafePluginId(id)) continue;
            pluginIds.push_back(id);
        } while (FindNextFileW(find, &data));
        const DWORD enumError = GetLastError();
        FindClose(find);
        if (enumError != ERROR_NO_MORE_FILES)
            return Fail(error, "upgrade-recovery-invalid",
                        "cannot enumerate pending upgrade markers");
    } else if (!MissingPath(GetLastError())) {
        return Fail(error, "upgrade-recovery-invalid",
                    "cannot inspect pending upgrade markers");
    }
    std::sort(pluginIds.begin(), pluginIds.end());
    pluginIds.erase(std::unique(pluginIds.begin(), pluginIds.end()), pluginIds.end());
    for (const std::string& id : pluginIds) {
        if (broker != nullptr) {
            BootLease active;
            if (broker->ActiveLease(active) && active.pluginOwned && active.pluginId == id)
                return Fail(error, "plugin-busy",
                            "pending upgrade belongs to a plugin with an active boot lease");
        }
        if (!RecoverUpgradeMarker(pluginsRoot_, stagingRoot, id, error)) return false;
    }
    return true;
}

bool PackageManager::SetEnabled(const std::string& pluginId, bool enabled,
                                const BootBroker* broker, PackageEnableResult& out,
                                PackageError& error) {
    out = PackageEnableResult();
    out.pluginId = pluginId;
    error = PackageError();
    if (!SafePluginId(pluginId))
        return Fail(error, "invalid-plugin-id", "plugin id cannot be used as a package directory");
    if (pluginsRoot_.empty())
        return Fail(error, "invalid-plugin-path", "plugin root is empty");
    if (broker != nullptr) {
        BootBrokerError brokerError;
        if (!broker->Healthy(&brokerError))
            return Fail(error, "broker-unavailable",
                        "boot broker state is unavailable: " + brokerError.message);
        BootLease active;
        if (broker->ActiveLease(active) && active.pluginOwned && active.pluginId == pluginId)
            return Fail(error, "plugin-busy", "plugin has an active or ready boot lease");
    }
    bool installed = false;
    if (!PathDirectoryState(JoinPath(pluginsRoot_, AsciiWide(pluginId)), installed,
                            error, "invalid-plugin-path"))
        return false;
    if (!installed)
        return Fail(error, "not-installed", "plugin is not installed");

    bool disabled = false;
    if (!ReadDisabledState(pluginsRoot_, pluginId, disabled, error)) return false;
    if (enabled == !disabled) {
        out.status = enabled ? "already-enabled" : "already-disabled";
        out.enabled = enabled;
        return true;
    }
    const std::wstring disabledRoot = JoinPath(pluginsRoot_, L".disabled");
    const std::wstring marker = DisabledMarkerPath(pluginsRoot_, pluginId);
    if (!enabled) {
        if (!EnsurePlainDirectory(disabledRoot, "plugin-state-invalid", error)) return false;
        HANDLE file = CreateFileW(marker.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                  FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE)
            return Fail(error, "plugin-state-write-failed",
                        "cannot create disabled marker, error=" +
                            std::to_string(GetLastError()));
        static const char kDisabled[] = "disabled\r\n";
        DWORD wrote = 0;
        const bool ok = WriteFile(file, kDisabled, sizeof(kDisabled) - 1, &wrote, nullptr) &&
                        wrote == sizeof(kDisabled) - 1 && FlushFileBuffers(file);
        CloseHandle(file);
        if (!ok) {
            DeleteFileW(marker.c_str());
            return Fail(error, "plugin-state-write-failed", "cannot flush disabled marker");
        }
        out.status = "disabled";
        out.enabled = false;
        return true;
    }

    if (!DeleteFileW(marker.c_str()) &&
        GetFileAttributesW(marker.c_str()) != INVALID_FILE_ATTRIBUTES)
        return Fail(error, "plugin-state-write-failed", "cannot remove disabled marker");
    RemoveDirectoryW(disabledRoot.c_str());
    out.status = "enabled";
    out.enabled = true;
    return true;
}

}  // namespace seedrecover::plugin
