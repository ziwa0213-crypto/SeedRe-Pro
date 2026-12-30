#include "package_signature.h"

#include "../common/pathutil.h"

#include <windows.h>
#include <bcrypt.h>
#include <wincrypt.h>

#include <algorithm>
#include <cctype>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace seedrecover::plugin {
namespace {

constexpr DWORD kMaxSignatureMember = 1024 * 1024;

struct FileHandle {
    HANDLE value = INVALID_HANDLE_VALUE;
    ~FileHandle() {
        if (value != INVALID_HANDLE_VALUE) CloseHandle(value);
    }
};

struct CertificateContext {
    PCCERT_CONTEXT value = nullptr;
    ~CertificateContext() {
        if (value) CertFreeCertificateContext(value);
    }
};

bool Fail(PackageError& error, const char* code, std::string message) {
    error.code = code;
    error.message = std::move(message);
    return false;
}

std::string LowerAscii(std::string text) {
    for (char& c : text)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

bool ValidSha256Pin(const std::string& value) {
    if (value.size() != 64) return false;
    return std::all_of(value.begin(), value.end(), [](unsigned char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
               (c >= 'A' && c <= 'F');
    });
}

bool ReadPlainFile(const std::wstring& path, std::vector<unsigned char>& out,
                   PackageError& error, const char* label) {
    out.clear();
    FileHandle file;
    file.value = CreateFileW(path.c_str(), GENERIC_READ,
                             FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                             OPEN_EXISTING,
                             FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN,
                             nullptr);
    if (file.value == INVALID_HANDLE_VALUE)
        return Fail(error, "signature-not-verified",
                    std::string(label) + " cannot be opened");
    FILE_ATTRIBUTE_TAG_INFO attributes{};
    if (!GetFileInformationByHandleEx(file.value, FileAttributeTagInfo, &attributes,
                                      sizeof(attributes)) ||
        (attributes.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
        (attributes.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
        return Fail(error, "signature-not-verified",
                    std::string(label) + " is not a plain file");
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.value, &size) || size.QuadPart <= 0 ||
        size.QuadPart > static_cast<LONGLONG>(kMaxSignatureMember))
        return Fail(error, "signature-not-verified",
                    std::string(label) + " has an invalid size");
    out.resize(static_cast<size_t>(size.QuadPart));
    size_t at = 0;
    while (at < out.size()) {
        const DWORD want = static_cast<DWORD>(
            std::min<size_t>(out.size() - at, 1u << 20));
        DWORD got = 0;
        if (!ReadFile(file.value, out.data() + at, want, &got, nullptr) || got == 0)
            return Fail(error, "signature-not-verified",
                        std::string(label) + " cannot be read");
        at += got;
    }
    return true;
}

bool Sha256Hex(const unsigned char* bytes, size_t size, std::string& out) {
    out.clear();
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    unsigned char raw[32] = {};
    bool ok = BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM,
                                          nullptr, 0) == 0 &&
              BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) == 0 &&
              BCryptHashData(hash, const_cast<PUCHAR>(bytes),
                             static_cast<ULONG>(size), 0) == 0 &&
              BCryptFinishHash(hash, raw, sizeof(raw), 0) == 0;
    if (hash) BCryptDestroyHash(hash);
    if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
    if (!ok) return false;
    static const char kHex[] = "0123456789abcdef";
    out.reserve(64);
    for (const unsigned char byte : raw) {
        out.push_back(kHex[byte >> 4]);
        out.push_back(kHex[byte & 0x0f]);
    }
    return true;
}

bool HasCodeSigningEku(PCCERT_CONTEXT certificate) {
    DWORD size = 0;
    if (!CertGetEnhancedKeyUsage(certificate, 0, nullptr, &size) || size == 0)
        return false;
    std::vector<unsigned char> storage(size);
    auto* usage = reinterpret_cast<CERT_ENHKEY_USAGE*>(storage.data());
    if (!CertGetEnhancedKeyUsage(certificate, 0, usage, &size) ||
        usage->cUsageIdentifier == 0)
        return false;
    for (DWORD i = 0; i < usage->cUsageIdentifier; ++i) {
        const char* oid = usage->rgpszUsageIdentifier[i];
        if (oid && lstrcmpiA(oid, szOID_PKIX_KP_CODE_SIGNING) == 0) return true;
    }
    return false;
}

}  // namespace

