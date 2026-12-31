// Offline only. The transport, signature decision and process launch are
// injected. File identity, ACLs, SHA-256 and Windows sharing are real.
#include "update_install.hpp"

#include <windows.h>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "szu/netmemory.hpp"
#include "update_signature.hpp"

namespace {

using namespace szu;
namespace test = szu::app::update_install_testing;
namespace fs = std::filesystem;

const std::string version = "1.2.3";
const std::string url = "https://github.com/zhihebai/SZUConnect/releases/download/v1.2.3/SZUConnect-1.2.3-win-x64.exe";
const std::string cdn = "https://release-assets.githubusercontent.com/github-production-release-asset/12345/1234-abcd?x=1";
const std::string data = std::string("test\0bytes", 10) + std::string(65536, 'x');
const std::string digest = sha256_hex(data);
const std::string signature(128, 'a');
unsigned checks{};

void expect(bool condition, std::string_view message) {
    ++checks;
    if (condition) return;
    std::cerr << "Failed " << message << ", Win32 " << GetLastError() << '\n';
    std::exit(1);
}

win::ReleaseResponse reply(int status, std::string body = {}, std::string location = {}) {
    win::ReleaseResponse r;
    r.status = status;
    r.body = std::move(body);
    r.location = std::move(location);
    return r;
}

struct Attempt {
    CancelToken cancel;
    test::Hooks io;
    std::vector<win::ReleaseResponse> responses{reply(200, signature), reply(200, data)};
    std::vector<std::string> urls;
    bool verified = false, launched = false;
    fs::path image;

    explicit Attempt(const fs::path& parent) {
        io.parent = parent;
        io.get = [&](const win::HttpRequest& request, const CancelToken& token) {
            expect(&token == &cancel && !cancel.cancelled(), "same uncancelled token");
            expect(!request.allow_cookies && !request.headers_only && request.timeout_ms > 0 &&
                   request.timeout_ms <= 180000 && request.max_bytes == (verified ? data.size() : 129),
                   "bounded anonymous GET");
            expect(urls.size() < responses.size(), "no unexpected request");
            urls.push_back(request.url);
            return responses[urls.size() - 1];
        };
        io.verify = [&](const auto& v, const auto& d, std::uint64_t size, std::string_view text) {
            verified = v == version && d == digest && size == data.size() && text == signature;
            return verified;
        };
        io.launch = [&](const fs::path& path) {
            expect(verified && !launched && path.parent_path().parent_path() == io.parent &&
                   fs::file_size(path) == data.size(), "verified single launch inside private folder");
            HANDLE write = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                       nullptr, OPEN_EXISTING, 0, nullptr);
            expect(write == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION, "writer denied at launch");
            expect(!DeleteFileW(path.c_str()), "deletion denied at launch");
            test::cleanup(io.parent);
            expect(fs::exists(path), "in-flight download survives cleanup");
            image = path;
            launched = true;
            return true;
        };
    }

    bool run() { return test::run(io, version, digest, data.size(), cancel); }
    void rejected(std::size_t count) {
        expect(!run() && !launched && urls.size() == count, "rejected before launch");
        expect(fs::is_empty(io.parent), "no unverified files retained");
    }
};

void transport_tests(const fs::path& parent) {
    Attempt invalid(parent);
    for (const auto* v : {"", "1.2", "1.2.03", "1.2.65536", "1.2.3/../other", "1.2.3?x", "1.2.3-rc"})
        expect(!test::run(invalid.io, v, digest, data.size(), invalid.cancel), "invalid version");
    for (const auto& d : {digest.substr(1), std::string(64, '0'), std::string(64, 'g'), "sha256:" + digest})
        expect(!test::run(invalid.io, version, d, data.size(), invalid.cancel), "invalid digest");
    for (auto size : {0ULL, 256ULL * 1024 * 1024 + 1})
        expect(!test::run(invalid.io, version, digest, size, invalid.cancel), "invalid size");
    expect(invalid.urls.empty(), "reject bad metadata before GET");

    for (const auto* bad : {
            "http://release-assets.githubusercontent.com/github-production-release-asset/1/ff",
            "https://release-assets.githubusercontent.com.invalid/github-production-release-asset/1/ff",
            "https://release-assets.githubusercontent.com" "@invalid.example/github-production-release-asset/1/ff",
            "https://release-assets.githubusercontent.com:443/github-production-release-asset/1/ff",
            "https://release-assets.githubusercontent.com/github-production-release-asset/1/../ff",
            "https://release-assets.githubusercontent.com/github-production-release-asset/1/ff#fragment",
            "https://release-assets.githubusercontent.com/github-production-release-asset/1/ff?x=\r\n",
            "https://github.com/zhihebai/SZUConnect/releases/latest"}) {
        Attempt t(parent);
        t.responses[0] = reply(302, {}, bad);
        t.rejected(1);
    }
    Attempt chain(parent);
    chain.responses = {reply(302, {}, cdn), reply(302, {}, cdn)};
    chain.rejected(2);
    Attempt bypass(parent);
    bypass.responses[1] = reply(302, {}, "https://example.invalid/foo");
    bypass.rejected(2);
    Attempt late(parent);
    late.responses[0].elapsed = 20.0;
    late.rejected(1);
    Attempt tls(parent);
    tls.responses[1].error = win::HttpError::tls;
    tls.rejected(2);
    Attempt partial(parent);
    partial.responses[1].status = 206;
    partial.rejected(2);
    for (const auto& text : {signature + "\r\n", signature + "\n\n", signature.substr(1),
                             std::string(128, 'z'), std::string(127, 'a') + '\0'}) {
        Attempt t(parent);
        t.responses[0].body = text;
        t.rejected(1);
    }
    Attempt bad_signature(parent);
    bad_signature.io.verify = app::verify_update_signature;
    bad_signature.rejected(1);
    for (const auto& body : {data + "x", data.substr(1), "x" + data.substr(1)}) {
        Attempt t(parent);
        t.responses[1].body = body;
        t.rejected(2);
    }
    Attempt stopped(parent);
    stopped.cancel.cancel();
    stopped.rejected(0);
    Attempt interrupted(parent);
    const auto get = interrupted.io.get;
    interrupted.io.get = [&](const auto& request, const CancelToken& token) {
        auto response = get(request, token);
        if (request.url == url) token.cancel();
        return response;
    };
    interrupted.rejected(2);
}

