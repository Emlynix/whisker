// ECDSA P-256 signature check through CNG (bcrypt.dll), for releases.
#include "platform/platform.hpp"

#include <windows.h>

#include <bcrypt.h>

#include <vector>

namespace platform::sign {

namespace {

constexpr size_t COORD_LEN = 32;
// NTSTATUS success (ntstatus.h is not part of windows.h).
constexpr NTSTATUS STATUS_SUCCESS_ = 0;

// Rust `u32::to_le_bytes`, appended.
void push_le(std::vector<uint8_t>& out, ULONG v) {
    for (int shift = 0; shift < 32; shift += 8) {
        out.push_back(static_cast<uint8_t>(v >> shift));
    }
}

} // namespace

// True when `sig` (r || s) signs `digest` (SHA-256) for `key` (x || y).
bool verify_p256(const std::array<uint8_t, 64>& key, const std::array<uint8_t, 32>& digest, const std::array<uint8_t, 64>& sig) {
    // Key blob: header, then x and y.
    const BCRYPT_ECCKEY_BLOB header = {BCRYPT_ECDSA_PUBLIC_P256_MAGIC, static_cast<ULONG>(COORD_LEN)};
    std::vector<uint8_t> blob;
    blob.reserve(sizeof(BCRYPT_ECCKEY_BLOB) + key.size());
    push_le(blob, header.dwMagic);
    push_le(blob, header.cbKey);
    blob.insert(blob.end(), key.begin(), key.end());

    BCRYPT_ALG_HANDLE alg = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0) != STATUS_SUCCESS_) {
        return false;
    }
    BCRYPT_KEY_HANDLE hkey = nullptr;
    const NTSTATUS imported = BCryptImportKeyPair(alg, nullptr, BCRYPT_ECCPUBLIC_BLOB, &hkey, blob.data(), static_cast<ULONG>(blob.size()), 0);
    // CNG takes the buffers as non-const; it does not write them.
    const bool ok = imported == STATUS_SUCCESS_ &&
                    BCryptVerifySignature(hkey, nullptr, const_cast<PUCHAR>(digest.data()), static_cast<ULONG>(digest.size()),
                                          const_cast<PUCHAR>(sig.data()), static_cast<ULONG>(sig.size()), 0) == STATUS_SUCCESS_;

    if (hkey != nullptr) {
        BCryptDestroyKey(hkey);
    }
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

} // namespace platform::sign
