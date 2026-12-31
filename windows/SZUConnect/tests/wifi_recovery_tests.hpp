#pragma once
#include "szu/wifi_recovery.hpp"
#include "test_support.hpp"

namespace wifitest {
struct Radio final : szu::wifi::Radio {
    szu::wifi::PhysicalState physical = szu::wifi::PhysicalState::disconnected;
    double clock = 0;
    double wall_now() const override { return clock; }
    std::optional<bool> powered = true;
    szu::wifi::Result power_result = szu::wifi::Result::poweredOn;
    szu::wifi::ScanResult scan_result;
    szu::wifi::Result join_result = szu::wifi::Result::joined;
    bool protected_recheck = false;
    bool protected_at_recheck() const override { return protected_recheck; }
    int states = 0, powers = 0, scans = 0, joins = 0, profile_joins = 0;
    std::string open_target, profile_target;
    std::vector<std::string> scanned;
    std::function<void()> before_state, during_scan, before_join;
    szu::wifi::PhysicalState physical_state() override { ++states; if (before_state) before_state(); return physical; }
    std::optional<bool> power_state() override { return powered; }
    szu::wifi::Result power_on(const szu::CancelToken&) override { ++powers; return power_result; }
    szu::wifi::ScanResult scan(const std::string& ssid, const szu::CancelToken&) override {
        ++scans; scanned.push_back(ssid); if (during_scan) during_scan(); return scan_result;
    }
    szu::wifi::Result associate_open(const szu::wifi::ScanCandidate& candidate, const szu::CancelToken&) override {
        ++joins; open_target = candidate.ssid; if (before_join) before_join(); return join_result;
    }
    szu::wifi::Result associate_profile(const szu::wifi::ScanCandidate& candidate, const szu::CancelToken&) override {
        ++profile_joins; profile_target = candidate.ssid; if (before_join) before_join(); return join_result;
    }
};
}
inline void run_wifi_recovery_tests(szutest::Harness& t) {
    using namespace szu;
    using namespace szu::wifi;
    t.begin("wifi-recovery-preferences");
    const Network one{"01234567", "SZU-fixture", "假校园 Wi-Fi"}, two{"89abcdef", "SZU-other", "另一假校园 Wi-Fi"};
    t.check(one.valid(), "valid local candidate");
    for (const auto& ssid : std::vector<std::string>{"", std::string(33, 'a'), "invalid\n", std::string("\xff")})
        t.check(!Network{"id", ssid, "label"}.valid(), "unsafe SSID is rejected rather than rewritten");
    const auto original = temporary_open_profile("SZU & <校园>\"'");
    t.check(original && original->find("<name>SZU &amp; &lt;校园&gt;&quot;&apos;</name>") != std::string::npos,
        "temporary connection name preserves the original UTF-8 SSID with XML escaping");
    const auto bytes = temporary_open_profile("SZU-fixture");
    t.check(bytes && bytes->find("<hex>535A552D66697874757265</hex>") != std::string::npos &&
        bytes->find("<connectionMode>manual</connectionMode>") != std::string::npos &&
        bytes->find("<authentication>open</authentication>") != std::string::npos &&
        bytes->find("temporary open campus") == std::string::npos && bytes->find("keyMaterial") == std::string::npos,
        "temporary profile keeps exact SSID bytes, OPEN/NONE manual semantics and no credential material");
    t.check(!temporary_open_profile("bad\n") && !temporary_open_profile(std::string(33, 'a')),
        "unsafe temporary profile names are rejected before XML generation");
    Preferences p;
    t.check(!p.auto_join && !p.power_on && p.selected(one), "fresh install defaults off, candidate consent remains separate");
    p.auto_join = true; p.excluded.insert(two.id); p.manual_names[one.id] = one.ssid;
    const auto text = p.encode();
    const auto decoded = text ? Preferences::decode(*text) : std::nullopt;
    t.check(decoded && decoded->auto_join && !decoded->power_on && decoded->selected(one) && !decoded->selected(two) &&
        decoded->manual_names == p.manual_names, "schema-1 round trip retains separate power permission and opt-outs");
    for (const auto& bad : std::vector<std::string>{"broken", "{}", "{\"schemaVersion\":2}", std::string(16385, ' '),
        R"({"schemaVersion":1,"autoJoinEnabled":true,"powerOnWhenDisconnected":false,"selections":[],"excludedNetworkIDs":["id","id"]})",
        R"({"schemaVersion":1,"autoJoinEnabled":true,"powerOnWhenDisconnected":false,"selections":[],"excludedNetworkIDs":[],"manualNetworkNames":{"id":"bad\n"}})"})
        t.check(!Preferences::decode(bad), "malformed or unsupported preferences fail closed");
    auto legacy = Preferences::decode("{\"schemaVersion\":1,\"autoJoinEnabled\":true,\"powerOnWhenDisconnected\":false,\"selections\":[{\"id\":\"" + one.id + "\",\"ssidDigest\":\"" + sha256_hex(one.ssid) + "\"}]}");
    t.check(legacy && legacy->selected(one) && !legacy->selected(two), "legacy exact id plus SSID digest selection retained");
    auto renamed = one; renamed.ssid = "unexpected";
    t.check(legacy && !legacy->selected(renamed), "renamed SSID cannot inherit old selection");
    t.check(legacy && !legacy->migrate({}), "empty context never broadens a legacy allowlist");
    t.check(legacy && legacy->migrate({one,two}) && legacy->selected(one) && !legacy->selected(two), "legacy migration preserves previous explicit choice");
    NetworkLabels labels;
    labels.update_automatic(one.id, {one.display_name,"wifi",one.ssid,false});
    labels.update_automatic(two.id, {"wired", "ethernet", {},false});
    MemoryRecord r1; r1.id = one.id; r1.proof_teaching = true;
    MemoryRecord r2; r2.id = two.id; r2.proof_dormitory = true;
    auto eligible = one; eligible.valid_until = NetworkMemory::kExpirySeconds;
    t.equal(candidates({r1,r2},labels,p,0),std::vector<Network>{eligible},"only remembered Wi-Fi labels become candidates");
    t.check(candidates({},labels,p,0).empty(), "orphaned labels and names cannot become candidates after forget");
    t.check(candidates({r1},labels,p,*eligible.valid_until + 1).empty(), "a memory expiring while the app runs cannot remain a target");
    {
        wifitest::Radio radio; radio.scan_result = {Result::notFound,{{one.ssid,"radio",20,true}}};
        radio.during_scan = [&] { radio.clock = *eligible.valid_until + 1; };
        t.check(recover(radio,{eligible},false,CancelToken{}) == Result::notFound && radio.scans == 1 && !radio.joins,
            "a memory expiring during the scan cannot authorize the subsequent association");
    }
    p.manual_names[one.id] = "Manual-fixture";
    t.equal(candidates({r1},labels,p,0).front().ssid,std::string("Manual-fixture"),"manual exact SSID is local selection metadata only");
    p.manual_names[two.id] = "not-wifi";
    t.equal(candidates({r1,r2},labels,p,0).size(),std::size_t(1),"manual name cannot transform remembered Ethernet into Wi-Fi");

    t.begin("wifi-recovery-physical-guards");
    for (const auto physical : {PhysicalState::connected,PhysicalState::unknown}) {
        wifitest::Radio radio; radio.physical = physical; radio.powered = false;
        const auto result = recover(radio,{one},true,CancelToken{});
        t.check(result == (physical == PhysicalState::connected ? Result::alreadyConnected : Result::connectionUnclear) &&
            radio.powers == 0 && radio.scans == 0 && radio.joins == 0, "existing or unknown physical state blocks every mutation");
    }
    {
        wifitest::Radio radio; CancelToken token; token.cancel();
        t.check(recover(radio,{one},true,token)==Result::cancelled && radio.states==0,"cancelled request never accesses radio");
    }
    {
        wifitest::Radio radio;
        const std::vector<Network> invalid_name{{"id","bad\n","label"}};
        t.check(recover(radio,invalid_name,true,CancelToken{})==Result::cancelled && radio.states==0,"invalid candidate never accesses radio");
        t.check(recover(radio,std::vector<Network>(9,one),true,CancelToken{})==Result::cancelled && radio.states==0,"over-limit requests never scan");
    }
    {
        wifitest::Radio radio; radio.powered = false;
        t.check(recover(radio,{one},false,CancelToken{})==Result::wifiOff && radio.powers==0 && radio.scans==0,"no power permission means no radio write");
        t.check(recover(radio,{},true,CancelToken{})==Result::poweredOn && radio.powers==1 && radio.scans==0,"power-on consent works independently of candidate names");
    }
    {
        wifitest::Radio radio; radio.powered = std::nullopt;
        t.check(recover(radio,{one},true,CancelToken{})==Result::unavailable && radio.scans==0,"unknown radio power fails closed");
    }
    {
        wifitest::Radio radio;
        t.check(recover(radio,{},false,CancelToken{})==Result::noSelection && radio.scans==0,"no selected target never scans");
        radio.scan_result = {Result::notFound,{{"unselected","radio",100,true},{one.ssid,"radio",20,false}}};
        t.check(recover(radio,{one},false,CancelToken{})==Result::systemConnectionRequired && radio.joins==0,"unexpected SSIDs and encrypted targets never associate");
    }
    {
        wifitest::Radio radio; radio.scan_result = {Result::permissionRequired,{}};
        t.check(recover(radio,{one},false,CancelToken{})==Result::permissionRequired && radio.joins==0,"location/access denial is explicit with no fallback authority");
    }
    {
        wifitest::Radio radio; radio.scan_result = {Result::notFound,{{one.ssid,"radio",20,true}}};
        t.check(recover(radio,{one},false,CancelToken{})==Result::joined && radio.joins==1,"exact open candidate can be associated once");
    }
    {
        wifitest::Radio radio; radio.scan_result = {Result::notFound,{{one.ssid,"radio",20,true}}};
        radio.during_scan = [&] { radio.physical = PhysicalState::connected; };
        t.check(recover(radio,{one},false,CancelToken{})==Result::alreadyConnected && radio.joins==0,"Ethernet/Wi-Fi appearing during scan prevents takeover");
    }
    {
        wifitest::Radio radio; CancelToken token; radio.scan_result = {Result::notFound,{{one.ssid,"radio",20,true}}};
        radio.during_scan = [&] { token.cancel(); };
        t.check(recover(radio,{one},false,token)==Result::cancelled && radio.joins==0,"opt-out/forget during scan prevents association");
    }
    {
        wifitest::Radio radio; radio.scan_result = {Result::notFound,{}};
        auto duplicate=one; duplicate.id="another-id";
        t.check(recover(radio,{one,duplicate,two},false,CancelToken{})==Result::notFound && radio.scans==2,"SSID deduplication scans each selected name once");
    }
    {
        wifitest::Radio radio; CancelToken token; radio.scan_result = {Result::notFound,{{one.ssid,"radio",20,true}}};
        radio.before_join = [&] { token.cancel(); };
        t.check(recover(radio,{one},false,token)==Result::cancelled,"late cancelled OS result cannot publish joined");
    }
    t.begin("wifi-recovery-system-profile");
    const ScanCandidate secure{one.ssid, "saved-fixture", 20, false, true, true};
    const ScanCandidate open_same_name{one.ssid, "open-fixture", 100, true};
    {
        wifitest::Radio radio; radio.scan_result = {Result::notFound, {open_same_name, secure}};
        t.check(recover(radio, {one}, false, CancelToken{}) == Result::joined && radio.profile_joins == 1 &&
            radio.profile_target == one.ssid && radio.joins == 0,
            "a selected secure network uses its system profile even when an open namesake has a stronger signal");
    }
    {
        wifitest::Radio radio; auto unsaved = secure; unsaved.saved_profile = false;
        radio.scan_result = {Result::notFound, {open_same_name, unsaved}};
        t.check(recover(radio, {one}, false, CancelToken{}) == Result::systemConnectionRequired &&
            radio.profile_joins == 0 && radio.joins == 0,
            "an unsaved protected network cannot fall back to an open namesake");
    }
    {
        wifitest::Radio radio; auto unselected = secure; unselected.ssid = two.ssid;
        radio.scan_result = {Result::notFound, {unselected}};
        t.check(recover(radio, {one}, false, CancelToken{}) == Result::notFound &&
            radio.profile_joins == 0 && radio.joins == 0, "a system profile for another SSID cannot expand the selected targets");
    }
    for (const auto& invalid : std::vector<ScanCandidate>{{one.ssid, "bad-profile", 100, true, true, true},
            {one.ssid, "bad-profile", 100, false, true, false}, {one.ssid, "bad-profile", 100, true, false, true}}) {
        wifitest::Radio radio; radio.scan_result = {Result::notFound, {invalid, open_same_name}};
        t.check(recover(radio, {one}, false, CancelToken{}) == Result::systemConnectionRequired &&
            radio.profile_joins == 0 && radio.joins == 0,
            "contradictory protected profile metadata cannot enter either connection path or trigger an open downgrade");
    }
    for (const auto physical : {PhysicalState::connected, PhysicalState::unknown}) {
        wifitest::Radio radio; radio.physical = physical; radio.scan_result = {Result::notFound, {secure}};
        t.check(recover(radio, {one}, false, CancelToken{}) ==
            (physical == PhysicalState::connected ? Result::alreadyConnected : Result::connectionUnclear) &&
            radio.scans == 0 && radio.profile_joins == 0, "saved profile recovery still yields to every existing or uncertain physical connection");
    }
    {
        wifitest::Radio radio; radio.powered = false; radio.scan_result = {Result::notFound, {secure}};
        t.check(recover(radio, {one}, false, CancelToken{}) == Result::wifiOff && radio.profile_joins == 0 && radio.powers == 0,
            "a saved profile grants no permission to power on Wi-Fi");
    }
    {
        wifitest::Radio radio; CancelToken token; radio.scan_result = {Result::notFound, {secure}};
        radio.during_scan = [&] { token.cancel(); };
        t.check(recover(radio, {one}, false, token) == Result::cancelled && radio.profile_joins == 0,
            "forgetting or excluding a target during scanning also prevents system profile association");
    }
    {
        wifitest::Radio radio; radio.scan_result = {Result::notFound, {secure}};
        radio.during_scan = [&] { radio.physical = PhysicalState::connected; };
        t.check(recover(radio, {one}, false, CancelToken{}) == Result::alreadyConnected && radio.profile_joins == 0,
            "another attachment appearing before system profile association prevents takeover");
    }
    {
        wifitest::Radio radio; CancelToken token; radio.scan_result = {Result::notFound, {secure}};
        radio.before_join = [&] { token.cancel(); };
        t.check(recover(radio, {one}, false, token) == Result::cancelled && radio.profile_joins == 1,
            "a late system profile completion cannot publish success after cancellation");
    }
    {
        wifitest::Radio radio; radio.scan_result = {Result::notFound, {secure, open_same_name}};
        radio.join_result = Result::failed;
        t.check(recover(radio, {one}, false, CancelToken{}) == Result::failed && radio.profile_joins == 1 && radio.joins == 0,
            "a failed saved profile never retries its open namesake");
    }
    {
        wifitest::Radio radio; radio.scan_result = {Result::notFound, {secure, open_same_name}};
        radio.join_result = Result::systemConnectionRequired;
        t.check(recover(radio, {one}, false, CancelToken{}) == Result::systemConnectionRequired &&
            radio.profile_joins == 1 && radio.joins == 0,
            "a missing or unsupported system profile keeps its actionable status without downgrading to open association");
    }

    t.begin("wifi-recovery-protection-lifetime");
    {
        Schedule selected;
        const auto round = [&](const std::vector<Network>& targets, wifitest::Radio& radio, double now) {
            selected.update(targets, true, false, true, false, false);
            auto request = selected.begin(now);
            if (!request) return Result::cancelled;
            auto result = recover(radio, request->networks, request->power_on, request->token);
            selected.finish(result, now);
            return result;
        };
        auto duplicate = one; duplicate.id = "other-record";
        auto unsaved = secure; unsaved.saved_profile = false;
        wifitest::Radio first;
        first.scan_result = {Result::notFound, {unsaved}};
        t.check(round({one, duplicate}, first, 0) == Result::systemConnectionRequired && first.scans == 1 &&
                !first.joins && !first.profile_joins, "one protected scan covers all selected records with those exact SSID bytes");
        auto relabeled = one; relabeled.display_name = "Different label";
        wifitest::Radio second;
        second.scan_result = {Result::notFound, {open_same_name}};
        selected.update({duplicate, relabeled}, true, false, true, true, true);
        t.check(round({duplicate, relabeled}, second, 500) == Result::systemConnectionRequired && !second.joins,
                "a transient connection, sleep, rename and reorder cannot erase protected evidence");
        selected.update({}, false, false, false, false, false);
        t.check(round({duplicate}, second, 1000) == Result::systemConnectionRequired && !second.joins,
                "a temporary all-disabled preference interlock cannot clear an unchanged record's evidence");
        t.check(round({one}, second, 1500) == Result::joined && second.joins == 1,
                "removing a record releases its restriction without borrowing another record's identity");
        t.check(round({one}, first, 2000) == Result::systemConnectionRequired, "relearning protected evidence");
        auto different = one; different.ssid = "sZU-fixture";
        second.scan_result.networks.front().ssid = different.ssid;
        t.check(round({different}, second, 2500) == Result::joined && second.joins == 2,
                "a byte-level SSID change on the same record starts with an independent observation");
        second.scan_result.networks.front().ssid = one.ssid;
        t.check(round({one}, first, 3000) == Result::systemConnectionRequired, "relearning the original target");
        selected.update({}, true, false, true, false, false);
        t.check(round({one}, second, 3500) == Result::joined && second.joins == 3,
                "removing all selected records drops prior protection state");
    }
    t.begin("wifi-mixed-protection");
    for (const bool manual : {false, true}) {
        Schedule search;
        search.update({one, two}, true, false, true, false, false);
        const auto run = [&](double now, wifitest::Radio& radio, bool retry = false) {
            const auto request = search.begin_queued(search.revision(), now, retry).request;
            if (!request) return Result::cancelled;
            const auto result = recover(radio, request->networks, request->power_on, request->token);
            search.finish(result, now);
            return result;
        };
        auto locked_a = secure;
        locked_a.saved_profile = false;
        const ScanCandidate open_b{two.ssid, "open-b", 30, true};
        wifitest::Radio first;
        first.scan_result.networks = {locked_a};
        t.check(run(0, first) == Result::systemConnectionRequired && first.scans == 2 && !first.joins &&
                !first.profile_joins && search.status() == "systemConnectionRequired" &&
                !search.can_retry() && !search.ready(14.999) && search.ready(15),
                "visible protected A without a saved profile keeps its system guidance and protected delay");
        wifitest::Radio missing;
        t.check(run(15, missing) == Result::notFound && missing.scans == 2 && !missing.joins &&
                search.status() == "waiting" && search.can_retry() && !search.ready(15) && search.ready(20),
                "when both targets disappear, A's past protection cannot replace the missing-target retry for B");
        wifitest::Radio returned;
        returned.scan_result.networks = {open_same_name, open_b};
        t.check(run(manual ? 16 : 20, returned, manual) == Result::joined && returned.scans == 2 &&
                returned.joins == 1 && returned.open_target == two.ssid && !returned.profile_joins &&
                search.status() == "joined" && !search.can_retry(),
                manual ? "manual retry joins B and ignores the stronger OPEN namesake of protected A" :
                         "scheduled retry joins B and ignores the stronger OPEN namesake of protected A");
        wifitest::Radio namesake;
        namesake.scan_result.networks = {open_same_name};
        t.check(run(22, namesake) == Result::systemConnectionRequired && !namesake.joins &&
                !namesake.profile_joins && search.status() == "systemConnectionRequired",
                "a successful B association never authorizes temporary OPEN for A");
        const auto old = search.revision();
        search.update({two}, true, false, true, false, false);
        t.check(search.status() == "waiting" && !search.begin_queued(old, 23, false).request && search.ready(23),
                "removing A clears its guidance and invalidates its delayed request");
        wifitest::Radio remaining;
        remaining.scan_result.networks = {locked_a, open_same_name, open_b};
        t.check(run(23, remaining) == Result::joined && remaining.scanned == std::vector<std::string>{two.ssid} &&
                remaining.joins == 1 && remaining.open_target == two.ssid && !remaining.profile_joins,
                "B remains selectable on its own without rescanning or associating removed A");
    }
    t.begin("wifi-empty-search-after-cancel");
    {
        Schedule empty;
        empty.update({one, two}, true, true, true, false, false);
        const auto active = empty.begin(0);
        t.check(active && empty.cancel_search(1) && active->token.cancelled() && empty.can_retry(),
                "a cancelled search with targets allows a deliberate manual retry");
        empty.update({}, true, true, true, false, false);
        t.check(empty.status() == "noSelection" && !empty.can_retry(),
                "removing the last target supersedes the cancelled-search prompt and retry action");
        const auto attempt = empty.begin_queued(empty.revision(), 2, true);
        t.check(!attempt.request && !attempt.power_check && !empty.active(),
                "retrying a removed selection cannot use radio power permission to bypass the cancellation wait");
        if (!attempt.request) {
            empty.update({two}, true, true, true, false, false);
            t.check(empty.status() == "cancelled" && empty.can_retry() && !empty.ready(30.999) && empty.ready(31),
                    "reselecting B preserves the original cancellation quiet period");
            empty.update({}, true, true, true, false, false);
            const auto scheduled = empty.begin(31);
            wifitest::Radio radio;
            radio.powered = false;
            t.check(scheduled && scheduled->power_on && scheduled->networks.empty() &&
                    recover(radio, scheduled->networks, scheduled->power_on, scheduled->token) == Result::poweredOn &&
                    radio.powers == 1 && !radio.scans && !radio.joins && !radio.profile_joins,
                    "independent radio permission still works on schedule without a selected network");
        }
    }
    t.begin("wifi-interrupted-protection");
    for (const std::string phase : {"busy", "connected", "unknown", "cancel", "recheck", "removed"}) {
        Schedule schedule;
        auto duplicate = one; duplicate.id = "record-b";
        schedule.update({one, duplicate}, true, false, true, false, false);
        const auto initial = schedule.begin(0);
        if (!initial) { t.check(false, "interrupted scan fixture did not start"); continue; }
        wifitest::Radio radio;
        auto unsaved = secure; unsaved.saved_profile = false;
        radio.scan_result = {Result::notFound, {unsaved}};
        Result expected = Result::cancelled;
        if (phase == "recheck") {
            radio.scan_result = {Result::notFound, {open_same_name}};
            radio.join_result = Result::systemConnectionRequired;
            radio.protected_recheck = true;
            radio.before_join = [&] { schedule.cancel_search(1); };
        } else {
            radio.before_state = [&] {
                if (radio.states != 3) return;
                if (phase == "busy") { radio.physical = PhysicalState::busy; expected = Result::busy; }
                if (phase == "connected") { radio.physical = PhysicalState::connected; expected = Result::alreadyConnected; }
                if (phase == "unknown") { radio.physical = PhysicalState::unknown; expected = Result::connectionUnclear; }
                if (phase == "cancel") schedule.cancel_search(1);
                if (phase == "removed") schedule.update({}, true, false, true, false, false);
            };
        }
        const auto result = recover(radio, initial->networks, false, initial->token);
        schedule.finish(result, 2);
        const bool cancelled = phase == "cancel" || phase == "recheck";
        t.check(result == expected && radio.scans == 1 && !radio.profile_joins && radio.joins == (phase == "recheck" ? 1 : 0) &&
                (!cancelled || (initial->token.cancelled() && !schedule.ready(3) && schedule.can_retry())),
                "post-scan interruption retains its normal cancellation or busy outcome: " + phase);
        schedule.update({duplicate}, true, false, true, false, false);
        const auto next = schedule.begin(cancelled ? 3 : 310, cancelled);
        wifitest::Radio retry;
        retry.scan_result = {Result::notFound, {open_same_name}};
        const bool removed = phase == "removed";
        t.check(next && recover(retry, next->networks, false, next->token) ==
                (removed ? Result::joined : Result::systemConnectionRequired) && retry.joins == (removed ? 1 : 0),
                "a discarded round may preserve protection only for a still-selected exact target: " + phase);
    }
    t.begin("wifi-shortened-authorization");
    for (const std::string phase : {"open", "saved", "late", "confirmed", "during", "boundary"}) {
        Schedule schedule;
        auto target = one;
        target.valid_until = 200;
        schedule.update({target}, true, false, true, false, false);
        const auto request = schedule.begin(0);
        if (!request) { t.check(false, "in-flight authorization fixture"); continue; }
        auto shortened = target;
        shortened.valid_until = 9;
        wifitest::Radio radio;
        radio.clock = 8;
        auto candidate = phase == "open" ? open_same_name : secure;
        if (phase != "saved") candidate.saved_profile = false;
        radio.scan_result = {Result::notFound, {candidate}};
        const auto shorten = [&] {
            schedule.update({shortened}, true, false, true, false, false);
            radio.clock = phase == "during" ? 8 : phase == "boundary" ? 9 : 10;
        };
        if (phase == "confirmed") radio.before_state = [&] { if (radio.states == 3) shorten(); };
        else radio.during_scan = shorten;
        const auto result = recover(radio, request->networks, false, request->token);
        schedule.finish(result, 1);
        t.check(request->token.cancelled() && result == Result::cancelled && !radio.joins && !radio.profile_joins,
                "a shorter lifetime revokes outstanding admission before a stale association: " + phase);
        schedule.update({target}, true, false, true, false, false);
        const auto retry = schedule.begin(310);
        wifitest::Radio retry_radio;
        retry_radio.clock = 11;
        retry_radio.scan_result = {Result::notFound, {open_same_name}};
        const bool known = phase == "confirmed" || phase == "during" || phase == "boundary";
        t.check(retry && recover(retry_radio, retry->networks, false, retry->token) ==
                (known ? Result::systemConnectionRequired : Result::joined) && retry_radio.joins == (known ? 0 : 1),
                "only protection observed before the shortened deadline carries over: " + phase);
    }
    t.begin("wifi-queued-revision");
    for (const std::string change : {"suspend", "pause-resume", "switch"}) {
        Schedule pending;
        pending.update({one}, true, true, true, false, false);
        const auto queued = pending.revision();
        if (change == "suspend") pending.cancel();
        if (change == "pause-resume") {
            pending.update({one}, true, true, false, false, false);
            pending.update({one}, true, true, true, false, false);
        }
        if (change == "switch") pending.update({two}, true, true, true, false, false);
        const auto after = pending.revision();
        const auto stale = pending.begin_queued(queued, 1, false);
        t.check(after != queued && !stale.request && !stale.power_check && !pending.active() &&
            pending.revision() == after && pending.ready(1),
            "an old timer cannot acquire a new authorization after " + change);
    }
    {
        Schedule pending;
        pending.update({one}, true, false, true, false, false);
        const auto active = pending.begin(0);
        t.check(active && pending.cancel_search(1) && pending.can_retry(), "fixture cancels A then requests a manual retry");
        const auto queued = pending.revision();
        pending.update({two}, true, false, true, false, false);
        const auto stale = pending.begin_queued(queued, 2, true);
        t.check(!stale.request && !stale.power_check && !pending.active() && pending.can_retry() &&
            !pending.ready(30.999) && pending.ready(31),
            "a delayed retry of A cannot consume the 30-second cancellation wait on B");
        if (!stale.request) {
            const auto fresh = pending.begin_queued(pending.revision(), 3, true);
            t.check(fresh.request && !fresh.power_check && fresh.request->networks == std::vector<Network>{two},
                "a new manual retry can still authorize B during the cancellation wait");
        }
    }
    {
        Schedule pending;
        pending.update({one}, true, false, true, false, false);
        const auto start = pending.begin_queued(pending.revision(), 0, false);
        t.check(start.request && !start.power_check, "the active generation admits normal scheduled work");
        pending.finish(Result::wifiOff, 0);
        const auto queued = pending.revision();
        pending.update({two}, true, false, true, false, false);
        pending.begin(1);
        pending.finish(Result::wifiOff, 1);
        const auto stale = pending.begin_queued(queued, 7, false);
        t.check(!stale.request && !stale.power_check && pending.power_check_due(7),
            "an obsolete timer cannot use a new target's radio observation slot");
        if (!stale.power_check) {
            const auto fresh = pending.begin_queued(pending.revision(), 7, false);
            t.check(!fresh.request && fresh.power_check && pending.observe_power_on(*fresh.power_check, 7) && pending.ready(7),
                "a current radio observation still releases the Wi-Fi off delay");
        }
    }
    t.begin("wifi-recovery-schedule");
    {
        wifitest::Radio radio;
        radio.physical = PhysicalState::busy;
        t.check(recover(radio, {one}, true, CancelToken{}) == Result::busy &&
            !radio.scans && !radio.powers && !radio.joins, "an in-progress Windows association precludes another scan or power change");
        radio.physical = PhysicalState::disconnected;
        radio.scan_result.result = Result::busy;
        t.check(recover(radio, {one, two}, false, CancelToken{}) == Result::busy &&
            radio.scans == 1 && !radio.joins && !radio.profile_joins, "busy is not a missing network and stops scanning other targets");
    }
    {
        Schedule repeated;
        for (const double now : {1000.0, 2000.0}) {
            repeated.update({one}, true, false, true, false, false);
            const auto active = repeated.begin(now);
            t.check(active && repeated.cancel_search(now) && active->token.cancelled() && !repeated.cancel_search(now + 1),
                "cancel revokes only the running search, once");
            repeated.finish(Result::joined, now + 2);
            repeated.update({one}, true, false, true, true, false);
            t.check(repeated.status() == "connected" && !repeated.begin(now + 3, true),
                "an intervening hotspot suppresses both scheduled and manual attempts");
            repeated.update({}, false, false, false, false, true);
            repeated.cancel();
            repeated.update({one}, true, false, true, false, false);
            t.check(repeated.status() == "cancelled" && !repeated.ready(now + 29.999) && repeated.ready(now + 30) &&
                !repeated.begin(now + 29) && repeated.can_retry(), "late joins, transient attachments and preference refreshes preserve cancellation's 30-second wait");
            auto manual = repeated.begin(now + 5, true);
            t.check(manual && !manual->token.cancelled() && !repeated.begin(now + 30) && !repeated.begin(now + 6, true),
                "explicit retry starts a new search without overlapping a scheduled search");
            repeated.finish(Result::busy, now + 6);
            t.check(repeated.status() == "busy" && repeated.can_retry() && !repeated.ready(now + 8) && repeated.ready(now + 9),
                "Windows busy has its own retry clock");
            repeated.update({one}, true, false, true, true, false);
            t.check(!repeated.can_retry() && !repeated.begin(now + 40, true) && !repeated.ready(now + 40),
                "Wi-Fi, wired and hotspot attachment prevent manual and scheduled search");
        }
    }
    {
        Schedule single;
        single.update({one}, false, false, true, false, false);
        const auto first = single.revision();
        auto active = single.begin_once(first);
        t.check(active && !active->power_on && single.status() == "searching" &&
                !single.begin_once(first) && !single.begin_once(single.revision()), "manual search is exclusive");
        t.check(single.cancel_search(10) && active && active->token.cancelled() && !single.ready(1000) &&
                !single.begin_once(first), "cancelling one search never enables the timer");
        const auto second = single.revision();
        t.check(single.begin_once(second).has_value(), "another explicit user request may start");
        single.finish(Result::notFound, 20);
        t.check(!single.ready(1000) && !single.can_retry() && single.can_search_once(), "a failed search stays manual");
        single.update({one}, false, false, true, true, false);
        t.check(!single.begin_once(single.revision()), "never displace a connected interface");
        single.update({one}, false, false, false, false, false);
        t.check(!single.begin_once(single.revision()), "one-shot respects login protection");
        single.update({}, false, true, true, false, false);
        t.check(!single.begin_once(single.revision()), "never enable a radio without an eligible selection");
    }
    Schedule schedule;
    {
        Schedule power;
        power.update({one}, true, false, true, false, false);
        double now = 0;
        for (const double delay : {15, 30, 60, 120, 300}) {
            t.check(power.begin(now).has_value(), "authorized radio observation starts on the scheduled boundary");
            power.finish(Result::wifiOff, now);
            t.check(!power.begin_power_check(now + 5.99) && power.begin_power_check(now + 6).has_value() &&
                !power.begin_power_check(now + 11.99) && !power.ready(now + delay - .01) && power.ready(now + delay),
                "negative or indeterminate radio observations retain the full protected backoff");
            now += delay;
        }
        t.check(power.begin(now).has_value(), "protected retries stay capped at five minutes");
        power.finish(Result::wifiOff, now);
        const auto revision = power.begin_power_check(now + 6);
        t.check(revision && power.observe_power_on(*revision, now + 6) && power.begin(now + 6).has_value(),
            "manually turning Wi-Fi on releases only wifiOff even during a five-minute delay");
        power.finish(Result::wifiOff, now + 6);
        const auto stale = power.begin_power_check(now + 12);
        power.update({one}, true, false, true, true, false);
        t.check(stale && !power.observe_power_on(*stale, now + 13) && !power.ready(now + 14),
            "a stale positive radio observation cannot take over an attached network");
    }
    {
        Schedule order;
        order.update({one,two},true,false,true,false,false);
        const auto first = order.begin(0);
        auto renamed_wifi = two; renamed_wifi.display_name = "Fixture name";
        order.update({renamed_wifi,one},true,false,true,false,false);
        t.check(first && !first->token.cancelled() && order.active(), "target reordering and renaming do not revoke a running scan");
        order.finish(Result::notFound,0);
        order.update({one,two},true,false,true,false,false);
        t.check(!order.ready(1) && order.ready(2), "reordering cannot skip an active delay");
        const auto second = order.begin(2);
        order.update({one,renamed},true,false,true,false,false);
        t.check(second && second->token.cancelled() && order.ready(2), "SSID bytes changing invalidate a scan even when its display label is unchanged");
    }
    t.check(!schedule.ready(0) && !schedule.begin(0),"default schedule never runs");
    schedule.update({one},true,false,true,true,false);
    t.check(!schedule.ready(0) && !schedule.begin(0) && schedule.status()=="connected","connected context prevents finding other networks");
    schedule.update({one},true,false,true,false,false);
    t.check(schedule.ready(0) && schedule.ready(0) && !schedule.active() && schedule.status()=="waiting",
        "checking readiness neither admits work nor changes its display state");
    auto request=schedule.begin(0);
    t.check(request && schedule.status()=="searching" && !schedule.ready(1) && !schedule.begin(1),"one worker admission at a time");
    auto display_only=one; display_only.display_name="renamed local label";
    schedule.update({display_only},true,false,true,false,false);
    t.check(request && !request->token.cancelled() && schedule.active(),"display-only rename cannot cancel an association or change retry scheduling");
    schedule.finish(Result::notFound,0);
    t.check(!schedule.ready(1.999) && schedule.ready(2) && schedule.status()=="waiting",
        "readiness honors the retry boundary without clearing the previous result");
    double elapsed = 0;
    for (const double delay : {2, 5, 10, 20, 30, 60, 120, 300, 300}) {
        t.check(!schedule.begin(elapsed + delay - 0.001) && schedule.begin(elapsed + delay).has_value(),
            "transient radio retries begin promptly and remain bounded during long absences");
        elapsed += delay;
        schedule.finish(Result::notFound,elapsed);
    }
    for (const auto result : {Result::permissionRequired, Result::unavailable, Result::systemConnectionRequired}) {
        Schedule protected_schedule; protected_schedule.update({one},true,false,true,false,false);
        protected_schedule.begin(0); protected_schedule.finish(result,0);
        t.check(!protected_schedule.begin_power_check(6) && !protected_schedule.observe_power_on(protected_schedule.revision(), 6) &&
            !protected_schedule.can_retry() && !protected_schedule.begin(1, true) &&
            !protected_schedule.ready(14.999) && protected_schedule.ready(15),
            "permission, unavailable and system-configuration failures retain their conservative retry interval");
    }
    schedule.update({},true,true,true,false,false);
    auto powering=schedule.begin(600);
    t.check(powering && powering->power_on && powering->networks.empty(),"separate radio-on permission is independent of candidate selection");
    schedule.finish(Result::poweredOn,600);
    t.check(!schedule.begin(601),"powered-on recheck waits two seconds");
    auto running = schedule.begin(602);
    t.check(running.has_value(),"powered-on recheck begins at two seconds");
    schedule.update({},false,false,true,false,false);
    t.check(running && running->token.cancelled() && !schedule.ready(700) && !schedule.begin(700) && schedule.status()=="disabled","disabling revokes outstanding association authorization");
    schedule.update({one},true,false,false,false,false);
    t.check(!schedule.ready(800) && !schedule.begin(800) && schedule.status()=="paused","manual/observe or credential hold pauses finding networks");
    schedule.update({one},true,false,true,false,true);
    t.check(!schedule.ready(900) && !schedule.begin(900) && schedule.status()=="paused","sleep blocks radio activity");
    schedule.update({one},true,false,true,false,false);
    auto forgotten=schedule.begin(1000);
    schedule.update({},true,false,true,false,false);
    schedule.finish(Result::joined,1000);
    t.check(forgotten && forgotten->token.cancelled() && !schedule.begin(1000) && schedule.status()=="noSelection","forget suppresses candidate and late joined publication");
}
