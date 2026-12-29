#pragma once
#include "EmbeddedExtensionPackage.h"
#include "../files/LockedPath.h"
#include "../image/ApprovedImports.h"
#include "../trust/SignatureVerifier.h"
#include "../../mods/manifest/MetadataFile.h"
#include <cstring>

namespace wrg::extensions {
class SignedModDll final {
public:
    static void Verify(const LockedPath& image, const std::wstring& filename) {
        const auto bytes = image.Read(ExtensionContract::MAX_PACKAGE_BYTES);
        const EmbeddedExtensionPackage package(bytes);
        SignatureVerifier::Verify(package.Manifest(), package.Signature());
        const auto digest = Sha256::Digest(package.Image());
        const std::string expected = "WRG-MOD-DLL/1\nfile=" + wrg::mods::MetadataFile::Utf8(filename.c_str())
            + "\narch=x86\ndll_sha256=" + Sha256::Hex(digest)
            + "\nkey_id=" + ExtensionTrustKey::KEY_ID + "\n";
        const auto manifest = package.Manifest();
        if (manifest.size() != expected.size() || std::memcmp(manifest.data(), expected.data(), expected.size())) {
            throw std::runtime_error("Mod DLL filename or image differs from the signed manifest");
        }
        const PeImage executable(package.Image());
        ApprovedImports::Require(executable);
    }

private:
    SignedModDll() = delete;
};
}
