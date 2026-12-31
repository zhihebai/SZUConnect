#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <semaphore>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "updates.hpp"
#include "szu/json.hpp"

namespace {

using namespace std::chrono_literals;
using namespace szu;
using namespace szu::app;
using Read = win::Storage::ReadStatus;

unsigned checks = 0;

void expect(bool pass, std::string_view label) {
    ++checks;
    if (pass) return;
    std::cerr << "FAILED: " << label << '\n';
    std::exit(1);
}

json::Value release(std::string version) {
    auto item = json::Value::object();
    item.set("draft", json::Value::boolean(false));
    item.set("prerelease", json::Value::boolean(false));
    item.set("tag_name", json::Value::string("v" + version));
    const auto name = "SZUConnect-" + version + "-win-x64.exe";
    auto asset = json::Value::object();
    asset.set("name", json::Value::string(name));
    asset.set("state", json::Value::string("uploaded"));
    asset.set("size", json::Value::number(4000000));
    asset.set("digest", json::Value::string("sha256:" + std::string(64, 'a')));
    asset.set("browser_download_url", json::Value::string(
        "https://github.com/zhihebai/SZUConnect/releases/download/v" + version + "/" + name));
    auto assets = json::Value::array();
    assets.push(std::move(asset));
    item.set("assets", std::move(assets));
    return item;
}

json::Value signed_release(const std::string& version, unsigned bytes = 129) {
    auto item = release(version);
    auto signature = json::Value::object();
    const auto name = "SZUConnect-" + version + "-win-x64.exe.sig";
    signature.set("name", json::Value::string(name));
    signature.set("state", json::Value::string("uploaded"));
    signature.set("size", json::Value::number(bytes));
    signature.set("browser_download_url", json::Value::string(
        "https://github.com/zhihebai/SZUConnect/releases/download/v" + version + "/" + name));
    item.find("assets")->push(std::move(signature));
    return item;
}

std::string feed(std::initializer_list<json::Value> entries) {
    auto data = json::Value::array();
    for (const auto& entry : entries) data.push(entry);
    return json::serialize(data);
}

struct Fixture {
    UpdateServices::Clock::time_point now{};
    std::string store, opened;
    Read status = Read::missing;
    bool write_ok = true, open_ok = true, hold = false, valid_request = false, fail_request = false;
    int reads = 0, writes = 0, opens = 0, requests = 0;
    std::atomic<bool> cancelled = false;
    std::binary_semaphore finished{0};
    win::HttpResponse response;

    Fixture() {
        response.status = 200;
        response.body = feed({release("1.3.0")});
    }

    UpdateServices services() {
        return {
            [&] { return now; },
            [&](std::string& data) { ++reads; data = store; return status; },
            [&](const std::string& data) {
                ++writes;
                if (!write_ok) return false;
                store = data;
                status = Read::ok;
                return true;
            },
            [&](const win::HttpRequest& request, const CancelToken& token) {
                ++requests;
                valid_request = request.url == "https://api.github.com/repos/zhihebai/SZUConnect/releases?per_page=30"
                    && request.timeout_ms > 0 && request.timeout_ms <= 10000 && !request.allow_cookies
                    && !request.headers_only && request.max_bytes <= 1024 * 1024 && request.proxy == win::ProxyMode::system;
                if (hold) cancelled = token.wait_for(3);
                if (fail_request) throw std::runtime_error("simulated transport failure");
                return response;
            },
            [&](const std::string& url) { ++opens; opened = url; return open_ok; },
            [&] { finished.release(); }
        };
    }

    void wait(UpdateService& updater) {
        expect(finished.try_acquire_for(5s), "completion posted within deadline");
        expect(updater.collect() && !updater.state().checking && !updater.collect(), "one result per worker");
        expect(valid_request, "only bounded anonymous GitHub metadata was requested");
    }

