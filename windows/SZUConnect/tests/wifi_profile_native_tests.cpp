// Production NativeRadio with SDK metadata and every OS operation injected.
// No WLAN handle, scan, connection, saved credential or profile content is read.
#include "szu/win/wifi_recovery_testing.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <new>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace szu;
namespace {
using Authentication = winrt::Windows::Networking::Connectivity::NetworkAuthenticationType;
using Encryption = winrt::Windows::Networking::Connectivity::NetworkEncryptionType;
int checks = 0, failures = 0;
void check(bool ok, const char* message) {
    ++checks;
    if (!ok) { ++failures; std::printf("FAIL: %s\n", message); }
}
void set_name(wchar_t* output, const std::wstring& value) {
    std::fill(output, output + WLAN_MAX_NAME_LENGTH, L'\0');
    std::copy_n(value.begin(), std::min<std::size_t>(value.size(), WLAN_MAX_NAME_LENGTH - 1), output);
}
void set_ssid(DOT11_SSID& output, const std::string& value) {
    output = {}; output.uSSIDLength = static_cast<ULONG>(value.size());
    std::memcpy(output.ucSSID, value.data(), value.size());
}
struct Fixture {
    const std::string ssid = "SZU-fixture-secure";
    const std::wstring profile = L"Fixture saved campus";
    GUID guid{70, 1, 2, {1, 2, 3, 4, 5, 6, 7, 8}};
    std::vector<WLAN_AVAILABLE_NETWORK> rows;
    std::vector<win::WifiSavedSecurity> saved_security;
    int security_queries = 0;
    DWORD security_error = ERROR_SUCCESS;
    std::function<void()> during_security;
    WLAN_CONNECTION_ATTRIBUTES current{};
    WLAN_NOTIFICATION_CALLBACK callback = nullptr;
    void* context = nullptr;
    DWORD list_error = ERROR_SUCCESS, connect_error = ERROR_SUCCESS, query_error = ERROR_SUCCESS, enum_error = ERROR_SUCCESS;
    bool other_connected = false, accepted_pending = false;
    int scans = 0, lists = 0, connects = 0, queries = 0, gate_calls = 0, waits = 0, registers = 0;
    bool exact_guid = true, exact_ssid = true;
    WLAN_CONNECTION_MODE captured_mode{};
    DOT11_BSS_TYPE captured_bss{};
    DWORD captured_flags = 999;
    bool captured_bssid_list = false;
    std::wstring captured_profile;
    std::string captured_ssid;
    std::set<void*> allocations;
    std::function<void(int)> before_list;
    std::function<wifi::PhysicalState(int)> gate;
    std::function<void()> during_query, during_connect, during_wait;

