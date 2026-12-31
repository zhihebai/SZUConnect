#pragma once

#include <cstdint>
#include <string>

#include "szu/engine.hpp"

#ifdef SZU_UPDATE_INSTALL_TESTING
#include <filesystem>
#include <functional>
#include <string_view>
#include "szu/win/release_http.hpp"
#endif

namespace szu::app {

// True means the verified installer process started. It owns the normal
// save/quit negotiation, installation transaction and rollback.
bool download_and_install(const std::string& version, const std::string& digest,
                          std::uint64_t size, const CancelToken& cancel);

// Called on the regular update worker after a previous installer has exited.
void cleanup_update_downloads() noexcept;

#ifdef SZU_UPDATE_INSTALL_TESTING
namespace update_install_testing {
struct Hooks {
    std::filesystem::path parent;
    std::function<win::ReleaseResponse(const win::HttpRequest&, const CancelToken&)> get;
    std::function<bool(const std::string&, const std::string&, std::uint64_t, std::string_view)> verify;
    std::function<void(const std::filesystem::path&)> after_write;
    std::function<bool(const std::filesystem::path&)> launch;
};
bool run(const Hooks&, const std::string& version, const std::string& digest,
         std::uint64_t size, const CancelToken& cancel);
void cleanup(const std::filesystem::path& parent);
}  // namespace update_install_testing
#endif

}  // namespace szu::app