bool VerifyPluginPackageSignature(const PluginRecord& record,
                                  const std::vector<std::string>& trustedSignerSha256,
                                  PackageError& error) {
    error = PackageError();
    if (trustedSignerSha256.empty())
        return Fail(error, "signature-policy-missing",
                    "no trusted plugin signing certificate is configured");
    std::vector<std::string> pins;
    pins.reserve(trustedSignerSha256.size());
    for (const auto& pin : trustedSignerSha256) {
        if (!ValidSha256Pin(pin))
            return Fail(error, "signature-policy-invalid",
                        "trusted signer SHA-256 pin is invalid");
        pins.push_back(LowerAscii(pin));
    }
    if (record.packageDir.empty())
        return Fail(error, "signature-not-verified", "plugin package directory is empty");

    std::vector<unsigned char> manifest;
    std::vector<unsigned char> signature;
    if (!ReadPlainFile(JoinPath(record.packageDir, L"manifest.json"), manifest,
                       error, "manifest.json") ||
        !ReadPlainFile(JoinPath(record.packageDir, L"manifest.sig"), signature,
                       error, "manifest.sig"))
        return false;

    std::string packageDigest;
    if (!ComputePluginPackageContentSha256(record.packageDir, packageDigest, error))
        return false;
    static const char kEnvelopeDomain[] = "seedre-plugin-package-v1";
    std::vector<unsigned char> signedContent;
    signedContent.reserve(sizeof(kEnvelopeDomain) + manifest.size() + 1 +
                          packageDigest.size());
    signedContent.insert(signedContent.end(), kEnvelopeDomain,
                         kEnvelopeDomain + sizeof(kEnvelopeDomain) - 1);
    signedContent.push_back(0);
    signedContent.insert(signedContent.end(), manifest.begin(), manifest.end());
    signedContent.push_back(0);
    signedContent.insert(signedContent.end(), packageDigest.begin(),
                         packageDigest.end());

    CRYPT_VERIFY_MESSAGE_PARA verify{};
    verify.cbSize = sizeof(verify);
    verify.dwMsgAndCertEncodingType = X509_ASN_ENCODING | PKCS_7_ASN_ENCODING;
    const BYTE* content[1] = {signedContent.data()};
    DWORD contentSize[1] = {static_cast<DWORD>(signedContent.size())};
    CertificateContext signer;
    if (!CryptVerifyDetachedMessageSignature(&verify, 0, signature.data(),
                                             static_cast<DWORD>(signature.size()),
                                             1, content, contentSize,
                                             &signer.value)) {
        const DWORD code = GetLastError();
        return Fail(error, "signature-not-verified",
                    "detached CMS signature verification failed, error=" +
                        std::to_string(code));
    }
    if (!signer.value)
        return Fail(error, "signature-not-verified", "CMS signature has no signer certificate");
    if (!HasCodeSigningEku(signer.value))
        return Fail(error, "signature-policy-rejected",
                    "signer certificate lacks the code-signing EKU");
    if (CertVerifyTimeValidity(nullptr, signer.value->pCertInfo) != 0)
        return Fail(error, "signature-policy-rejected",
                    "signer certificate is outside its validity period");

    std::string fingerprint;
    if (!Sha256Hex(signer.value->pbCertEncoded, signer.value->cbCertEncoded,
                   fingerprint))
        return Fail(error, "signature-verify-failed",
                    "cannot calculate signer certificate SHA-256");
    if (std::find(pins.begin(), pins.end(), fingerprint) == pins.end())
        return Fail(error, "signature-untrusted",
                    "signer certificate SHA-256 is not trusted");
    return true;
}

PackageSignatureVerifier MakePluginPackageSignatureVerifier(
    std::vector<std::string> trustedSignerSha256) {
    return [pins = std::move(trustedSignerSha256)](
               const PluginRecord& record, PackageError& error) {
        return VerifyPluginPackageSignature(record, pins, error);
    };
}

}  // namespace seedrecover::plugin