    Fixture() { rows = {secure()}; current_from(rows.front()); }
    ~Fixture() { for (void* memory : allocations) std::free(memory); }
    WLAN_AVAILABLE_NETWORK secure(const std::wstring& name = L"Fixture saved campus") const {
        WLAN_AVAILABLE_NETWORK row{}; set_name(row.strProfileName, name); set_ssid(row.dot11Ssid, ssid);
        row.dot11BssType = dot11_BSS_type_infrastructure; row.bNetworkConnectable = TRUE; row.wlanSignalQuality = 60;
        row.bSecurityEnabled = TRUE; row.dot11DefaultAuthAlgorithm = DOT11_AUTH_ALGO_RSNA_PSK;
        row.dot11DefaultCipherAlgorithm = DOT11_CIPHER_ALGO_CCMP; row.dwFlags = WLAN_AVAILABLE_NETWORK_HAS_PROFILE; return row;
    }
    WLAN_AVAILABLE_NETWORK open_row() const {
        auto row = secure(); set_name(row.strProfileName, L""); row.dwFlags = 0; row.wlanSignalQuality = 99;
        row.bSecurityEnabled = FALSE; row.dot11DefaultAuthAlgorithm = DOT11_AUTH_ALGO_80211_OPEN;
        row.dot11DefaultCipherAlgorithm = DOT11_CIPHER_ALGO_NONE; return row;
    }
    void current_from(const WLAN_AVAILABLE_NETWORK& row) {
        current = {}; current.isState = wlan_interface_state_connected;
        current.wlanConnectionMode = row.bSecurityEnabled ? wlan_connection_mode_profile : wlan_connection_mode_temporary_profile;
        std::copy_n(row.strProfileName, WLAN_MAX_NAME_LENGTH, current.strProfileName);
        current.wlanAssociationAttributes.dot11Ssid = row.dot11Ssid;
        current.wlanAssociationAttributes.dot11BssType = row.dot11BssType;
        current.wlanSecurityAttributes.bSecurityEnabled = row.bSecurityEnabled;
        current.wlanSecurityAttributes.dot11AuthAlgorithm = row.dot11DefaultAuthAlgorithm;
        current.wlanSecurityAttributes.dot11CipherAlgorithm = row.dot11DefaultCipherAlgorithm;
    }
    void* allocate(std::size_t size) {
        void* memory = std::calloc(1, size);
        if (!memory) throw std::bad_alloc();
        allocations.insert(memory); return memory;
    }
    win::WifiNativeTestHooks hooks() {
        win::WifiNativeTestHooks hooks;
        hooks.physical_state = [this] { ++gate_calls; return gate ? gate(gate_calls) : wifi::PhysicalState::disconnected; };
        hooks.power_state = [] { return std::optional<bool>(true); };
        hooks.register_notification = [this](DWORD source, WLAN_NOTIFICATION_CALLBACK handler, void* opaque) -> DWORD {
            ++registers; callback = source == WLAN_NOTIFICATION_SOURCE_NONE ? nullptr : handler;
            context = opaque; return ERROR_SUCCESS;
        };
        hooks.scan = [this](const GUID& selected, const DOT11_SSID& target) -> DWORD {
            ++scans; exact_guid &= std::memcmp(&selected, &guid, sizeof guid) == 0;
            exact_ssid &= target.uSSIDLength == ssid.size() && std::memcmp(target.ucSSID, ssid.data(), ssid.size()) == 0;
            if (callback) {
                WLAN_NOTIFICATION_DATA message{}; message.NotificationSource = WLAN_NOTIFICATION_SOURCE_ACM;
                message.NotificationCode = wlan_notification_acm_scan_complete; message.InterfaceGuid = selected;
                callback(&message, context);
            }
            return ERROR_SUCCESS;
        };
        hooks.available_networks = [this](const GUID& selected, WLAN_AVAILABLE_NETWORK_LIST** output) -> DWORD {
            exact_guid &= std::memcmp(&selected, &guid, sizeof guid) == 0;
            ++lists; if (before_list) before_list(lists);
            if (list_error != ERROR_SUCCESS) return list_error;
            const auto bytes = std::max(sizeof(WLAN_AVAILABLE_NETWORK_LIST), offsetof(WLAN_AVAILABLE_NETWORK_LIST, Network) + rows.size() * sizeof(WLAN_AVAILABLE_NETWORK));
            auto* list = static_cast<WLAN_AVAILABLE_NETWORK_LIST*>(allocate(bytes)); list->dwNumberOfItems = static_cast<DWORD>(rows.size());
            for (std::size_t i = 0; i < rows.size(); ++i) list->Network[i] = rows[i];
            *output = list; return ERROR_SUCCESS;
        };
        hooks.saved_security = [this](std::vector<win::WifiSavedSecurity>& output) {
            ++security_queries;
            output = saved_security;
            if (during_security) during_security();
            return security_error;
        };
        hooks.connect = [this](const GUID& selected, const WLAN_CONNECTION_PARAMETERS& plan) -> DWORD {
            ++connects; exact_guid &= std::memcmp(&selected, &guid, sizeof guid) == 0;
            captured_mode = plan.wlanConnectionMode; captured_bss = plan.dot11BssType;
            captured_flags = plan.dwFlags; captured_bssid_list = plan.pDesiredBssidList != nullptr;
            captured_profile = plan.strProfile ? plan.strProfile : L"";
            if (plan.pDot11Ssid && plan.pDot11Ssid->uSSIDLength <= DOT11_SSID_MAX_LENGTH)
                captured_ssid.assign(reinterpret_cast<const char*>(plan.pDot11Ssid->ucSSID), plan.pDot11Ssid->uSSIDLength);
            if (during_connect) during_connect();
            return connect_error;
        };
        hooks.interfaces = [this](WLAN_INTERFACE_INFO_LIST** output) -> DWORD {
            if (enum_error != ERROR_SUCCESS) return enum_error;
            const std::size_t count = other_connected ? 2 : 1;
            const auto bytes = offsetof(WLAN_INTERFACE_INFO_LIST, InterfaceInfo) + count * sizeof(WLAN_INTERFACE_INFO);
            auto* list = static_cast<WLAN_INTERFACE_INFO_LIST*>(allocate(bytes)); list->dwNumberOfItems = static_cast<DWORD>(count);
            list->InterfaceInfo[0].InterfaceGuid = guid;
            list->InterfaceInfo[0].isState = accepted_pending ? wlan_interface_state_associating : wlan_interface_state_connected;
            if (other_connected) { list->InterfaceInfo[1].InterfaceGuid.Data1 = 999; list->InterfaceInfo[1].isState = wlan_interface_state_connected; }
            *output = list; return ERROR_SUCCESS;
        };
        hooks.current_connection = [this](const GUID& selected, DWORD* size, void** output) -> DWORD {
            ++queries; exact_guid &= std::memcmp(&selected, &guid, sizeof guid) == 0;
            if (during_query) during_query();
            if (query_error != ERROR_SUCCESS) return query_error;
            auto* result = static_cast<WLAN_CONNECTION_ATTRIBUTES*>(allocate(sizeof current)); *result = current;
            *size = sizeof current; *output = result; return ERROR_SUCCESS;
        };
        hooks.free_memory = [this](void* memory) { if (allocations.erase(memory)) std::free(memory); else check(false, "each injected SDK allocation is freed exactly once"); };
        hooks.wait = [this](const CancelToken&) { ++waits; if (during_wait) during_wait(); };
        return hooks;
    }
    std::unique_ptr<wifi::Radio> radio() { return win::make_wifi_native_radio_for_testing(guid, hooks()); }
    wifi::ScanCandidate selected(wifi::Radio& radio, const CancelToken& token) {
        const auto found = radio.scan(ssid, token);
        check(found.networks.size() == 1 && found.networks.front().saved_profile && found.networks.front().protected_network && !found.networks.front().open,
            "visible protected saved-profile metadata becomes an opaque secure candidate");
        return found.networks.empty() ? wifi::ScanCandidate{} : found.networks.front();
    }
};
}

