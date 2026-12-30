#pragma once
#include <string>
#include <vector>

namespace seedrecover::plugin {

struct Payload {
    std::string id;
    std::string path;
    std::string sha256;
};

struct Command {
    std::string id;
    std::string titleZh;
    std::string titleEn;
    std::string mode;
    std::string risk;
    // Optional for read-only commands. A write command that asks the host to
    // arm a next-boot action must name exactly one signed boot payload here;
    // selecting the first payload implicitly would make upgrades ambiguous.
    std::string payloadId;
    bool requiresElevation = false;
    bool requiresReboot = false;
};

struct Manifest {
    std::string schema;
    std::string id;
    std::string publisher;
    std::string version;
    std::string hostApiMin;
    std::string hostApiMaxExclusive;
    std::vector<std::string> os;
    std::vector<std::string> arch;
    std::vector<std::string> roles;
    std::vector<std::string> capabilities;
    std::string entryKind;
    std::string entryPath;
    std::string entrySha256;
    std::string protocol;
    std::string dataRoot;
    std::string dataUninstall;
    bool hasBoot = false;
    std::string bootJobSchema;
    std::vector<Payload> payloads;
    std::vector<Command> commands;
};

bool ParseManifest(const std::string& json, Manifest& out, std::string& error);
bool LoadManifestFile(const std::wstring& path, Manifest& out, std::string& error);
bool HostApiCompatible(const std::string& min, const std::string& maxExclusive,
                       const std::string& hostApi);

}  // namespace seedrecover::plugin
