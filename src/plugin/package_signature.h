#pragma once

#include "package_manager.h"

#include <string>
#include <vector>

namespace seedrecover::plugin {

// Verifies manifest.sig as a detached CMS/PKCS#7 signature over this exact
// envelope: ASCII "seedre-plugin-package-v1" + NUL + raw manifest.json +
// NUL + the 64-byte lowercase tree digest defined by
// ComputePluginPackageContentSha256 (excluding manifest.sig itself).
// The signer certificate must be valid, carry the
// code-signing EKU, and match one of the explicit SHA-256 pins supplied by
// the host. An empty pin list means "trust nothing" and is always rejected.
bool VerifyPluginPackageSignature(const PluginRecord& record,
                                  const std::vector<std::string>& trustedSignerSha256,
                                  PackageError& error);

PackageSignatureVerifier MakePluginPackageSignatureVerifier(
    std::vector<std::string> trustedSignerSha256);

}  // namespace seedrecover::plugin