void staging_tests(const fs::path& parent) {
    Attempt changed(parent);
    changed.io.after_write = [](const fs::path& path) {
        std::fstream file(path, std::ios::binary | std::ios::in | std::ios::out);
        expect(static_cast<bool>(file.put('!')), "write a same-length mutation before re-opening");
    };
    changed.rejected(2);
    Attempt cancelled(parent);
    cancelled.io.after_write = [&](const fs::path&) { cancelled.cancel.cancel(); };
    cancelled.rejected(2);
    Attempt denied(parent);
    denied.io.launch = [](const fs::path&) { return false; };
    denied.rejected(2);

    std::cerr << "Testing substitution after writing the package\n";
    Attempt swapped(parent);
    fs::path original, replacement;
    swapped.io.after_write = [&](const fs::path& path) {
        replacement = path;
        // Leave just the substitute in the staging directory so that the
        // single-file check cannot mask a broken identity check.
        original = parent / L"original.bin";
        expect(MoveFileW(path.c_str(), original.c_str()) != FALSE, "move the original out of staging");
        expect(CopyFileW(original.c_str(), path.c_str(), TRUE) != FALSE, "copy identical bytes to a new file");
    };
    const bool started = swapped.run();
    expect(!replacement.empty() && fs::exists(original), "reached the file substitution before launch");
    expect(!started && !swapped.launched && fs::exists(replacement), "substituted object never launched or removed");
    expect(fs::remove(original) && fs::remove(replacement) && fs::remove(replacement.parent_path()), "clean test substitution");

    std::cerr << "Substitution rejected, testing launch and cleanup\n";
    Attempt direct(parent);
    expect(direct.run() && direct.launched && direct.urls == std::vector<std::string>{url + ".sig", url},
           "exact release and signature URLs");
    const auto other = direct.image.parent_path() / L"unrelated.txt";
    std::ofstream(other) << 'x';
    test::cleanup(parent);
    expect(fs::exists(direct.image) && fs::remove(other), "foreign files retained");
    test::cleanup(parent);
    expect(fs::is_empty(parent), "clean exited installer and its folder");

    Attempt redirect(parent);
    redirect.responses = {reply(302, {}, cdn), reply(200, signature + "\n"), reply(302, {}, cdn), reply(200, data)};
    expect(redirect.run() && redirect.launched &&
           redirect.urls == std::vector<std::string>{url + ".sig", cdn, url, cdn}, "one HTTPS redirect per asset");
    std::ofstream(redirect.image, std::ios::binary | std::ios::trunc) << "changed";
    test::cleanup(parent);
    expect(fs::remove(redirect.image) && fs::remove(redirect.image.parent_path()), "changed download retained");
}

}  // namespace

int main() try {
    // TEMP can be an 8.3 alias. Staging requires a canonical parent, as in production.
    const auto parent = fs::canonical(fs::temp_directory_path()) / (L"SZUConnect-InstallTest-" +
        std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    expect(fs::create_directory(parent), "fresh isolated test folder");
    std::cerr << "Testing transport and staging\n";
    transport_tests(parent);
    staging_tests(parent);
    expect(fs::remove(parent), "remove empty test folder");
    std::cout << checks << " offline update installer assertions passed\n";
    return 0;
} catch (const fs::filesystem_error& error) {
    std::cerr << "File operation failed after " << checks << " checks, error " << error.code().value() << '\n';
    return 1;
}
