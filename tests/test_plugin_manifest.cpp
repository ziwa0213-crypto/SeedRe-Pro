#include "tiny_test.h"
#include "plugin/plugin_manifest.h"

#include <string>

using seedrecover::plugin::Manifest;

namespace {

std::string GoodManifest() {
    return std::string(
        "{\"schema\":\"seedre-plugin-manifest-1\",\"id\":\"org.seedre.point-restore\","
        "\"display_name\":{\"zh-CN\":\"秒还原\"},\"publisher\":\"SeedRecover\","
        "\"version\":\"0.1.0\",\"host_api\":{\"min\":\"1.0.0\",\"max_exclusive\":\"2.0.0\"},"
        "\"platform\":{\"os\":[\"win10\"],\"arch\":[\"x64\"]},"
        "\"roles\":[\"feature\",\"boot-provider\"],"
        "\"entry\":{\"kind\":\"process\",\"path\":\"bin/host.exe\",\"sha256\":\"" + std::string(64, 'a') +
        "\",\"protocol\":\"seedre-plugin-ipc-1\"},"
        "\"capabilities\":[\"ui.commands\",\"boot.request\"],"
        "\"data\":{\"root\":\"point-restore\",\"uninstall\":\"preserve\"},"
        "\"boot\":{\"job_schema\":\"point-job-1\",\"payloads\":[{\"id\":\"offline\",\"path\":\"offline/initrd.gz\",\"sha256\":\"" +
        std::string(64, 'b') + "\"}]},"
        "\"commands\":[{\"id\":\"list\",\"title\":{\"zh-CN\":\"列表\",\"en-US\":\"List\"},\"mode\":\"read\",\"risk\":\"none\","
        "\"requires_elevation\":false,\"requires_reboot\":false}]}");
}

}  // namespace

TEST(plugin_manifest_parses_valid_v1)
{
    Manifest manifest;
    std::string error;
    CHECK(seedrecover::plugin::ParseManifest(GoodManifest(), manifest, error));
    CHECK_EQ(manifest.id, std::string("org.seedre.point-restore"));
    CHECK_EQ(manifest.hostApiMin, std::string("1.0.0"));
    CHECK_EQ(manifest.hostApiMaxExclusive, std::string("2.0.0"));
    CHECK(manifest.hasBoot);
    CHECK_EQ(manifest.payloads.size(), size_t(1));
    CHECK_EQ(manifest.payloads[0].id, std::string("offline"));
    CHECK_EQ(manifest.commands.size(), size_t(1));
    CHECK_EQ(manifest.commands[0].titleZh, std::string("列表"));
    CHECK_EQ(manifest.commands[0].titleEn, std::string("List"));
    CHECK(!manifest.commands[0].requiresReboot);
}

TEST(plugin_manifest_rejects_path_escape_and_boot_gap)
{
    Manifest manifest;
    std::string error;
    std::string bad = GoodManifest();
    const std::string original = "bin/host.exe";
    const size_t at = bad.find(original);
    CHECK(at != std::string::npos);
    bad.replace(at, original.size(), "../host.exe");
    CHECK(!seedrecover::plugin::ParseManifest(bad, manifest, error));

    bad = GoodManifest();
    const std::string capability = "\"boot.request\"";
    const size_t cap = bad.find(capability);
    CHECK(cap != std::string::npos);
    bad.replace(cap, capability.size(), "\"ui.commands\"");
    CHECK(!seedrecover::plugin::ParseManifest(bad, manifest, error));
}

TEST(plugin_manifest_rejects_bad_hash_and_api_range)
{
    Manifest manifest;
    std::string error;
    std::string bad = GoodManifest();
    const size_t hash = bad.find(std::string(64, 'a'));
    CHECK(hash != std::string::npos);
    bad.replace(hash, 64, std::string(63, 'a') + "Z");
    CHECK(!seedrecover::plugin::ParseManifest(bad, manifest, error));

    bad = GoodManifest();
    bad.replace(bad.find("1.0.0"), 5, "2.0.0");
    CHECK(!seedrecover::plugin::ParseManifest(bad, manifest, error));
}

TEST(plugin_manifest_binds_boot_write_commands_to_one_payload)
{
    const std::string writeCommand =
        ",{\"id\":\"save\",\"title\":{\"zh-CN\":\"保存\"},"
        "\"mode\":\"write\",\"risk\":\"high\",\"payload_id\":\"offline\","
        "\"requires_elevation\":true,\"requires_reboot\":true}";
    std::string source = GoodManifest();
    const size_t close = source.rfind("]}");
    CHECK(close != std::string::npos);
    source.insert(close, writeCommand);
    Manifest manifest;
    std::string error;
    CHECK(seedrecover::plugin::ParseManifest(source, manifest, error));
    CHECK_EQ(manifest.commands.back().payloadId, std::string("offline"));

    std::string bad = source;
    const size_t payload = bad.find("\"payload_id\":\"offline\"");
    CHECK(payload != std::string::npos);
    bad.replace(payload, std::string("\"payload_id\":\"offline\"").size(),
                "\"payload_id\":\"missing\"");
    CHECK(!seedrecover::plugin::ParseManifest(bad, manifest, error));

    bad = source;
    const size_t bound = bad.find(",\"payload_id\":\"offline\"");
    CHECK(bound != std::string::npos);
    bad.erase(bound, std::string(",\"payload_id\":\"offline\"").size());
    CHECK(!seedrecover::plugin::ParseManifest(bad, manifest, error));
}