    void wait_install(UpdateService& updater) {
        expect(finished.try_acquire_for(5s) && updater.collect() && !updater.state().installing &&
            !updater.collect(), "install completion is collected exactly once");
    }
};

void scheduling() {
    Fixture f;
    UpdateService updates(f.services(), false, "1.2.0");
    const auto& state = updates.state();
    expect(state.writable && state.updates_enabled && !state.notifications_enabled, "independent startup defaults");
    expect(updates.seconds_until_check() == 10u, "initial timer has a ten-second delay");
    expect(!updates.open_release() && !updates.dismiss() && !updates.mark_notified(), "no release action before check");
    f.now += 9999ms;
    expect(!updates.tick(true) && updates.seconds_until_check() == 1u, "startup grace rounds up");
    f.now += 1ms;
    expect(!updates.tick(false) && updates.seconds_until_check() == 1u, "offline startup defers the first check");
    expect(updates.tick(true) && state.checking && state.background_checking,
        "online starts one background request");
    expect(!updates.seconds_until_check(), "no timer while checking");
    f.wait(updates);
    expect(f.requests == 1 && !f.opens && state.version == "1.3.0" && state.announce && state.notify,
        "new version is offered without opening a browser");
    expect(updates.mark_notified() && !state.notify && state.announce, "system notification leaves banner available");
    expect(updates.dismiss() && !state.announce && state.available, "dismiss keeps manual access");
    expect(updates.open_release() && f.opened == "https://github.com/zhihebai/SZUConnect/releases/tag/v1.3.0",
        "manual action opens the official page, never the file");
    f.now += 899999ms;
    expect(!updates.tick(true), "interval not due");
    f.now += 1ms;
    expect(updates.tick(true), "900-second interval");
    f.wait(updates);
    expect(!state.announce && !state.notify, "same version stays quiet");
    expect(updates.set_notifications(true) && updates.set_updates(false), "independent settings");
    f.now += 2h;
    expect(!updates.tick(true) && !state.updates_enabled && state.notifications_enabled &&
           !updates.seconds_until_check(), "automatic disabled");
    expect(updates.set_updates(true) && updates.seconds_until_check() == 10u && updates.set_updates(false),
        "re-enabling after a long break restarts the grace period");
    expect(updates.check(), "manual check remains available");
    f.wait(updates);
    expect(state.available && !state.announce && !state.notify, "manual check does not post alerts");
    expect(updates.set_updates(true) && !updates.tick(true) && updates.seconds_until_check() == 900u,
        "toggle cannot bypass the interval");
    UpdateService again(f.services(), false, "1.2.0");
    f.now += 10s;
    expect(again.state().notifications_enabled && again.tick(true), "restart restores settings");
    f.wait(again);
    expect(!again.state().announce && !again.state().notify, "restart restores notification markers");
    f.response.body = feed({release("1.4.0")});
    f.now += 15min;
    expect(again.tick(true), "next background interval");
    f.wait(again);
    expect(again.state().announce && again.state().notify && again.state().version == "1.4.0",
        "higher version can notify again");
    f.open_ok = false;
    expect(!again.open_release() && !again.state().message.empty(), "browser failure is reported");
}

void opening_feedback() {
    Fixture f;
    UpdateService updates(f.services(), false, "1.2.0");
    f.now += 10s;
    expect(updates.tick(true), "prepare an unread release");
    f.wait(updates);
    const auto& state = updates.state();
    const auto available = state.message;
    f.open_ok = false;
    expect(!updates.open_release() && state.available && state.notify && state.announce &&
           state.message != available && !state.message.empty() && !f.writes && f.opens == 1,
           "browser failure is visible, retryable and never acknowledged");
    f.open_ok = true;
    expect(updates.open_release() && state.message == available && state.available && state.announce &&
           !state.notify && f.opens == 2 && f.requests == 1,
           "opening a release on retry clears the stale error and suppresses its pending notification");
    UpdateService restart(f.services(), false, "1.2.0");
    f.now += 10s;
    expect(restart.tick(true), "refresh after an acknowledged browser action");
    f.wait(restart);
    expect(restart.state().announce && !restart.state().notify && f.opens == 2,
           "viewed release remains visible after restart without a repeat notification");

    auto services = f.services();
    services.open = [](const std::string&) -> bool { throw std::runtime_error("simulated browser failure"); };
    UpdateService unavailable(std::move(services), false, "1.2.0");
    expect(unavailable.check(), "manual lookup with an unavailable browser");
    f.wait(unavailable);
    expect(!unavailable.open_release() && unavailable.state().message != available && unavailable.state().available,
           "a failed browser callback reports the error without losing access to the release");
}

void manual_adoption() {
    Fixture f;
    UpdateService updates(f.services(), false, "1.2.0");
    f.now += 10s;
    expect(updates.tick(true) && updates.state().background_checking, "start background lookup");
    expect(updates.check() && updates.state().checking && !updates.state().background_checking &&
           !updates.check(), "one manual request adopts the pending lookup only once");
    f.wait(updates);
    expect(f.requests == 1 && updates.state().version == "1.3.0" && !updates.state().notify &&
           updates.state().announce, "adoption returns the result directly without a second request or system alert");
    f.now += 900s;
    expect(updates.tick(true) && updates.check() && updates.set_updates(false),
           "automatic setting may be turned off after manual adoption");
    f.wait(updates);
    expect(f.requests == 2 && updates.state().available && !updates.state().announce &&
           !updates.state().notify, "manual result remains available with automatic checks off");
}

void feed_validation() {
    Fixture f;
    UpdateService updates(f.services(), false, "1.2.0");
    const auto verify = [&](std::string data, std::string_view expected) {
        f.now += 61s;
        f.response.body = std::move(data);
        expect(updates.check(), "manual check starts");
        f.wait(updates);
        expect(updates.state().version == expected && updates.state().available == !expected.empty() &&
               !updates.state().notify && !updates.state().message.empty(), "only eligible versions are offered");
        if (expected.empty()) expect(!updates.open_release() && !f.opens, "no action for unknown or rejected metadata");
    };
    auto draft = release("10.0.0");
    draft.set("draft", json::Value::boolean(true));
    auto beta = release("8.0.0");
    beta.set("prerelease", json::Value::boolean(true));
    auto wrong_flag = release("7.0.0");
    wrong_flag.set("draft", json::Value::string("false"));
    auto mac = release("6.0.0");
    mac.find("assets")->items().front().set("name", json::Value::string("SZUConnect-6.0.0-macOS-universal.dmg"));
    auto duplicate = release("5.0.0");
    duplicate.find("assets")->push(duplicate.find("assets")->items().front());
    auto incomplete = release("4.0.0");
    incomplete.find("assets")->items().front().set("state", json::Value::string("starter"));
    auto conflicting = release("4.0.0");
    conflicting.find("assets")->items().front().set("digest", json::Value::string("sha256:" + std::string(64, 'b')));
    verify(feed({release("4.0.0"), conflicting}), "");
    verify(feed({release("4.0.0"), release("4.0.0")}), "");
    verify(feed({release("4.0.0"), incomplete}), "");
    verify(feed({incomplete, release("4.0.0")}), "");
    verify(feed({release("4.0.0"), release("2.0.0"), conflicting, release("1.9.0")}), "2.0.0");
    verify(feed({conflicting, release("1.9.0"), release("2.0.0"), release("4.0.0")}), "2.0.0");
    verify(feed({draft, release("10.0.0"), beta, release("8.0.0")}), "10.0.0");
    auto repeated_key = feed({release("2.0.0")});
    repeated_key.insert(repeated_key.find("\"draft\""), R"("dr\u0061ft":true,)");
    verify(repeated_key, "");
    const auto legacy = json::parse(repeated_key);
    expect(legacy && legacy->items().front().bool_at("draft") == false,
        "default JSON parsing keeps the established duplicate key convention");
    auto repeated_url = feed({release("2.0.0")});
    repeated_url.insert(repeated_url.find("\"browser_download_url\""), R"("browser_download_url":"invalid",)");
    verify(repeated_url, "");
    auto wide = release("2.0.0");
    for (int i = 0; i < 129; ++i) wide.set(std::to_string(i), json::Value::boolean(false));
    verify(feed({wide}), "");
    auto dense = feed({release("2.0.0")});
    std::string values = R"("padding":[)";
    for (int i = 0; i < 32768; ++i) values += "0,";
    values += "0],";
    dense.insert(2, values);
    verify(dense, "");
    verify(feed({draft, beta, wrong_flag, mac, duplicate, incomplete, release("1.2.0"), release("1.1.9")}), "");
    verify(feed({draft, release("1.10.0"), beta, duplicate, mac, incomplete, release("1.9.9")}), "1.10.0");
    verify(feed({release("1.2.1"), release("2.0.0"), release("1.11.11")}), "2.0.0");
    for (const auto* invalid : {"2", "2.0", "2.0.0.0", "2.0.0-alpha", "2.0.0+build", "2.0.0 ",
                                "2.-1.0", "+2.0.0", "2.0.00", "2..0", "02.0.1", "65536.0.0", "2/0.0.0"})
        verify(feed({release(invalid)}), "");
    for (const auto* key : {"state", "digest", "browser_download_url", "name", "size"}) {
        auto bad = release("3.0.0");
        bad.find("assets")->items().front().set(key, json::Value{});
        verify(feed({bad}), "");
    }
    for (const auto* bad_url : {
        "https://github.com.example.org/zhihebai/SZUConnect/releases/download/v2.0.0/SZUConnect-2.0.0-win-x64.exe",
        "https://github.com/other/SZUConnect/releases/download/v2.0.0/SZUConnect-2.0.0-win-x64.exe",
        "https://github.com/zhihebai/SZUConnect/releases/download/v2.0.0/SZUConnect-2.0.0-win-x64.exe?mirror=1",
        "http://github.com/zhihebai/SZUConnect/releases/download/v2.0.0/SZUConnect-2.0.0-win-x64.exe"}) {
        auto bad = release("2.0.0");
        bad.find("assets")->items().front().set("browser_download_url", json::Value::string(bad_url));
        verify(feed({bad}), "");
    }
    for (double size : {-1.0, 0.0, 10.5, 500000000.0}) {
        auto bad = release("3.0.0");
        bad.find("assets")->items().front().set("size", json::Value::number(size));
        verify(feed({bad}), "");
    }
    for (const auto& digest : {std::string("md5:") + std::string(64, 'a'), std::string("sha256:") + std::string(63, 'b'),
                               std::string("sha256:") + std::string(64, 'g'), std::string("sha256:") + std::string(64, '0')}) {
        auto bad = release("3.0.0");
        bad.find("assets")->items().front().set("digest", json::Value::string(digest));
        verify(feed({bad}), "");
    }
    verify("[", "");
    verify("{}", "");
    verify(std::string(1024 * 1024 + 1, ' '), "");
    auto large = json::Value::array();
    for (int i = 0; i <= 30; ++i) large.push(release("2.0.0"));
    verify(json::serialize(large), "");
    f.response.status = 301;
    verify(feed({release("2.0.0")}), "");
    f.response.status = 200;
    for (const auto elapsed : {8.0, 50.0, -1.0, std::numeric_limits<double>::quiet_NaN()}) {
        f.response.elapsed = elapsed;
        verify(feed({release("2.0.0")}), "");
    }
    f.response.elapsed = 0;
    for (const auto error : {win::HttpError::tls, win::HttpError::redirect, win::HttpError::timeout, win::HttpError::tooLarge}) {
        f.response.error = error;
        verify(feed({release("2.0.0")}), "");
    }
    f.response.error = win::HttpError::none;
    f.fail_request = true;
    verify(feed({release("2.0.0")}), "");
    f.fail_request = false;
    verify(feed({release("2.0.0")}), "2.0.0");
}

void release_notes() {
    Fixture f;
    UpdateService updates(f.services(), false, "1.2.0");
    const auto show = [&](const std::string& body) {
        auto item = release("1.3.0");
        item.set("body", json::Value::string(body));
        f.response.body = feed({std::move(item)});
        f.now += 61s;
        expect(updates.check(), "start release notes lookup");
        f.wait(updates);
        expect(updates.state().available && !updates.state().can_install, "prose never grants install permission");
        return updates.state().notes;
    };
    expect(show("Shared\r\n## Windows\r\n- **Faster** [startup](https://example.invalid/go)\r\n"
                "### Other fixes\r\n* Better\tresume\x01\u202e now\r\n## macOS\r\n- Other platform") ==
           L"Faster startup\nBetter resume now", "only readable Windows lines from a mixed-platform release");
    expect(show("## MacOS\nOne\n## WINDOWS x64\n- <b>Fixed</b> HTTPS://example.invalid/issue\n"
                "~~~\ninternal\n~~~\n## Downloads\nDo not display") == L"Fixed",
           "suppresses headings, fenced code, HTML tags and raw links");
    expect(show("## macOS\nOnly this platform").empty() && show("## Windows\n## macOS\nOther").empty(),
           "missing Windows details leave the UI fallback in place");
    expect(show("Preface\n## 通用\nShared\n## macOS\nOther\n## 安装\nSkip\n"
                "## Windows\nDesktop\n## 下载\nInstaller\n### Windows\nSkip too") == L"Shared\nDesktop",
           "common and Windows sections are combined without adjacent install or download instructions");
    expect(show("## Windows\nA\nB\n## 通用\nC\nD\nE\n## macOS\nOther") == L"A\nB\nC\nD" &&
           show("News\n## 下载\nWindows installer") == L"News",
           "one total summary limit across sections and a download-free fallback for plain releases");
    expect(show("One\nTwo\nThree\nFour\nFive") == L"One\nTwo\nThree\nFour", "shared release summary is concise");
    const auto clipped = show(std::string(318, 'a') + "\xf0\x9f\x98\x80" + std::string(600, 'b'));
    expect(clipped == std::wstring(318, L'a') + L'\u2026', "truncation preserves UTF-16 pairs");
    f.now += 61s;
    f.response.body = feed({release("1.4.0")});
    expect(updates.check(), "new release without a body");
    f.wait(updates);
    expect(updates.state().notes.empty(), "missing notes never reuse another release's details");
}

void signature_metadata() {
    Fixture f;
    auto io = f.services();
    int installs = 0;
    io.install = [&](const auto&, const auto&, std::uint64_t, const CancelToken&) { ++installs; return false; };
    UpdateService updates(std::move(io), false, "1.2.0");
    const auto check = [&](json::Value item, bool eligible, bool available = true) {
        const auto previous = updates.state().offer_id;
        f.now += 61s;
        f.response.body = feed({std::move(item)});
        expect(updates.check() && !updates.state().can_install && !updates.install("1.3.0"),
               "checking never starts or reuses an installation");
        f.wait(updates);
        expect(updates.state().offer_id != previous && updates.state().available == available &&
            updates.state().can_install == eligible && !installs, "new offer binds one verified platform package");
        if (!eligible) expect(!updates.install("1.3.0") && updates.open_release() == available,
            "no install when verification metadata is missing or ambiguous");
    };
    check(signed_release("1.3.0", 128), true);
    check(signed_release("1.3.0", 129), true);
    check(release("1.3.0"), false);
    for (const auto size : {0u, 127u, 130u}) check(signed_release("1.3.0", size), false);
    for (const auto key : {"name", "browser_download_url", "state", "size"}) {
        auto invalid = signed_release("1.3.0");
        invalid.find("assets")->items().back().set(key, json::Value::string("invalid"));
        check(std::move(invalid), false);
    }
    auto duplicate = signed_release("1.3.0");
    auto signature = duplicate.find("assets")->items().back();
    duplicate.find("assets")->push(std::move(signature));
    check(std::move(duplicate), false);
    auto missing_digest = signed_release("1.3.0");
    missing_digest.find("assets")->items().front().set("digest", json::Value{});
    check(std::move(missing_digest), false, false);
    f.response.body = feed({signed_release("1.3.0")});
    UpdateService no_installer(f.services(), false, "1.2.0");
    expect(no_installer.check(), "signed metadata with no install service");
    f.wait(no_installer);
    expect(!no_installer.state().can_install && !no_installer.install("1.3.0") && no_installer.open_release(),
           "unconfigured services cannot invoke the production installer");
}

void install_scheduler() {
    Fixture f;
    auto io = f.services();
    std::binary_semaphore entered{0}, proceed{0};
    const auto owner = std::this_thread::get_id();
    int attempts = 0;
    bool correct = true;
    io.install = [&](const std::string& version, const std::string& digest, std::uint64_t size, const CancelToken& cancel) {
        ++attempts;
        correct = correct && owner != std::this_thread::get_id() && version == "1.3.0" &&
            digest == std::string(64, 'b') && size == 7654321 && !cancel.cancelled();
        if (attempts == 1) {
            entered.release();
            correct = correct && proceed.try_acquire_for(3s) && !cancel.cancelled();
            return false;
        }
        if (attempts == 2) throw std::runtime_error("simulated installer failure");
        return true;
    };
    UpdateService updates(std::move(io), false, "1.2.0");
    const auto& state = updates.state();
    f.response.body = feed({signed_release("1.3.0")});
    f.now += 10s;
    expect(!updates.install("") && updates.tick(true), "only an explicit click on an existing offer can start");
    f.wait(updates);
    const auto old = state.offer_id;
    expect(state.can_install && !attempts && !updates.install("1.4.0"), "ignore a stale click");
    auto changed = signed_release("1.3.0");
    changed.set("body", json::Value::string("Improved delivery"));
    changed.find("assets")->items().front().set("digest", json::Value::string("sha256:" + std::string(64, 'b')));
    changed.find("assets")->items().front().set("size", json::Value::number(7654321));
    f.response.body = feed({changed});
    f.now += 900s;
    expect(updates.tick(true), "same version with refreshed assets");
    f.wait(updates);
    const auto offer = state.offer_id;
    const auto available = state.message;
    expect(state.can_install && old != offer && !attempts && updates.install("1.3.0") &&
        entered.try_acquire_for(3s), "new package starts on a separate worker only on request");
    f.now += 901s;
    expect(state.installing && !state.can_install && !state.notify && !state.checking &&
        !updates.seconds_until_check() && !updates.check() && !updates.tick(true) && !updates.open_release() &&
        !updates.install("1.3.0") && !f.opens && f.requests == 2, "no duplicate worker or stale actions");
    expect(updates.set_updates(false), "automatic opt-out does not cancel an explicit install");
    proceed.release();
    f.wait_install(updates);
    const auto failure = state.message;
    const auto retry = state.offer_id;
    expect(correct && attempts == 1 && state.can_install && state.available && retry != offer &&
        !failure.empty() && failure != available && state.notes == L"Improved delivery" && updates.open_release(),
        "failed install keeps notes, official page and a fresh retry action");
    expect(updates.install("1.3.0"), "retry despite disabled automatic checks");
    f.wait_install(updates);
    expect(correct && attempts == 2 && state.can_install && state.message == failure && state.offer_id != retry,
        "an exception also enables a fresh retry");
    expect(updates.install("1.3.0"), "retry after exception");
    f.wait_install(updates);
    expect(correct && attempts == 3 && !state.can_install && !state.installing && state.message != failure &&
        !updates.install("1.3.0") && updates.open_release(), "launch is acknowledged once without waiting for installer exit");
    expect(updates.check(), "refresh after launch");
    f.wait(updates);
    expect(!state.can_install && !updates.install("1.3.0") && attempts == 3, "refresh cannot launch the same installer twice");
}

void install_shutdown() {
    Fixture f;
    auto io = f.services();
    std::binary_semaphore entered{0};
    io.install = [&](const auto&, const auto&, std::uint64_t, const CancelToken& cancel) {
        entered.release();
        f.cancelled = cancel.wait_for(3);
        return false;
    };
    {
        UpdateService updates(std::move(io), false, "1.2.0");
        f.response.body = feed({signed_release("1.3.0")});
        expect(updates.check(), "lookup for shutdown");
        f.wait(updates);
        expect(updates.install("1.3.0") && entered.try_acquire_for(3s), "wait until installer sees its cancellation token");
    }
    expect(f.cancelled && !f.opens, "shutdown cancels the installer worker and waits for its return");
}

void isolation_and_storage() {
    Fixture f;
    for (const auto isolated : {false, true}) {
        UpdateService disabled(f.services(), isolated, isolated ? "1.2.0" : "invalid");
        f.now += 2h;
        expect(!disabled.tick(true) && !disabled.check() && !disabled.set_updates(true) &&
               !disabled.set_notifications(true) && !disabled.open_release() &&
               !disabled.install("1.3.0"), "isolated or invalid local version");
    }
    expect(!(f.reads || f.writes || f.requests || f.opens), "isolation blocks all production operations");
    f.status = Read::ok;
    f.store = "{\"schema\":2}";
    UpdateService corrupt(f.services(), false, "1.2.0");
    f.now += 1h;
    expect(!corrupt.state().writable && !corrupt.tick(true) && !corrupt.set_updates(true) &&
           !f.writes && !f.requests && f.store == "{\"schema\":2}", "unknown preferences are preserved");
    const auto warning = corrupt.state().message;
    expect(!warning.empty() && corrupt.check(), "manual version lookup remains possible after storage error");
    f.wait(corrupt);
    expect(!f.writes && !corrupt.state().notify && corrupt.state().message.find(warning) != std::wstring::npos,
        "manual check keeps the storage warning and cannot overwrite corrupt data");
    f.status = Read::failed;
    UpdateService unreadable(f.services(), false, "1.2.0");
    expect(!unreadable.state().updates_enabled && !unreadable.state().notifications_enabled &&
           !unreadable.set_notifications(true) && !f.writes, "read errors never overwrite the preferences file");
    f.status = Read::ok;
    for (const std::string& invalid : {std::string(1025, ' '), std::string("["),
         std::string(R"({"schema":1,"automatic":"false","notifications":false,"dismissed":"","notified":""})"),
         std::string(R"({"schema":1,"automatic":false,"autom\u0061tic":true,"notifications":false,"dismissed":"","notified":""})"),
         std::string(R"({"schema":1,"automatic":true,"notifications":false,"dismissed":"1.2.x","notified":""})")}) {
        f.store = invalid;
        UpdateService bad(f.services(), false, "1.2.0");
        expect(!bad.state().writable && !bad.state().updates_enabled && !bad.set_updates(true) && f.store == invalid &&
               !f.writes, "malformed or oversize preferences stay disabled and unmodified");
    }
    f.status = Read::missing;
    f.write_ok = false;
    UpdateService io_failure(f.services(), false, "1.2.0");
    expect(!io_failure.set_notifications(true) && !io_failure.state().notifications_enabled &&
           !io_failure.state().message.empty(), "failed write is visible and does not flip the switch");
    f.write_ok = true;
    expect(io_failure.set_notifications(true) && io_failure.state().notifications_enabled && io_failure.state().message.empty(),
        "retrying the same setting clears the write error");
    f.write_ok = false;
    expect(!io_failure.set_notifications(false) && !io_failure.state().notifications_enabled &&
           !io_failure.state().message.empty(), "disable notifications for this session even when storage fails");
    expect(!io_failure.set_updates(false) && !io_failure.state().updates_enabled &&
           !io_failure.state().message.empty(), "disable background checks for this session even when storage fails");
    f.now += 2h;
    expect(!io_failure.tick(true), "failed opt-out persistence never re-enables the request at runtime");
    const auto attempts = f.writes;
    f.write_ok = true;
    expect(io_failure.set_updates(false) && f.writes == attempts + 1 &&
           io_failure.state().message.empty(), "retry after a failed opt-out persists the actual values");
    UpdateService another(f.services(), false, "1.2.0");
    expect(!another.state().updates_enabled && !another.state().notifications_enabled && another.state().writable,
        "retry survives restart");
}

void notification_suppression() {
    Fixture f;
    UpdateService updates(f.services(), false, "1.2.0");
    f.now += 10s;
    expect(updates.tick(true), "start update announcement test");
    f.wait(updates);
    expect(updates.state().notify && updates.mark_notified(), "remember one notification per version");
    UpdateService restart(f.services(), false, "1.2.0");
    f.now += 10s;
    expect(restart.tick(true), "restart after system alert");
    f.wait(restart);
    expect(!restart.state().notify && restart.state().announce, "banner survives separate notification acknowledgement");
    f.write_ok = false;
    expect(!restart.dismiss() && !restart.state().announce && restart.state().available,
        "dismiss applies in memory when storage fails");
    f.now += 900s;
    expect(restart.tick(true), "check again after failed dismissal write");
    f.wait(restart);
    expect(!restart.state().announce && !restart.state().notify, "no duplicate prompts on a failed write");
    f.response.body = feed({release("2.0.0")});
    f.now += 900s;
    expect(restart.tick(true), "later version after failed save");
    f.wait(restart);
    expect(restart.state().notify && !restart.mark_notified() && !restart.state().notify,
        "new alerts are suppressed in memory if writing fails");
}

void notification_rollbacks() {
    Fixture f;
    const auto poll = [&](UpdateService& service, const char* version) {
        f.now += 900s;
        f.response.body = feed({release(version)});
        expect(service.tick(true), "start scheduled release refresh");
        f.wait(service);
        expect(service.state().available && service.state().version == version, "the current offer stays accessible manually");
    };
    for (const bool dismiss : {false, true}) {
        f.status = Read::missing;
        UpdateService updates(f.services(), false, "1.2.0");
        for (const char* version : {"1.9.0", "1.10.0"}) {
            poll(updates, version);
            expect(updates.state().notify && updates.mark_notified(), "each higher release can notify");
            if (dismiss) expect(updates.dismiss(), "dismiss each higher release");
        }
        const auto stored = f.store;
        const auto writes = f.writes;
        poll(updates, "1.9.0");
        expect(!updates.state().notify && updates.state().announce == !dismiss,
               "a withdrawn higher version cannot resurrect an earlier alert or dismissal");
        f.now += 61s;
        expect(updates.check(), "manual check of the older version remains available");
        f.wait(updates);
        expect(updates.open_release() && f.opened == "https://github.com/zhihebai/SZUConnect/releases/tag/v1.9.0",
               "a manual view opens only the verified version page");
        expect(f.store == stored && f.writes == writes, "manual review cannot move either marker backward");
        UpdateService again(f.services(), false, "1.2.0");
        poll(again, "1.10.0");
        expect(!again.state().notify && again.state().announce == !dismiss, "restoring the higher release stays quiet after restart");
        poll(again, "1.11.0");
        expect(again.state().notify && again.state().announce, "a genuinely newer release remains eligible");
    }
}

void notification_freshness() {
    Fixture f;
    UpdateService updates(f.services(), false, "1.2.0");
    const auto& state = updates.state();
    expect(updates.set_updates(false) && updates.check(), "manual lookup with automatic checks disabled");
    f.wait(updates);
    expect(state.available && !state.announce && !state.notify && updates.open_release(),
        "manual result remains accessible without an alert");
    f.now += 2h;
    expect(updates.set_updates(true) && !state.announce && !state.notify && state.available &&
           !updates.mark_notified() && !updates.dismiss() && !updates.tick(true),
        "re-enabling cannot announce or acknowledge stale metadata");
    f.response.body = "[]";
    f.now += 10s;
    expect(updates.tick(true) && !state.notify, "empty feed requested after the startup delay");
    f.wait(updates);
    expect(!state.available && !state.announce && !state.notify, "withdrawn release stays quiet");

    f.response.body = feed({release("1.3.0")});
    UpdateService restart(f.services(), false, "1.2.0");
    const auto& current = restart.state();
    f.now += 10s;
    expect(restart.tick(true), "refresh previously viewed release after restart");
    f.wait(restart);
    expect(current.announce && !current.notify, "manual acknowledgement survives opt-in and restart");

    f.response.body = feed({release("1.4.0")});
    f.now += 900s;
    expect(restart.tick(true), "a higher release can still alert");
    f.wait(restart);
    expect(current.notify && restart.set_updates(false) && restart.set_updates(true) &&
           !current.announce && !current.notify, "opt-out revokes an undelivered alert");
    f.now += 900s;
    expect(restart.tick(true), "refresh an undelivered release");
    f.wait(restart);
    expect(current.notify && current.announce, "a new response restores eligibility");

    f.response.body = feed({release("1.5.0")});
    f.now += 900s;
    expect(restart.tick(true) && current.checking && !current.notify && !restart.mark_notified() &&
           !restart.dismiss() && !restart.open_release(), "no stale actions or notification retries during refresh");
    expect(restart.check() && !current.notify, "manual adoption does not revive an old notice");
    f.wait(restart);
    expect(current.version == "1.5.0" && current.announce && !current.notify, "only the new manual result remains");
}

void limited_feed() {
    for (int scenario = 0; scenario < 12; ++scenario) {
        Fixture f;
        auto io = f.services();
        io.unix_seconds = [] { return 1800000000; };
        io.install = [](const auto&, const auto&, std::uint64_t, const CancelToken&) { return false; };
        int calls = 0, feed_calls = 0;
        const std::string root = "https://github.com/zhihebai/SZUConnect/releases/";
        const auto base = root + "download/v1.3.0/";
        const std::string file = "SZUConnect-1.3.0-win-x64.exe";
        const std::string host = "https://release-assets.githubusercontent.com/github-production-release-asset/";
        io.get = [&](const win::HttpRequest& request, const CancelToken&) {
            ++calls;
            win::ReleaseResponse response;
            const auto& url = request.url;
            if (request.allow_cookies || request.proxy != win::ProxyMode::system || request.timeout_ms > 8000)
                return response;
            if (url.starts_with("https://api.github.com/")) {
                ++feed_calls;
                if (feed_calls > 1) { response.status = 200; response.body = "[]"; return response; }
                response.status = scenario == 1 ? 429 : 403;
                if (scenario != 2) {
                    response.remaining = "0";
                    response.reset = "1800001200";
                    response.retry_after = "30";
                }
            } else if (url == root + "latest" && request.headers_only) {
                response.status = 302;
                response.location = root + "tag/v1.3.0";
                if (scenario == 3) response.location += "-beta";
                if (scenario == 4) response.location = "https://example.invalid/v1.3.0";
                if (scenario == 5) response.location = root + "tag/v1.2.0";
            } else if (url == base + "SHA256SUMS.txt" && !request.headers_only) {
                response.status = 302;
                response.location = scenario == 6 ? "https://example.invalid/other" : host + "checksums";
            } else if (url == host + "checksums" && !request.headers_only) {
                response.status = 200;
                const std::string line = std::string(64, 'a') + "  " + file + "\r\n";
                response.body = scenario == 7 ? line + line : scenario == 8 ? "other\n" : line;
            } else if (url == base + file && request.headers_only) {
                response.status = 302;
                response.location = host + "binary";
            } else if (url == host + "binary" && request.headers_only) {
                response.status = 200;
                response.length = scenario == 9 ? "0" : "4000000";
                if (scenario == 10) response.error = win::HttpError::tls;
                if (scenario == 11) response.length = "268435457";
            }
            return response;
        };
        UpdateService updates(std::move(io), false, "1.2.0");
        f.now += 10s;
        const auto collect = [&] {
            expect(f.finished.try_acquire_for(5s) && updates.collect(), "limited-feed completion");
        };
        expect(updates.tick(true), "limited-feed request");
        collect();
        expect(updates.state().available == (scenario < 2) && updates.state().notify == (scenario < 2),
            "only stable, same-tag, listed and present Windows assets can notify");
        expect(!updates.state().can_install && !updates.install("1.3.0"),
            "the checksum-list fallback cannot prove there is a unique signature asset");
        if (scenario == 2) expect(calls == 1, "ordinary 403 never follows a redirect");
        if (scenario == 6) expect(calls == 3, "untrusted asset host is never requested");
        if (scenario > 1) continue;
        expect(calls == 6 && updates.check() && !updates.state().checking && calls == 6,
            "immediate manual recheck reuses the fresh result");
        f.now += 900s;
        expect(updates.tick(true), "check during API cooldown");
        collect();
        expect(feed_calls == 1 && calls == 11 && updates.state().available, "use release metadata until reset");
        f.now += 301s;
        expect(updates.check(), "lookup after reset");
        collect();
        expect(feed_calls == 2 && !updates.state().available, "feed resumes after reset");
    }
    Fixture f;
    f.response.status = 503;
    UpdateService updates(f.services(), false, "1.2.0");
    f.now += 10s;
    for (const unsigned delay : {60u, 120u, 240u, 480u, 900u, 900u}) {
        expect(updates.tick(true), "retry due");
        f.wait(updates);
        expect(updates.seconds_until_check() == delay, "bounded exponential retry");
        f.now += std::chrono::seconds(delay);
    }
    f.response.status = 200;
    expect(updates.tick(true), "recover after failures");
    f.wait(updates);
    expect(updates.seconds_until_check() == 900u && updates.state().notify, "success restores normal schedule");
}

void cancellation() {
    Fixture f;
    f.hold = true;
    {
        UpdateService updates(f.services(), false, "1.2.0");
        f.now += 10s;
        expect(updates.tick(true) && updates.set_updates(false), "turning off automatic checks cancels in-flight work");
        expect(updates.set_updates(true) && !updates.check(), "quick off/on cannot start an overlapping request");
        f.wait(updates);
        expect(f.cancelled && !updates.state().available && !updates.state().announce && !updates.state().checking,
               "a late valid response cannot revive a cancelled request");
        expect(!updates.tick(true) && updates.seconds_until_check() == 900u,
            "re-enabling during cancellation does not bypass the old deadline");
        f.cancelled = false;
        f.write_ok = false;
        f.now += 900s;
        expect(updates.tick(true) && !updates.set_updates(false), "storage failure during opt-out");
        f.wait(updates);
        expect(f.cancelled && !updates.state().available && !updates.state().updates_enabled,
            "opt-out cancels even when storage is unavailable");
        f.cancelled = false;
        expect(updates.check(), "manual still available");
    }
    expect(f.cancelled && !f.opens, "shutdown cancels and joins outstanding work");
}

}  // namespace

int main() {
    scheduling();
    opening_feedback();
    manual_adoption();
    feed_validation();
    release_notes();
    signature_metadata();
    install_scheduler();
    install_shutdown();
    isolation_and_storage();
    notification_suppression();
    notification_rollbacks();
    notification_freshness();
    limited_feed();
    cancellation();
    std::cout << checks << " update checks passed using simulated storage, time and HTTP.\n";
    return 0;
}
