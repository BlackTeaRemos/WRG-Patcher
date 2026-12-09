#pragma once
#include "SignedManifest.h"
#include "EmbeddedExtensionPackage.h"
#include "../files/LockedPath.h"
#include "../trust/SignatureVerifier.h"
#include "../image/RequiredExports.h"
#include "../image/ApprovedImports.h"
#include <algorithm>
#include <string_view>

class VerifiedExtension {
public:
    explicit VerifiedExtension(const LockedPath& directory)
        : _image(directory.FinalPath() + L"\\" + ExtensionContract::DLL_FILE, false) {
        _image.RequireInside(directory);
        const auto packageBytes = _image.Read(ExtensionContract::MAX_PACKAGE_BYTES);
        const EmbeddedExtensionPackage package(packageBytes);
        SignatureVerifier::Verify(package.Manifest(), package.Signature());
        _description = SignedManifest::Parse(package.Manifest());
        const auto imageBytes = package.Image();
        if (imageBytes.size() != _description.imageSize
            || Sha256::Hex(Sha256::Digest(imageBytes)) != _description.imageHash) {
            throw std::runtime_error("Extension image differs from its signed manifest");
        }
        PeImage image(imageBytes);
        RequiredExports::Require(image);
        ApprovedImports::Require(image);
        const std::string releaseIdentity = "BLACKTEAREMOS_RELEASE:" + _description.version + ":END";
        if (std::search(imageBytes.begin(), imageBytes.end(), releaseIdentity.begin(), releaseIdentity.end())
            == imageBytes.end()) {
            throw std::runtime_error("Extension compiled release differs from its signed manifest");
        }
        const std::string_view diagnosticMarker = "BLACKTEAREMOS_DIAGNOSTIC_BUILD";
        if (std::search(imageBytes.begin(), imageBytes.end(), diagnosticMarker.begin(), diagnosticMarker.end())
            != imageBytes.end()) {
            throw std::runtime_error("Diagnostic extension builds are not production packages");
        }
    }
    const SignedManifest& Description() const {
        return _description;
    }
    const LockedPath& Image() const {
        return _image;
    }

private:
    LockedPath _image;
    SignedManifest _description;
};
