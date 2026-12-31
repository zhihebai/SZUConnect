#include "update_signature.hpp"

#include <windows.h>
#include <bcrypt.h>
#include <array>

namespace szu::app {
namespace {

// BCRYPT_ECCPUBLIC_BLOB, P-256. The signing key stays outside the source tree.
constexpr std::string_view public_key =
    "45435331200000005174814A16804E126F282453D33A53649878AB1E907B3A111A9DCE7D"
    "E7FECA803335DB79C0AFCD7251B5F149D7B35A5C7DB7454B4A96256968A256070D30C180";

int nibble(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

template<std::size_t N>
bool decode(std::string_view text, std::array<UCHAR, N>& bytes) {
    if (text.size() != 2 * N) return false;
    for (std::size_t i = 0; i < N; ++i) {
        const int a = nibble(text[2 * i]), b = nibble(text[2 * i + 1]);
        if (a < 0 || b < 0) return false;
        bytes[i] = static_cast<UCHAR>(16 * a + b);
    }
    return true;
}

}  // namespace

bool verify_update_signature(const std::string& version, const std::string& digest,
                             std::uint64_t size, std::string_view signature) {
    if (version.empty() || version.size() > 17 || version.find_first_not_of("0123456789.") != version.npos ||
        digest.size() != 64 || digest.find_first_not_of("0123456789abcdef") != digest.npos || size == 0) return false;
    if (signature.ends_with('\n')) signature.remove_suffix(1);
    std::array<UCHAR, 64> sig{};
    std::array<UCHAR, 72> key{};
    if (!decode(signature, sig) || !decode(public_key, key)) return false;
    auto message = "SZUConnect-Windows-x64-v1\n" + version + "\n" + std::to_string(size) + "\n" + digest + "\n";
    std::array<UCHAR, 32> hash{};
    if (!BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0,
            reinterpret_cast<PUCHAR>(message.data()), static_cast<ULONG>(message.size()),
            hash.data(), static_cast<ULONG>(hash.size())))) return false;
    BCRYPT_KEY_HANDLE handle{};
    if (!BCRYPT_SUCCESS(BCryptImportKeyPair(BCRYPT_ECDSA_P256_ALG_HANDLE, nullptr, BCRYPT_ECCPUBLIC_BLOB,
            &handle, key.data(), static_cast<ULONG>(key.size()), 0))) return false;
    const auto status = BCryptVerifySignature(handle, nullptr, hash.data(), static_cast<ULONG>(hash.size()),
                                             sig.data(), static_cast<ULONG>(sig.size()), 0);
    BCryptDestroyKey(handle);
    return BCRYPT_SUCCESS(status);
}

}  // namespace szu::app
