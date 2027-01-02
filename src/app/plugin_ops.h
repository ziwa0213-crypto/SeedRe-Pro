#pragma once

#include <string>
#include <vector>

namespace seedrecover {

struct PluginHostPaths {
    std::wstring pluginsRoot;
    std::wstring trustFile;
    std::wstring brokerStateFile;
};

// Machine-owned production locations below the single product root. Executable
// plugins and signer trust stay beside the application instead of being split
// into Program Files/ProgramData trees.
bool DefaultPluginHostPaths(PluginHostPaths& out, std::string& error);

// Accepts one SHA-256 signer fingerprint per line; blank lines and '#'
// comments are ignored. The file must be a bounded plain file. A missing file
// is reported through exists=false; malformed content is always an error.
bool LoadPluginTrustPins(const std::wstring& path,
                         std::vector<std::string>& pins, bool& exists,
                         std::string& error);

// Reconciles the machine Boot Broker journal, then refuses a new boot-arming
// core operation while any active lease remains. A missing journal is normal
// and returns true. This is the core-to-plugin mutual-exclusion gate; it runs
// before target writes and before any new boot entry is armed.
bool EnsureNoActivePluginBootLease(std::string& detail);
bool EnsureNoActivePluginBootLeaseAt(const std::wstring& stateFile,
                                     std::string& detail);

}  // namespace seedrecover
