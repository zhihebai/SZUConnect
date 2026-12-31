#include "update_signature.hpp"

#include <fstream>
#include <iostream>
#include <iterator>

int main(int argc, char** argv) {
    using szu::app::verify_update_signature;
    if (argc == 5) {
        std::ifstream file(argv[4], std::ios::binary);
        const std::string sig{std::istreambuf_iterator<char>(file), {}};
        return verify_update_signature(argv[1], argv[2], std::stoull(argv[3]), sig) ? 0 : 1;
    }
    const std::string digest = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    const std::string sig = "309A31EEE4D3B328E5C8E7B137BCF5AEDEC609E49E5227F6AFE2B7A2367883AF"
                            "481A5BB707208BF0D254054CC67CB48F6AA2F3520FC61114652DC05A43C2AD7B";
    if (!verify_update_signature("0.0.0", digest, 42, sig) ||
        !verify_update_signature("0.0.0", digest, 42, sig + "\n") ||
        verify_update_signature("0.0.1", digest, 42, sig) ||
        verify_update_signature("0.0.0", digest, 43, sig) ||
        verify_update_signature("0.0.0", "1" + digest.substr(1), 42, sig) ||
        verify_update_signature("0.0.0", digest, 42, sig + "\n\n") ||
        verify_update_signature("0.0.0", digest, 42, sig.substr(1)) ||
        verify_update_signature("0.0.0", digest, 42, std::string(128, '0')) ||
        verify_update_signature("0.0.0", digest, 42, std::string(128, 'z'))) return 1;
    std::cout << "Update signature checks passed\n";
    return 0;
}