int main() {
    {
        Fixture f; f.list_error = ERROR_BUSY;
        auto radio = f.radio();
        check(wifi::recover(*radio, {{"01234567", f.ssid, "Fixture campus"}}, false, CancelToken{}) == wifi::Result::busy &&
            f.scans == 1 && f.lists == 1 && f.connects == 0, "Windows busy is separate from no visible networks");
    }
    {
        Fixture f; auto radio = f.radio(); CancelToken token; const auto candidate = f.selected(*radio, token);
        check(candidate.interface_key != f.ssid && candidate.interface_key.find("Fixture") == std::string::npos,
            "profile and SSID values are not used as the candidate's opaque lookup key");
        check(radio->associate_profile(candidate, token) == wifi::Result::joined && f.connects == 1 && f.lists == 2 && f.queries == 1,
            "exact scan metadata is revalidated before one saved-profile request and its actual connection verification");
        check(f.captured_mode == wlan_connection_mode_profile && f.captured_profile == f.profile && f.captured_ssid == f.ssid &&
            f.captured_flags == 0 && !f.captured_bssid_list && f.captured_bss == dot11_BSS_type_infrastructure && f.exact_guid && f.exact_ssid,
            "WlanConnect uses the exact saved profile, selected GUID and explicit SSID with zero policy-changing flags");
        check(f.gate_calls == 2 && f.security_queries == 0 && f.allocations.empty(),
            "saved profiles keep both physical gates, release all SDK results, and skip the OPEN-only inventory check");
    }
    for (const std::string change : {"deleted", "renamed", "name-case", "auth", "cipher", "security", "has-profile", "connectable"}) {
        Fixture f; auto radio = f.radio(); CancelToken token; const auto candidate = f.selected(*radio, token);
        f.before_list = [&](int call) {
            if (call != 2) return;
            if (change == "deleted") f.rows.clear();
            else if (change == "renamed") set_name(f.rows[0].strProfileName, L"Renamed fixture profile");
            else if (change == "name-case") set_name(f.rows[0].strProfileName, L"fixture saved campus");
            else if (change == "auth") f.rows[0].dot11DefaultAuthAlgorithm = DOT11_AUTH_ALGO_RSNA;
            else if (change == "cipher") f.rows[0].dot11DefaultCipherAlgorithm = DOT11_CIPHER_ALGO_TKIP;
            else if (change == "security") f.rows[0].bSecurityEnabled = FALSE;
            else if (change == "has-profile") f.rows[0].dwFlags = 0;
            else f.rows[0].bNetworkConnectable = FALSE;
        };
        check(radio->associate_profile(candidate, token) == wifi::Result::systemConnectionRequired && f.connects == 0 && f.allocations.empty(),
            "deleted, renamed or changed saved-network metadata stops before WlanConnect without falling back to OPEN");
    }
    for (const std::string missing : {"flag", "empty", "unterminated", "unconnectable", "non-infrastructure"}) {
        Fixture f;
        if (missing == "flag") f.rows[0].dwFlags = 0;
        else if (missing == "empty") set_name(f.rows[0].strProfileName, L"");
        else if (missing == "unterminated") std::fill_n(f.rows[0].strProfileName, WLAN_MAX_NAME_LENGTH, L'x');
        else if (missing == "unconnectable") f.rows[0].bNetworkConnectable = FALSE;
        else f.rows[0].dot11BssType = dot11_BSS_type_independent;
        auto radio = f.radio(); CancelToken token; const auto result = radio->scan(f.ssid, token);
        check((result.networks.empty() || !result.networks.front().saved_profile) && f.connects == 0 && f.allocations.empty(),
            "only connectable infrastructure rows with a bounded nonempty saved-profile name are eligible");
    }
    {
        Fixture f; f.rows = {f.secure(L"First fixture profile"), f.secure(L"Second fixture profile")};
        f.current_from(f.rows[1]); auto radio = f.radio(); CancelToken token; const auto result = radio->scan(f.ssid, token);
        check(result.networks.size() == 2 && result.networks[0].interface_key != result.networks[1].interface_key,
            "same-SSID saved profiles retain distinct opaque cache entries");
        check(result.networks.size() == 2 && radio->associate_profile(result.networks[1], token) == wifi::Result::joined &&
            f.captured_profile == L"Second fixture profile", "association uses the selected metadata profile instead of guessing from the SSID");
    }
    for (const std::string stop : {"cancel-before", "cancel-after-list", "cancel-final-gate", "other-physical", "unknown-physical", "permission"}) {
        Fixture f; auto radio = f.radio(); CancelToken token; const auto candidate = f.selected(*radio, token);
        wifi::Result expected = wifi::Result::cancelled;
        if (stop == "cancel-before") token.cancel();
        else if (stop == "cancel-after-list") f.before_list = [&](int call) { if (call == 2) token.cancel(); };
        else if (stop == "cancel-final-gate") f.gate = [&](int call) { if (call == 2) token.cancel(); return wifi::PhysicalState::disconnected; };
        else if (stop == "other-physical") { expected = wifi::Result::alreadyConnected; f.gate = [](int) { return wifi::PhysicalState::connected; }; }
        else if (stop == "unknown-physical") { expected = wifi::Result::connectionUnclear; f.gate = [](int) { return wifi::PhysicalState::unknown; }; }
        else { expected = wifi::Result::permissionRequired; f.list_error = ERROR_ACCESS_DENIED; }
        check(radio->associate_profile(candidate, token) == expected && f.connects == 0 && f.allocations.empty(),
            "cancellation, existing physical connections and metadata permission failures reject a saved-profile request before submission");
    }
    for (const std::string change : {"ssid", "profile", "security", "auth", "cipher", "other-interface", "query-permission", "connect-permission", "late-cancel", "connect-cancelled-permission", "accepted-only"}) {
        Fixture f; auto radio = f.radio(); CancelToken token; const auto candidate = f.selected(*radio, token);
        wifi::Result expected = wifi::Result::connectionUnclear;
        if (change == "ssid") set_ssid(f.current.wlanAssociationAttributes.dot11Ssid, "Other-fixture-WiFi");
        else if (change == "profile") set_name(f.current.strProfileName, L"Other fixture profile");
        else if (change == "security") f.current.wlanSecurityAttributes.bSecurityEnabled = FALSE;
        else if (change == "auth") f.current.wlanSecurityAttributes.dot11AuthAlgorithm = DOT11_AUTH_ALGO_RSNA;
        else if (change == "cipher") f.current.wlanSecurityAttributes.dot11CipherAlgorithm = DOT11_CIPHER_ALGO_TKIP;
        else if (change == "other-interface") f.other_connected = true;
        else if (change == "query-permission") { expected = wifi::Result::permissionRequired; f.query_error = ERROR_ACCESS_DENIED; }
        else if (change == "connect-permission") { expected = wifi::Result::permissionRequired; f.connect_error = ERROR_ACCESS_DENIED; }
        else if (change == "late-cancel") { expected = wifi::Result::cancelled; f.during_query = [&] { token.cancel(); }; }
        else if (change == "connect-cancelled-permission") {
            expected = wifi::Result::cancelled; f.connect_error = ERROR_ACCESS_DENIED; f.during_connect = [&] { token.cancel(); };
        }
        else { expected = wifi::Result::failed; f.accepted_pending = true; }
        check(radio->associate_profile(candidate, token) == expected && f.connects == 1 && f.allocations.empty(),
            "accepted requests, foreign connections, security changes, permission failures and late success cannot be reported as a verified join");
    }
    {
        Fixture f; auto radio = f.radio(); CancelToken token; auto candidate = f.selected(*radio, token);
        candidate.valid_until = 1;
        check(radio->associate_profile(candidate, token) == wifi::Result::cancelled && f.connects == 0 && f.allocations.empty(),
            "an expired memory cannot reach the final Windows association call");
    }
    {
        Fixture f; auto radio = f.radio(); CancelToken token; const auto old = f.selected(*radio, token);
        (void)radio->scan(f.ssid, token);
        check(radio->associate_profile(old, token) == wifi::Result::cancelled && f.connects == 0,
            "a candidate from a previous scan cannot be replayed through the new cache generation");
    }
    for (const bool saved : {true, false}) {
        Fixture f; auto secure = f.secure(); if (!saved) secure.dwFlags = 0;
        f.rows = {f.open_row(), secure}; auto radio = f.radio(); CancelToken token;
        const auto result = wifi::recover(*radio, {{"fixture-id", f.ssid, "Fixture campus"}}, false, token);
        check((saved ? result == wifi::Result::joined && f.connects == 1 && f.captured_mode == wlan_connection_mode_profile
                     : result == wifi::Result::systemConnectionRequired && f.connects == 0) && f.allocations.empty(),
            "the actual recovery selector prefers a protected saved profile over stronger OPEN and never downgrades an unsaved protected target");
    }
    {
        Fixture f; f.rows = {f.open_row()}; f.current_from(f.rows[0]);
        auto radio = f.radio(); CancelToken token; const auto result = radio->scan(f.ssid, token);
        check(result.networks.size() == 1 && result.networks[0].open && !result.networks[0].saved_profile &&
            radio->associate_open(result.networks[0], token) == wifi::Result::joined && f.captured_mode == wlan_connection_mode_temporary_profile &&
            f.captured_ssid == f.ssid && f.captured_flags == 0, "OPEN/NONE recovery keeps its temporary manual profile and verifies the actual target");
    }
    {
        Fixture f; f.rows = {f.open_row()}; f.current_from(f.rows.front());
        f.saved_security = {{f.ssid, Authentication::Open80211, Encryption::None},
                            {f.ssid, Authentication::RsnaPsk, Encryption::Ccmp}};
        for (int round = 1; round <= 2; ++round) {
            auto radio = f.radio();
            const auto result = wifi::recover(*radio, {{"fixture-id", f.ssid, "Fixture campus"}}, false, CancelToken{});
            check(result == wifi::Result::systemConnectionRequired && f.scans == round && f.lists == round * 2 &&
                f.security_queries == round && f.connects == 0 && f.allocations.empty(),
                "a saved protected SSID absent from every visible list blocks OPEN across independent recovery rounds");
        }
        f.rows.push_back(f.secure()); f.current_from(f.rows.back());
        auto radio = f.radio();
        check(wifi::recover(*radio, {{"fixture-id", f.ssid, "Fixture campus"}}, false, CancelToken{}) == wifi::Result::joined &&
            f.connects == 1 && f.captured_mode == wlan_connection_mode_profile && f.security_queries == 2,
            "the returning protected network still joins using its exact saved profile");
    }
    for (const std::string source : {"unsaved", "deleted", "inventory", "recheck"}) {
        Fixture f;
        wifi::Schedule schedule;
        const auto round = [&](double now) {
            schedule.update({{"fixture-id", f.ssid, "Fixture campus"}}, true, false, true, false, false);
            auto request = schedule.begin(now);
            if (!request) return wifi::Result::cancelled;
            auto radio = f.radio();
            const auto result = wifi::recover(*radio, request->networks, request->power_on, request->token);
            schedule.finish(result, now);
            return result;
        };
        if (source == "unsaved") f.rows.front().dwFlags = 0;
        else if (source == "deleted") f.before_list = [&](int call) { if (call == 2) f.rows.clear(); };
        else {
            f.rows = {f.open_row()}; f.current_from(f.rows.front());
            if (source == "inventory") f.saved_security = {{f.ssid, Authentication::RsnaPsk, Encryption::Ccmp}};
            else f.before_list = [&](int call) { if (call == 2) f.rows.push_back(f.secure()); };
        }
        check(round(0) == wifi::Result::systemConnectionRequired && f.connects == 0 &&
              f.security_queries == (source == "inventory" ? 1 : 0),
              "protected scan, deleted profile, independent inventory and final recheck each prevent initial OPEN admission");
        f.before_list = {};
        f.saved_security.clear();
        f.rows = {f.open_row()}; f.current_from(f.rows.front());
        check(round(300) == wifi::Result::systemConnectionRequired && f.scans == 2 &&
              !f.connects && f.allocations.empty(),
              "fresh radio seeing only OPEN and an empty successful saved inventory cannot downgrade the selected record");
        f.rows.push_back(f.secure()); f.current_from(f.rows.back());
        check(round(600) == wifi::Result::joined && f.connects == 1 && f.allocations.empty() &&
              f.captured_mode == wlan_connection_mode_profile && f.captured_profile == f.profile,
              "returning encryption can still use the revalidated original Windows profile");
    }
    {
        Fixture f;
        f.current_from(f.open_row());
        f.before_list = [&](int call) { f.rows = {call == 1 ? f.secure() : f.open_row()}; };
        auto radio = f.radio();
        check(wifi::recover(*radio, {{"fixture-a", "Fixture-A", "A"}, {"fixture-b", f.ssid, "B"}}, false, CancelToken{}) ==
            wifi::Result::systemConnectionRequired && f.scans == 2 && f.lists == 2 && !f.connects &&
            !f.security_queries && f.allocations.empty(),
            "a standalone recovery also remembers a protected sibling within that one request");
    }
    for (const std::string phase : {"scan", "recheck", "cancel", "same-round", "other-case", "prefix", "expired",
                                    "open", "ad-hoc", "replaced"}) {
        Fixture f;
        wifi::Schedule schedule;
        wifi::Network first{"fixture-a", "Fixture-A", "A"};
        wifi::Network second{"fixture-b", f.ssid, "B"};
        if (phase == "expired") second.valid_until = 0;
        schedule.update({first, second}, true, false, true, false, false);
        auto request = schedule.begin(0);
        if (!request) { check(false, "multiple target fixture did not start"); continue; }
        auto a = f.secure(); set_ssid(a.dot11Ssid, first.ssid);
        auto b = phase == "open" ? f.open_row() : f.secure();
        b.dwFlags = 0; b.bNetworkConnectable = FALSE;
        if (phase == "other-case") set_ssid(b.dot11Ssid, "szu-fixture-secure");
        if (phase == "prefix") set_ssid(b.dot11Ssid, f.ssid + "2");
        if (phase == "ad-hoc") b.dot11BssType = dot11_BSS_type_independent;
        f.current_from(phase == "same-round" ? f.open_row() : a);
        f.before_list = [&](int call) {
            if (phase == "same-round") f.rows = {call == 1 ? b : f.open_row()};
            else {
                f.rows = {a};
                if (call == (phase == "recheck" ? 2 : 1)) f.rows.push_back(b);
            }
            if (phase == "cancel") schedule.cancel_search(1);
        };
        auto radio = f.radio();
        const auto result = wifi::recover(*radio, request->networks, false, request->token);
        schedule.finish(result, 1);
        if (phase == "same-round") {
            check(result == wifi::Result::systemConnectionRequired && f.scans == 2 && f.lists == 2 &&
                !f.connects && !f.security_queries && f.allocations.empty(),
                "a protected second target seen in the first scan blocks OPEN later in that round");
            continue;
        }
        const bool cancelled = phase == "cancel";
        check(result == (cancelled ? wifi::Result::cancelled : wifi::Result::joined) && f.scans == 1 &&
            f.lists == (cancelled ? 1 : 2) && f.connects == (cancelled ? 0 : 1) &&
            (cancelled || f.captured_ssid == first.ssid) && !f.security_queries && f.allocations.empty(),
            "other selected rows are never candidates for the current scan or a cancelled association");
        const int previous = f.connects;
        f.before_list = {};
        f.rows = {f.open_row()}; f.current_from(f.rows.front());
        second.valid_until.reset();
        if (phase == "replaced") second.id = "replacement-b";
        schedule.update({second}, true, false, true, false, false);
        auto next = schedule.begin(300);
        auto fresh = f.radio();
        const bool protected_target = phase == "scan" || phase == "recheck" || cancelled;
        check(next && wifi::recover(*fresh, next->networks, false, next->token) ==
            (protected_target ? wifi::Result::systemConnectionRequired : wifi::Result::joined) &&
            f.connects == previous + (protected_target ? 0 : 1) && f.security_queries == (protected_target ? 0 : 1) &&
            f.allocations.empty(), cancelled ? "a returned cancelled list also protects the other selected target" :
            phase == "recheck" ? "a sibling observed at recheck cannot silently downgrade on a new radio" :
            phase == "scan" ? "a sibling observed at scan cannot silently downgrade on a new radio" :
            "unrelated, expired, replaced and OPEN observations do not restrict a legitimate target");
    }
    for (const std::string source : {"protected-b", "anonymous-first", "anonymous-last", "anonymous-only",
                                     "unrelated", "open-b"}) {
        Fixture f;
        wifi::Schedule schedule;
        const wifi::Network first{"fixture-a", "Fixture-A", "A"};
        const wifi::Network second{"fixture-b", f.ssid, "B"};
        schedule.update({first, second}, true, false, true, false, false);
        const auto round = [&](double now) {
            const auto request = schedule.begin(now);
            if (!request) return wifi::Result::cancelled;
            auto radio = f.radio();
            const auto result = wifi::recover(*radio, request->networks, false, request->token);
            schedule.finish(result, now);
            return result;
        };
        auto a = f.open_row(); set_ssid(a.dot11Ssid, first.ssid);
        f.rows = {a}; f.current_from(a);
        const win::WifiSavedSecurity protected_b{second.ssid, Authentication::RsnaPsk, Encryption::Ccmp};
        const win::WifiSavedSecurity anonymous{"", Authentication::RsnaPsk, Encryption::Ccmp};
        if (source == "protected-b") f.saved_security = {protected_b};
        else if (source == "anonymous-first") f.saved_security = {anonymous, protected_b};
        else if (source == "anonymous-last") f.saved_security = {protected_b, anonymous};
        else if (source == "anonymous-only") f.saved_security = {anonymous};
        else if (source == "unrelated") f.saved_security = {
            {second.ssid + "2", Authentication::RsnaPsk, Encryption::Ccmp},
            {"szu-fixture-secure", Authentication::RsnaPsk, Encryption::Ccmp}};
        else f.saved_security = {{second.ssid, Authentication::Open80211, Encryption::None}};
        const bool blocked_a = source == "anonymous-first" || source == "anonymous-last" || source == "anonymous-only";
        const bool protected_target = source == "protected-b" || source == "anonymous-first" || source == "anonymous-last";
        f.connect_error = ERROR_GEN_FAILURE;
        check(round(0) == (blocked_a ? wifi::Result::systemConnectionRequired : wifi::Result::failed) &&
              f.scans == 2 && f.lists == 3 && f.security_queries == 1 && f.connects == (blocked_a ? 0 : 1) &&
              (blocked_a || (f.captured_ssid == first.ssid && f.captured_mode == wlan_connection_mode_temporary_profile)) &&
              f.allocations.empty(), "only A is visible and anonymous saved security blocks its OPEN attempt in either order");
        const int previous = f.connects;
        f.connect_error = ERROR_SUCCESS;
        f.saved_security.clear();
        f.rows = {f.open_row()}; f.current_from(f.rows.front());
        check(round(300) == (protected_target ? wifi::Result::systemConnectionRequired : wifi::Result::joined) &&
              f.connects == previous + (protected_target ? 0 : 1) && f.security_queries == (protected_target ? 1 : 2) &&
              (protected_target || f.captured_ssid == second.ssid) && f.allocations.empty(),
              source == "anonymous-first" ? "an earlier anonymous conflict cannot hide the later protected B inventory entry" :
              source == "anonymous-last" ? "a later anonymous conflict cannot discard the earlier protected B inventory entry" :
              protected_target ? "after A fails, deleted inventory-only protected B cannot join as OPEN on a fresh radio" :
              "anonymous, unrelated and confirmed OPEN inventory entries do not permanently block B");
        const int after_b = f.connects;
        f.rows = {a}; f.current_from(a);
        check(round(600) == wifi::Result::joined && f.captured_ssid == first.ssid &&
              f.connects == after_b + 1 && f.allocations.empty(),
              "inventory-only protection of B never sticks to the original OPEN target A");
    }
    for (const std::string issue : {"denied", "unsupported", "unknown-auth", "unknown-cipher", "secure-before", "secure-after",
                                    "protected-auth", "protected-cipher", "auth-failed-secure", "cipher-failed-secure",
                                    "auth-denied", "cipher-denied", "auth-unsupported", "cipher-unsupported"}) {
        Fixture f;
        wifi::Schedule schedule;
        const wifi::Network first{"fixture-a", "Fixture-A", "A"}, second{"fixture-b", f.ssid, "B"};
        schedule.update({first, second}, true, false, true, false, false);
        const auto run = [&](double now) {
            auto request = schedule.begin(now);
            if (!request) return wifi::Result::cancelled;
            auto radio = f.radio();
            const auto result = wifi::recover(*radio, request->networks, false, request->token);
            schedule.finish(result, now);
            return result;
        };
        auto a = f.open_row();
        set_ssid(a.dot11Ssid, first.ssid);
        f.before_list = [&](int call) { f.rows = {call <= 2 ? a : f.open_row()}; };
        f.connect_error = ERROR_GEN_FAILURE;
        const win::WifiSavedSecurity secure{second.ssid, Authentication::RsnaPsk, Encryption::Ccmp};
        const win::WifiSavedSecurity denied{second.ssid, Authentication::Unknown, Encryption::Unknown, ERROR_ACCESS_DENIED};
        f.saved_security = {denied};
        if (issue == "unsupported") f.saved_security.front().security_status = ERROR_NOT_SUPPORTED;
        if (issue == "unknown-auth") f.saved_security = {{second.ssid, Authentication::Unknown, Encryption::None}};
        if (issue == "unknown-cipher") f.saved_security = {{second.ssid, Authentication::Open80211, Encryption::Unknown}};
        if (issue == "secure-before") f.saved_security = {secure, denied};
        if (issue == "secure-after") f.saved_security = {denied, secure};
        if (issue == "protected-auth") f.saved_security = {{second.ssid, Authentication::RsnaPsk, Encryption::Unknown}};
        if (issue == "protected-cipher") f.saved_security = {{second.ssid, Authentication::Unknown, Encryption::Ccmp}};
        const bool auth_failed = issue.starts_with("auth-"), cipher_failed = issue.starts_with("cipher-");
        const bool secure_peer = issue.ends_with("-secure");
        const bool denied_property = issue.ends_with("-denied");
        if (auth_failed || cipher_failed) {
            // A failed property carries a misleading value. Only the successful peer counts.
            auto row = secure;
            const DWORD error = issue.ends_with("-unsupported") ? ERROR_NOT_SUPPORTED : ERROR_ACCESS_DENIED;
            if (auth_failed) {
                row.auth_status = error;
                if (!secure_peer) row.encryption = Encryption::None;
            } else {
                row.encryption_status = error;
                if (!secure_peer) row.auth = Authentication::Open80211;
            }
            f.saved_security = {row};
        }
        f.during_security = [&] { f.saved_security.clear(); };
        const auto result = run(0);
        check(result == (issue == "denied" || denied_property ? wifi::Result::permissionRequired : wifi::Result::failed) &&
              f.scans == 2 && f.connects == 1 && f.captured_ssid == first.ssid && f.allocations.empty(),
              "an unreadable sibling cannot block A or permit temporary OPEN for B later in the same round");
        f.before_list = {}; f.during_security = {};
        f.connect_error = ERROR_SUCCESS;
        f.rows = {f.open_row()}; f.current_from(f.rows.front());
        const int prior_queries = f.security_queries;
        const bool confirmed = secure_peer || issue == "secure-before" || issue == "secure-after" ||
            issue == "protected-auth" || issue == "protected-cipher";
        check(run(300) == (confirmed ? wifi::Result::systemConnectionRequired : wifi::Result::joined) &&
              f.connects == (confirmed ? 1 : 2) && f.allocations.empty() &&
              (confirmed || (f.security_queries > prior_queries && f.captured_ssid == second.ssid)),
              confirmed ? "a verified protected B survives other unreadable properties or rows in either order" :
              issue == "denied" ? "restored access to B is rechecked instead of caching a sibling access denial as security" :
              issue == "unsupported" ? "a transient sibling metadata failure cannot permanently bar B" :
              "unknown sibling authentication or encryption is not lasting proof of protection");
    }
    for (const bool anonymous : {false, true}) for (const DWORD error : {ERROR_ACCESS_DENIED, ERROR_NOT_SUPPORTED}) {
        Fixture f;
        wifi::Schedule schedule;
        schedule.update({{"fixture-b", f.ssid, "B"}}, true, false, true, false, false);
        f.rows = {f.open_row()}; f.current_from(f.rows.front());
        f.saved_security = {{anonymous ? "" : f.ssid, Authentication::Unknown, Encryption::Unknown, error}};
        auto radio = f.radio();
        const auto request = schedule.begin(0);
        if (!request) { check(false, "current inventory error fixture"); continue; }
        const auto result = wifi::recover(*radio, request->networks, false, request->token);
        check(result == (error == ERROR_ACCESS_DENIED ? wifi::Result::permissionRequired : wifi::Result::systemConnectionRequired) &&
              !f.connects && f.security_queries == 1 && f.allocations.empty(),
              "current or unidentified profile read errors block the attempt and preserve the permission result");
        schedule.finish(result, 0);
        f.saved_security.clear();
        const auto next = schedule.begin(300);
        check(next && wifi::recover(*radio, next->networks, false, next->token) == wifi::Result::joined &&
              f.connects == 1 && f.security_queries == 2 && f.allocations.empty(),
              "a fresh inventory releases a temporary current or anonymous read failure even on the same radio");
    }
    for (const bool saved : {false, true}) {
        Fixture f;
        f.rows = {saved ? f.secure() : f.open_row()};
        f.current_from(f.rows.front());
        wifi::Schedule schedule;
        schedule.update({{"fixture-final", f.ssid, "Fixture campus"}}, true, false, true, false, false);
        const auto request = schedule.begin(0);
        if (!request || request->networks.empty() || !request->networks.front().live_until) {
            check(false, "scheduled association must retain its live deadline"); continue;
        }
        f.gate = [&](int call) {
            if (call == 6) request->networks.front().live_until->store(0);
            return wifi::PhysicalState::disconnected;
        };
        auto radio = f.radio();
        const auto result = wifi::recover(*radio, request->networks, false, request->token);
        check(result == wifi::Result::cancelled && !request->token.cancelled() && f.gate_calls == 6 &&
              f.lists == 2 && f.security_queries == (saved ? 0 : 1) && !f.connects && !f.queries && f.allocations.empty(),
              saved ? "a deadline shortened at final admission blocks the saved profile before token cancellation" :
              "a deadline shortened at final admission blocks temporary OPEN before token cancellation");
    }
    for (const bool inventory : {false, true}) {
        Fixture f;
        wifi::Schedule schedule;
        const wifi::Network first{"fixture-a", "Fixture-A", "A"};
        wifi::Network second{"fixture-b", f.ssid, "B"};
        schedule.update({first, second}, true, false, true, false, false);
        const auto request = schedule.begin(0);
        if (!request) { check(false, "in-flight expiry fixture"); continue; }
        auto a = f.open_row(); set_ssid(a.dot11Ssid, first.ssid);
        f.rows = {a}; f.current_from(a);
        const auto expire = [&] {
            second.valid_until = 0;
            schedule.update({first, second}, true, false, true, false, false);
        };
        if (inventory) {
            f.saved_security = {{second.ssid, Authentication::RsnaPsk, Encryption::Ccmp}};
            f.during_security = expire;
        } else {
            f.rows.push_back(f.secure());
            f.before_list = [&](int call) { if (call == 1) expire(); };
        }
        auto radio = f.radio();
        const auto result = wifi::recover(*radio, request->networks, false, request->token);
        schedule.finish(result, 1);
        check(result == wifi::Result::cancelled && request->token.cancelled() && !f.connects && f.allocations.empty(),
              "shortening B's live authorization revokes the pending scan or saved-profile request");
        f.before_list = {}; f.during_security = {}; f.saved_security.clear();
        f.rows = {f.open_row()}; f.current_from(f.rows.front());
        second.valid_until.reset();
        schedule.update({second}, true, false, true, false, false);
        const auto retry = schedule.begin(300);
        auto fresh = f.radio();
        check(retry && wifi::recover(*fresh, retry->networks, false, retry->token) == wifi::Result::joined &&
              f.captured_ssid == second.ssid && f.allocations.empty(),
              inventory ? "saved metadata returned after expiry cannot mark a subsequently reauthorized B" :
              "scan metadata returned after expiry cannot mark a subsequently reauthorized B");
    }
    for (const std::string phase : {"scan", "free", "gate", "recheck", "inventory", "other", "open", "denied"}) {
        Fixture f;
        wifi::Schedule schedule;
        schedule.update({{"fixture-id", f.ssid, "Fixture campus"}}, true, false, true, false, false);
        const auto request = schedule.begin(0);
        if (!request) { check(false, "interrupted native scan fixture did not start"); continue; }
        if (phase == "recheck" || phase == "inventory" || phase == "open") f.rows = {f.open_row()};
        if (phase == "other") set_ssid(f.rows.front().dot11Ssid, "other-campus");
        if (phase == "denied") f.list_error = ERROR_ACCESS_DENIED;
        if (phase == "gate") f.gate = [&](int call) {
            if (call == 3) schedule.cancel_search(1);
            return wifi::PhysicalState::disconnected;
        };
        if (phase == "inventory") {
            f.saved_security = {{f.ssid, Authentication::RsnaPsk, Encryption::Ccmp}};
            f.during_security = [&] { schedule.cancel_search(1); };
        }
        f.before_list = [&](int call) {
            if (phase == "scan" || phase == "other" || phase == "open" || phase == "denied") schedule.cancel_search(1);
            if (phase == "recheck" && call == 2) {
                f.rows.push_back(f.secure());
                schedule.cancel_search(1);
            }
        };
        auto hooks = f.hooks();
        if (phase == "free") hooks.free_memory = [&, release = hooks.free_memory](void* data) {
            release(data);
            schedule.cancel_search(1);
        };
        auto radio = win::make_wifi_native_radio_for_testing(f.guid, std::move(hooks));
        const auto result = wifi::recover(*radio, request->networks, false, request->token);
        schedule.finish(result, 1);
        check(result == wifi::Result::cancelled && f.connects == 0 && f.allocations.empty() && schedule.can_retry() &&
              f.lists == (phase == "recheck" || phase == "inventory" ? 2 : 1) &&
              f.security_queries == (phase == "inventory" ? 1 : 0),
              "a cancelled scan or recheck does not submit, hold a list or request additional information");
        f.before_list = {}; f.gate = {}; f.during_security = {};
        f.saved_security.clear(); f.list_error = ERROR_SUCCESS;
        f.rows = {f.open_row()}; f.current_from(f.rows.front());
        const auto retry = schedule.begin(2, true);
        auto fresh_radio = f.radio();
        const bool protected_name = phase != "other" && phase != "open" && phase != "denied";
        check(retry && wifi::recover(*fresh_radio, retry->networks, false, retry->token) ==
            (protected_name ? wifi::Result::systemConnectionRequired : wifi::Result::joined) &&
            f.connects == (protected_name ? 0 : 1) && f.allocations.empty(),
            "retry retains only exact protected observations from successful metadata reads");
    }
    for (const std::string change : {"other", "same-open", "unknown-ssid", "unknown-auth", "unknown-cipher", "wep", "owe",
                                     "wpa3", "auth-only", "permission", "failed", "cancel", "missing-hook"}) {
        Fixture f; f.rows = {f.open_row()}; f.current_from(f.rows.front());
        CancelToken token;
        auto expected = wifi::Result::systemConnectionRequired;
        if (change == "other" || change == "same-open") {
            f.saved_security = {{"Other-fixture-WiFi", Authentication::Rsna, Encryption::Ccmp},
                                {f.ssid + "2", Authentication::WpaPsk, Encryption::Tkip}};
            if (change == "same-open") f.saved_security.push_back({f.ssid, Authentication::Open80211, Encryption::None});
            expected = wifi::Result::joined;
        } else if (change == "unknown-ssid") f.saved_security = {{"", Authentication::RsnaPsk, Encryption::Ccmp}};
        else if (change == "unknown-auth") f.saved_security = {{f.ssid, Authentication::Unknown, Encryption::None}};
        else if (change == "unknown-cipher") f.saved_security = {{f.ssid, Authentication::Open80211, Encryption::Unknown}};
        else if (change == "wep") f.saved_security = {{f.ssid, Authentication::Open80211, Encryption::Wep}};
        else if (change == "owe") f.saved_security = {{f.ssid, Authentication::Owe, Encryption::Ccmp}};
        else if (change == "wpa3") f.saved_security = {{f.ssid, Authentication::Wpa3Sae, Encryption::Gcmp}};
        else if (change == "auth-only") f.saved_security = {{f.ssid, Authentication::RsnaPsk, Encryption::None}};
        else if (change == "permission") { f.security_error = ERROR_ACCESS_DENIED; expected = wifi::Result::permissionRequired; }
        else if (change == "failed") f.security_error = ERROR_NOT_SUPPORTED;
        else if (change == "cancel") { f.during_security = [&] { token.cancel(); }; expected = wifi::Result::cancelled; }
        auto hooks = f.hooks();
        if (change == "missing-hook") hooks.saved_security = {};
        auto radio = win::make_wifi_native_radio_for_testing(f.guid, std::move(hooks));
        const auto result = wifi::recover(*radio, {{"fixture-id", f.ssid, "Fixture campus"}}, false, token);
        check(result == expected && f.allocations.empty() &&
            (expected == wifi::Result::joined ? f.connects == 1 && f.captured_mode == wlan_connection_mode_temporary_profile : !f.connects),
            "only an unobstructed OPEN candidate can join after saved metadata and cancellation checks");
    }
    {
        Fixture f; f.rows = {f.open_row()}; auto radio = f.radio(); CancelToken token; const auto result = radio->scan(f.ssid, token);
        f.rows.push_back(f.secure());
        check(result.networks.size() == 1 && radio->associate_open(result.networks[0], token) == wifi::Result::systemConnectionRequired && f.connects == 0,
            "a protected network discovered during final revalidation prevents a cached OPEN fallback in the same round");
    }
    {
        Fixture f; CancelToken token; token.cancel(); auto radio = f.radio();
        check(radio->scan(f.ssid, token).result == wifi::Result::cancelled && f.scans == 0 && f.lists == 0,
            "pre-cancelled scanning never calls an SDK operation");
        auto empty = win::make_wifi_native_radio_for_testing(f.guid, {});
        check(empty->physical_state() == wifi::PhysicalState::unknown && !empty->power_state() &&
            empty->scan(f.ssid, CancelToken{}).result == wifi::Result::failed,
            "missing injected operations fail closed without constructing a real WLAN handle or falling through to native calls");
    }
    std::printf("Native saved Wi-Fi profile recovery: %d checks, %d failures; no OS WLAN actions\n", checks, failures);
    return failures ? 1 : 0;
}
