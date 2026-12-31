#pragma once
#include <cstdint>
#include <string>
#include <string_view>

namespace szu::app {

bool verify_update_signature(const std::string& version, const std::string& digest,
                             std::uint64_t size, std::string_view signature);

}  // namespace szu::app
