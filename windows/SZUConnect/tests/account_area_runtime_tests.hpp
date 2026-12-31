#pragma once
#include "manual_network_refresh_runtime_tests.hpp"

namespace accountarea {
using namespace szu;
using namespace szu::app;

class Fake final : public manualnetworkruntime::Fake {
public:
    Fake() {
        files[L"settings.json"] = R"({"formatVersion":1,"monitoringMode":"recover","area":"dormitory","probeMode":"complete","checkWhenOff":false,"futureKey":"kept"})";
    }
    win::CredentialVault::ReadStatus read_credentials(Credentials& out) override {
        out = stored;
        return win::CredentialVault::ReadStatus::found;
    }
    bool write_credentials(const Credentials& value) override {
        ++vault_writes;
        staged = files.at(L"settings.json");
        if (erase_staged) files.erase(L"settings.json");
        if (damage_staged) files[L"settings.json"] = "{";
        if (fail_vault) return false;
        stored = value;
        return true;
    }
    bool write(const wchar_t* name, const std::string& data) override {
        if (std::wstring_view(name) == L"settings.json" && ++settings_writes == fail_settings_at) return false;
        return wifiruntime::Fake::write(name, data);
    }
    Credentials stored{"fixture-old", "fixture-dormitory-secret"};
    int settings_writes = 0, vault_writes = 0, fail_settings_at = 0;
    bool fail_vault = false;
    bool erase_staged = false, damage_staged = false;
    std::string staged;
};

template<class Check> void run(Check& check) {
    using Result = ConnectionEngine::SaveResult;
    const auto user_hold = [](const EngineSnapshot& state) {
        return state.holds.size() == 1 && state.holds.front().reason == HoldReason::userPaused &&
               state.holds.front().origin == HoldOrigin::user &&
               (state.mode != MonitoringMode::recover || state.pause_reason == HoldReason::userPaused);
    };
    auto services = std::make_unique<Fake>(); auto* fake = services.get();
    const auto original = fake->stored;
    const auto previous = fake->files.at(L"settings.json");
    const Credentials changed{"fixture-new", "fixture-teaching-secret"};
    AppController app(nullptr, RuntimeMode::normal, std::move(services), [](UINT) { return true; });
    app.start();
    const auto generation = app.snapshot().generation;
    fake->fail_settings_at = 1;
    app.set_draft(changed.account, changed.password);
    const auto saved = app.save_account(CampusArea::teaching);
    check(saved == ConnectionEngine::SaveResult::failed && fake->settings_writes == 1 &&
          fake->vault_writes == 0 && fake->stored == original && fake->files.at(L"settings.json") == previous,
          "a settings-only failure cannot commit a new account for the previous area");
    check(app.snapshot().mode == MonitoringMode::recover && app.snapshot().area == CampusArea::dormitory &&
          app.snapshot().generation == generation && app.snapshot().unsaved_changes && app.draft() == changed &&
          app.notice() == "compact.home.areaFailed",
          "failed area + account changes preserve the live pair and the editable draft");
    app.shutdown();
    auto restored = std::make_unique<Fake>();
    restored->stored = fake->stored;
    restored->files = fake->files;
    AppController restart(nullptr, RuntimeMode::normal, std::move(restored), [](UINT) { return true; });
    restart.start();
    check(restart.snapshot().mode == MonitoringMode::recover && restart.snapshot().area == CampusArea::dormitory &&
          restart.draft() == original && restart.snapshot().generation == generation,
          "restart cannot combine new credentials and an old automatic region after a failed save");
    restart.shutdown();

    for (const bool fail_vault : {true, false}) for (const bool fail_final : {true, false}) {
        auto backend = std::make_unique<Fake>(); auto* device = backend.get();
        device->fail_vault = fail_vault;
        device->fail_settings_at = fail_final ? 2 : 0;
        AppController a(nullptr, RuntimeMode::normal, std::move(backend), [](UINT) { return true; });
        a.start();
        a.pause();
        const auto held = a.snapshot().holds;
        a.set_draft(changed.account, changed.password);
        const auto result = a.save_account(CampusArea::teaching);
        const auto stage = json::parse(device->staged);
        check(stage && stage->bool_at("reviewAccountArea").value_or(false) &&
              stage->string_at("monitoringMode") == "manual" && stage->string_at("area") == "teaching" &&
              stage->string_at("futureKey") == "kept" && !stage->bool_at("checkWhenOff").value_or(true),
              "a durable review barrier precedes the vault write and preserves unrelated preferences");
        check(device->vault_writes == 1 && device->settings_writes == 2 && !held.empty() &&
              a.snapshot().holds.size() == held.size() && user_hold(a.snapshot()) &&
              a.snapshot().unsaved_changes == fail_vault && device->stored == (fail_vault ? original : changed) &&
              result == (fail_vault ? Result::failed : Result::saved) && !device->attempts,
              "vault outcome, original pause and editable draft survive an area transaction");
        if (fail_final) {
            check(a.account_area_review_required() && !a.next_check() && a.settings().mode == MonitoringMode::manual &&
                  a.snapshot().mode == MonitoringMode::manual && a.snapshot().area == CampusArea::teaching &&
                  a.notice() == (fail_vault ? "compact.home.reviewArea" : "compact.home.reviewAuto") &&
                  device->files.at(L"settings.json") == device->staged, "failed final write keeps the durable manual barrier");
        } else {
            const auto final = json::parse(device->files.at(L"settings.json"));
            check(!a.account_area_review_required() && a.settings().mode == MonitoringMode::recover &&
                  a.snapshot().mode == MonitoringMode::recover &&
                  a.snapshot().area == (fail_vault ? CampusArea::dormitory : CampusArea::teaching) &&
                  final && final->string_at("futureKey") == "kept" && !final->find("reviewAccountArea") &&
                  (!fail_vault || device->files.at(L"settings.json") == previous),
                  "successful restore publishes both changes or rolls back the exact previous file");
        }
        a.shutdown();
        auto after = std::make_unique<Fake>();
        after->files = device->files;
        after->stored = device->stored;
        AppController b(nullptr, RuntimeMode::normal, std::move(after), [](UINT) { return true; });
        b.start();
        check(b.account_area_review_required() == fail_final && b.draft() == device->stored &&
              b.snapshot().mode == a.snapshot().mode && b.snapshot().area == a.snapshot().area &&
              user_hold(b.snapshot()),
              "restart preserves the committed account and area or the review requirement, and all holds");
        if (fail_final)
            check(b.set_auto_login(true) && b.snapshot().pause_reason == HoldReason::userPaused &&
                  user_hold(b.snapshot()), "review does not clear a preexisting user pause on return to automatic mode");
        b.shutdown();
        for (const auto& entry : device->files)
            check(entry.second.find(changed.account) == std::string::npos && entry.second.find(changed.password) == std::string::npos &&
                  entry.second.find(original.account) == std::string::npos && entry.second.find(original.password) == std::string::npos,
                  "no credential data in transaction files");
    }
    for (const bool committed : {false, true}) {
        auto backend = std::make_unique<Fake>(); auto* device = backend.get();
        device->stored = committed ? changed : original;
        device->files[L"settings.json"] = R"({"formatVersion":1,"monitoringMode":"manual","area":"teaching","reviewAccountArea":true})";
        AppController a(nullptr, RuntimeMode::normal, std::move(backend), [](UINT) { return true; });
        a.start();
        const int captures = device->captures;
        a.on_timer(kTimerAuto);
        a.connect();
        a.login_once();
        a.force_login();
        a.set_appearance(Appearance::dark);
        const auto retained = json::parse(device->files.at(L"settings.json"));
        check(a.account_area_review_required() && !a.set_mode(MonitoringMode::recover) && !a.next_check() &&
              !a.worker_active() && !a.snapshot().busy && a.notice() == "compact.home.reviewArea" &&
              device->captures == captures && !device->attempts && !device->vault_writes &&
              retained && retained->bool_at("reviewAccountArea") == true,
              "a crash before or after vault commit never authorizes a login by restart, timer, or unrelated edits");
        device->fail_settings_at = device->settings_writes + 1;
        check(!a.set_auto_login(true) && a.account_area_review_required() && a.snapshot().mode == MonitoringMode::manual,
              "a failed review confirmation does not resume automatic login");
        if (committed) {
            check(a.set_auto_login(true) && !a.account_area_review_required() && a.snapshot().mode == MonitoringMode::recover,
                  "explicit durable enable completes review");
        } else {
            check(a.save_account() == Result::unchanged && !a.account_area_review_required() &&
                  a.snapshot().mode == MonitoringMode::manual && !device->vault_writes,
                  "explicit save of an unchanged account can complete review without enabling login");
        }
        a.shutdown();
    }
    for (const bool erased : {true, false}) for (const bool fail_vault : {true, false}) {
        auto backend = std::make_unique<Fake>(); auto* device = backend.get();
        device->fail_vault = fail_vault;
        device->erase_staged = erased;
        device->damage_staged = !erased;
        AppController a(nullptr, RuntimeMode::normal, std::move(backend), [](UINT) { return true; });
        a.start();
        a.set_draft(changed.account, changed.password);
        const auto result = a.save_account(CampusArea::teaching);
        check(result == (fail_vault ? Result::failed : Result::saved) && a.account_area_review_required() &&
              a.snapshot().mode == MonitoringMode::manual && !a.next_check() && !device->attempts &&
              device->settings_writes == 1 && (erased ? !device->files.count(L"settings.json") :
              device->files.at(L"settings.json") == "{"),
              "missing or damaged staged settings stop automatic login without overwriting external changes");
        a.shutdown();
    }
    {
        auto backend = std::make_unique<Fake>(); auto* device = backend.get();
        device->files[L"network-memory.json"] = "{";
        AppController a(nullptr, RuntimeMode::normal, std::move(backend), [](UINT) { return true; });
        a.start();
        a.set_draft("  " + original.account + " ", original.password);
        check(a.save_account(CampusArea::teaching) == Result::unchanged &&
              a.snapshot().area == CampusArea::teaching && !a.snapshot().unsaved_changes &&
              a.draft() == original && !device->vault_writes && device->settings_writes == 1 &&
              !a.account_area_review_required() && a.notice() == "memory.unreadable",
              "a normalized area-only change needs one settings write and keeps unrelated warnings");
        check(a.set_background_checks(true) && a.settings().background_checks,
              "background checks are enabled before the unreadable-settings fault");
        a.set_draft(changed.account, changed.password);
        device->files[L"settings.json"] = "{";
        check(a.save_account(CampusArea::dormitory) == Result::failed && !device->vault_writes &&
              a.snapshot().mode == MonitoringMode::manual && !a.settings().background_checks &&
              a.notice() == "error.settingsUnreadable" && device->files.at(L"settings.json") == "{",
              "malformed settings found before staging stop background work and preserve the original");
        a.shutdown();
    }
    {
        auto backend = std::make_unique<Fake>(); auto* device = backend.get();
        AppController a(nullptr, RuntimeMode::observeOnly, std::move(backend));
        a.start();
        a.set_draft(changed.account, changed.password);
        check(a.save_account(CampusArea::teaching) == Result::failed && !device->vault_writes &&
              !device->settings_writes && device->files.at(L"settings.json") == previous && device->stored == original,
              "observe-only cannot stage or commit either half");
        a.shutdown();
    }
}
}
