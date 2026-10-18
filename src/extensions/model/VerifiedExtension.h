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
    VerifiedExtension(const LockedPath& directory, const std::string& gameHash)
        : _image(directory.FinalPath() + L"\\" + ExtensionContract::DLL_FILE, false) {
        _image.RequireInside(directory);
        const auto packageBytes = _image.Read(ExtensionContract::MAX_PACKAGE_BYTES);
        const EmbeddedExtensionPackage package(packageBytes);
        SignatureVerifier::Verify(package.Manifest(), package.Signature());
        _description = SignedManifest::Parse(package.Manifest());
        if (_description.gameHash != gameHash) {
            throw std::runtime_error("Approved extension does not support this game executable");
        }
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
        for (const std::string_view marker : {std::string_view("BLACKTEAREMOS_EXTENSIONS:2:131545"),
            std::string_view("aircraft-propellers-v1")}) {
            if (std::search(imageBytes.begin(), imageBytes.end(), marker.begin(), marker.end()) == imageBytes.end()) {
                throw std::runtime_error("Approved extension lacks the supported runtime contract");
            }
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
