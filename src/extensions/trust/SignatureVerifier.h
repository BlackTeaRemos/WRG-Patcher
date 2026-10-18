#pragma once
#include "ExtensionTrustKey.h"
#include "Sha256.h"

class SignatureVerifier {
public:
    static void Verify(std::span<const std::uint8_t> manifest, std::span<const std::uint8_t> signature) {
        if (signature.size() != 64) {
            throw std::runtime_error("Extension signature must be a P-256 signature");
        }
        auto digest = Sha256::Digest(manifest);
        CngAlgorithm algorithm(BCRYPT_ECDSA_P256_ALGORITHM);
        BCRYPT_KEY_HANDLE publicKey = nullptr;
        if (BCryptImportKeyPair(algorithm.Handle(), nullptr, BCRYPT_ECCPUBLIC_BLOB, &publicKey,
            const_cast<PUCHAR>(ExtensionTrustKey::PUBLIC_BLOB.data()),
            static_cast<ULONG>(ExtensionTrustKey::PUBLIC_BLOB.size()), 0) < 0) {
            throw std::runtime_error("Cannot import the pinned extension verification key");
        }
        const NTSTATUS result = BCryptVerifySignature(publicKey, nullptr, digest.data(),
            static_cast<ULONG>(digest.size()), const_cast<PUCHAR>(signature.data()),
            static_cast<ULONG>(signature.size()), 0);
        BCryptDestroyKey(publicKey);
        if (result < 0) {
            throw std::runtime_error("Extension signature is not approved");
        }
    }

private:
    SignatureVerifier() = delete;
};
