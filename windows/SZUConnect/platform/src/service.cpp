// Protocol flow mirrors macOS PortalClient.swift (itself adapted from ATMLuck/AutoSZUWeb src/web.cpp).
#include "szu/win/service.hpp"

#include <chrono>
#include <mutex>
#include <thread>

#include "szu/portal_wire.hpp"
#include "szu/win/physical.hpp"
#include "szu/srun.hpp"

namespace szu::win {
namespace {

constexpr int kProbeTimeoutMs = 6000;
constexpr int kAuthTimeoutMs = 12000;
constexpr int kWebsiteTimeoutMs = 8000;

CampusVerificationIssue verification_issue(const HttpResponse& response) {
    switch (response.error) {
        case HttpError::cancelled: return CampusVerificationIssue::none;
        case HttpError::dns: return CampusVerificationIssue::dns;
        case HttpError::timeout: return response.failure_stage == HttpFailureStage::dns
            ? CampusVerificationIssue::dnsTimeout : CampusVerificationIssue::connection;
        case HttpError::tls: return response.failure_stage == HttpFailureStage::dns
            ? CampusVerificationIssue::dnsTls : CampusVerificationIssue::tls;
        case HttpError::network: return response.failure_stage == HttpFailureStage::binding
            ? CampusVerificationIssue::binding : CampusVerificationIssue::connection;
        case HttpError::redirect: case HttpError::tooLarge: return CampusVerificationIssue::page;
        case HttpError::none: return response.status == 200 ? CampusVerificationIssue::page : CampusVerificationIssue::http;
    }
    return CampusVerificationIssue::connection;
}

PortalError portal_error(const HttpResponse& r) {
    switch (r.error) {
        case HttpError::none: return r.status == 200 ? PortalError::none : PortalError::httpStatus;
        case HttpError::timeout: return PortalError::timeout;
        case HttpError::dns: return PortalError::dns;
        case HttpError::tls: return PortalError::tls;
        case HttpError::redirect: return PortalError::redirect;
        case HttpError::tooLarge: return PortalError::responseTooLarge;
        case HttpError::network: return PortalError::network;
        case HttpError::cancelled: return PortalError::network;
    }
    return PortalError::network;
}

EndpointState endpoint_state(const HttpResponse& r, bool content_ok) {
    switch (r.error) {
        case HttpError::none:
            if (r.status >= 300 && r.status < 400) return EndpointState::redirect;
            return content_ok ? EndpointState::success : EndpointState::unexpectedResponse;
        case HttpError::redirect: return EndpointState::redirect;
        case HttpError::timeout: return EndpointState::timeout;
        case HttpError::dns: return EndpointState::dns;
        case HttpError::tls: return EndpointState::tls;
        case HttpError::cancelled: return EndpointState::cancelled;
        case HttpError::tooLarge: return EndpointState::unexpectedResponse;
        case HttpError::network: return EndpointState::network;
    }
    return EndpointState::network;
}

std::string token_for(const HttpResponse& r) {
    switch (r.error) {
        case HttpError::none:
            if (r.status >= 200 && r.status < 300) return "reachable";
            if (r.status >= 300 && r.status < 400) return "redirect";
            if (r.status == 401 || r.status == 407) return "authentication";
            return "httpStatus";
        case HttpError::redirect: return "redirect";
        case HttpError::tooLarge: return "httpStatus";
        case HttpError::tls: return "tls";
        case HttpError::dns: return "dns";
        case HttpError::timeout: return "timeout";
        case HttpError::cancelled: return "cancelled";
        case HttpError::network: return "network";
    }
    return "network";
}

LoginAttempt outcome(PortalError error, bool submitted, RejectionKind rejection = RejectionKind::unspecified) {
    LoginAttempt a;
    a.error = error;
    a.credential_submission_started = submitted;
    a.outcome = wire::outcome_for(error, submitted);
    a.rejection = rejection;
    return a;
}

LoginAttempt cancelled() {
    LoginAttempt a;
    a.outcome = Outcome::cancelled;
    a.credential_submission_started = false;
    return a;
}

// A child token that follows its parent and can also be cancelled on its own.
struct ChildToken {
    CancelToken token;
    const CancelToken& parent;
    std::uint64_t registration;
    explicit ChildToken(const CancelToken& p) : parent(p) {
        CancelToken copy = token;
        registration = parent.on_cancel([copy] { copy.cancel(); });
    }
    ~ChildToken() { parent.remove(registration); }
};

}  // namespace

struct WinHttpService::Binding {
    std::optional<physical::Route> route;
    CancelToken lifetime;
};
struct WinHttpService::Scope {
    std::shared_ptr<Binding> binding;
    CancelToken token;
    CancelToken parent;
    std::uint64_t parent_registration = 0, binding_registration = 0;
    Scope(std::shared_ptr<Binding> b, const CancelToken& p) : binding(std::move(b)), parent(p) {
        const CancelToken copy = token;
        parent_registration = parent.on_cancel([copy] { copy.cancel(); });
        if (binding) binding_registration = binding->lifetime.on_cancel([copy] { copy.cancel(); });
        if (!binding || !binding->route) token.cancel();
    }
    ~Scope() {
        parent.remove(parent_registration);
        if (binding) binding->lifetime.remove(binding_registration);
    }
};

WinHttpService::WinHttpService() : WinHttpService(Hooks{
    physical_route_current,
    [](const physical::Route& route, bool cookies, std::function<bool()> current) {
        return std::make_unique<PhysicalHttpSession>(route, cookies, std::move(current));
    }}) {}
WinHttpService::WinHttpService(Hooks hooks) : hooks_(std::move(hooks)), binding_(std::make_shared<Binding>()) {}

bool WinHttpService::set_expected_physical_route(const std::optional<physical::Route>& route) {
    // Rejecting a lease keeps that requested lease pinned and fail-closed. It
    // never restores an older route, searches a different NIC or uses system DNS.
    const bool current = !route || (hooks_.route_current && hooks_.route_current(*route));
    {
        std::lock_guard<std::mutex> lock(binding_mutex_);
        if (binding_->route != route || binding_->lifetime.cancelled() || !current) {
            const auto old = binding_;
            // Old scopes lose authority before the new pin becomes visible.
            old->lifetime.cancel();
            binding_ = std::make_shared<Binding>();
            binding_->route = route;
            if (!current) binding_->lifetime.cancel();
        }
    }
    return current;
}
std::unique_ptr<WinHttpService::Scope> WinHttpService::scope(const CancelToken& token) {
    std::shared_ptr<Binding> binding;
    { std::lock_guard<std::mutex> lock(binding_mutex_); binding = binding_; }
    return std::make_unique<Scope>(std::move(binding), token);
}
std::unique_ptr<FixedHttpSession> WinHttpService::session(const Scope& scope, bool cookies) {
    if (!scope.binding || !scope.binding->route || scope.token.cancelled() || !hooks_.route_current || !hooks_.session_factory) return nullptr;
    const auto binding = scope.binding;
    const auto current = [binding] {
        return !binding->lifetime.cancelled() && binding->route.has_value();
    };
    if (!current() || !hooks_.route_current(*binding->route) || !current()) return nullptr;
    // The transport checks the exact physical lease between ownership checks.
    // Keeping this callback ownership-only avoids repeating the same double snapshot.
    return hooks_.session_factory(*binding->route, cookies, current);
}

bool WinHttpService::current(const Scope& scope) const {
    if (!scope.binding || !scope.binding->route || scope.token.cancelled() ||
        scope.binding->lifetime.cancelled() || !hooks_.route_current) return false;
    const bool route_matches = hooks_.route_current(*scope.binding->route);
    // A physical snapshot can race cancellation or a replacement pin. Recheck
    // ownership after it before publishing any response or selection hint.
    return route_matches && !scope.token.cancelled() && !scope.binding->lifetime.cancelled();
}
HttpResponse WinHttpService::get(FixedHttpSession& fixed, const HttpRequest& request, const Scope& scope, const CancelToken& token) {
    HttpResponse response;
    if (token.cancelled() || !current(scope)) { response.error = HttpError::cancelled; return response; }
    response = fixed.get(request, token);
    if (token.cancelled() || !current(scope)) {
        response.error = HttpError::cancelled; response.body.clear();
        response.failure_stage = HttpFailureStage::none;
        response.campus_area_hint.reset(); response.campus_redirect = false;
    }
    return response;
}

ConnectivityReport WinHttpService::probe(ProbeMode mode, const CancelToken& token) {
    ConnectivityReport report;
    report.mode = mode;
    const auto operation = scope(token);
    std::mutex mutex;
    ChildToken apple_token(operation->token), microsoft_token(operation->token);
    auto run = [&](const char* url, bool apple) {
        HttpRequest request;
        request.url = url;
        request.timeout_ms = kProbeTimeoutMs;
        request.max_bytes = wire::kMaxProbeBytes;
        auto fixed = session(*operation, false); // probes never see an authentication cookie jar
        HttpResponse r;
        if (fixed) r = get(*fixed, request, *operation, apple ? apple_token.token : microsoft_token.token);
        else r.error = HttpError::cancelled;
        const bool ok = r.ok() && (apple ? wire::is_connectivity_success(r.body, r.status) : wire::is_microsoft_success(r.body, r.status));
        EndpointResult result{endpoint_state(r, ok), r.elapsed};
        result.unexpected_http_error = result.state == EndpointState::unexpectedResponse &&
            (r.error != HttpError::none || r.status != 200);
        if (result.state == EndpointState::redirect) {
            result.campus_area_hint = r.campus_area_hint;
            result.authentication_required = r.campus_area_hint && r.authentication_required;
        }
        std::lock_guard<std::mutex> lock(mutex);
        (apple ? report.apple : report.microsoft) = result;
        if (mode == ProbeMode::quick && (result.succeeded() || (result.state == EndpointState::redirect && result.campus_area_hint)))
            (apple ? microsoft_token : apple_token).token.cancel();
    };
    std::thread a(run, "https://www.apple.com/library/test/success.html", true);
    std::thread m(run, "http://www.msftconnecttest.com/connecttest.txt", false);
    a.join(); m.join();
    // A peer cancelled after proven online/portal evidence is not a failed probe.
    // Complete mode always waits for both; unknown redirects never stop its peer.
    if (mode == ProbeMode::quick && !operation->token.cancelled()) {
        if (report.apple.state == EndpointState::cancelled) report.apple.state = EndpointState::notCompleted;
        if (report.microsoft.state == EndpointState::cancelled) report.microsoft.state = EndpointState::notCompleted;
    }
    if (!current(*operation)) {
        report.apple.state = EndpointState::cancelled; report.microsoft.state = EndpointState::cancelled;
        report.apple.campus_area_hint.reset(); report.microsoft.campus_area_hint.reset();
        report.apple.authentication_required = report.microsoft.authentication_required = false;
    }
    return report;
}

CampusDiscovery WinHttpService::discover(CampusArea area, const CancelToken& token) {
    CampusDiscovery discovery{Discovery::unconfirmed, Discovery::notChecked};
    if (token.cancelled()) return {};
    const auto operation = scope(token);
    if (!operation->binding || !operation->binding->route) {
        discovery.issue = CampusVerificationIssue::binding;
        return discovery;
    }
    auto fixed = session(*operation, false);
    if (!fixed) return {};
    HttpRequest identity;
    identity.url = "https://net.szu.edu.cn/srun_portal_pc";
    identity.timeout_ms = kProbeTimeoutMs;
    identity.max_bytes = wire::kMaxResponseBytes;
    const HttpResponse home = get(*fixed, identity, *operation, operation->token);
    // TLS/identity/lease failure is terminal; never downgrade to the HTTP portal.
    if (operation->token.cancelled() || home.error == HttpError::cancelled) return {};
    if (!home.ok() || !wire::is_campus_homepage(home.body, home.status, identity.url)) {
        discovery.issue = verification_issue(home);
        return discovery;
    }
    discovery.teaching = Discovery::confirmed;
    const auto page_config = wire::teaching_page(home.body);
    discovery.teaching_client_bound = page_config.configuration.value && operation->binding->route &&
        page_config.configuration.value->ip == operation->binding->route->source_ipv4;
    if (!current(*operation)) return {};
    if (area == CampusArea::teaching || (area == CampusArea::automatic && discovery.teaching_client_bound)) return discovery;
    HttpRequest dorm;
    dorm.url = "http://172.30.255.42:801/eportal";
    dorm.timeout_ms = kProbeTimeoutMs;
    dorm.max_bytes = wire::kMaxResponseBytes;
    const HttpResponse page = get(*fixed, dorm, *operation, operation->token);
    if (operation->token.cancelled() || page.error == HttpError::cancelled || !current(*operation)) return {};
    const bool dormitory_confirmed = page.ok() && wire::is_dormitory_homepage(page.body, page.status, dorm.url, true);
    discovery.dormitory = dormitory_confirmed ? Discovery::confirmed : Discovery::unconfirmed;
    if (!dormitory_confirmed) discovery.issue = verification_issue(page);
    return discovery;
}

LoginAttempt WinHttpService::attempt(const Credentials& credentials, CampusArea area, const CancelToken& token) {
    return attempt_with_requirements(credentials, area, token, false);
}

LoginAttempt WinHttpService::attempt_with_requirements(const Credentials& credentials, CampusArea area, const CancelToken& token,
                                                     bool require_client_config) {
    if (!credentials.complete()) return outcome(PortalError::invalidCredentials, false);
    const auto operation = scope(token);
    if (operation->token.cancelled()) return cancelled();
    if (require_client_config && area != CampusArea::teaching) return outcome(PortalError::forbiddenTarget, false);
    if (area == CampusArea::dormitory) return dormitory(credentials, *operation);
    if (area == CampusArea::teaching) return teaching(credentials, *operation, require_client_config);
    return outcome(PortalError::forbiddenTarget, false); // engine must choose a single concrete area
}

LoginAttempt WinHttpService::teaching(const Credentials& credentials, Scope& operation, bool require_client_config) {
    auto fixed = session(operation, true); // fresh RAM-only jar for this attempt
    if (!fixed) return cancelled();
    const auto& token = operation.token;
    auto get = [&](const std::string& url, bool retry) {
        HttpRequest request;
        request.url = url;
        request.timeout_ms = kAuthTimeoutMs;
        request.max_bytes = wire::kMaxResponseBytes;
        request.allow_cookies = true;
        HttpResponse r = this->get(*fixed, request, operation, token);
        if (retry && !token.cancelled() && wire::is_transient(portal_error(r))) {
            // Retry pages and challenge requests only, never the login request.
            if (!token.wait_for(0.8)) r = this->get(*fixed, request, operation, token);
        }
        return r;
    };
    const auto teaching_error = [&operation](const HttpResponse& response, bool submitting) {
        const auto error = portal_error(response);
        const bool sent = submitting && response.request_started;
        auto result = outcome(sent ? wire::after_submission(error) : error, sent);
        result.campus_tls_failure = operation.binding->route.has_value() && !sent &&
            response.error == HttpError::tls && response.failure_stage == HttpFailureStage::transport;
        return result;
    };
    std::string ac_id;
    const std::string home_url = "https://net.szu.edu.cn/srun_portal_pc";
    const HttpResponse home = get(home_url, true);
    if (token.cancelled() || home.error == HttpError::cancelled) return cancelled();
    if (portal_error(home) != PortalError::none) return teaching_error(home, false);
    if (!wire::is_campus_homepage(home.body, home.status, home_url)) return outcome(PortalError::protocolConflict, false);
    if (require_client_config) {
        const auto page_config = wire::teaching_page(home.body);
        if (page_config.controller.error != PortalError::none) return outcome(page_config.controller.error, false);
        if (!page_config.configuration.value || !operation.binding->route ||
            page_config.configuration.value->ip != operation.binding->route->source_ipv4)
            return outcome(PortalError::protocolConflict, false);
        ac_id = page_config.controller.value;
    } else {
        const auto parsed = wire::ac_id(home.body);
        if (parsed.error != PortalError::none) return outcome(parsed.error, false);
        ac_id = parsed.value;
    }
    const auto challenge_url = wire::make_url(wire::kTeachingBase, "/cgi-bin/get_challenge",
                                              {{"callback", "_"}, {"username", credentials.account}, {"ip", ""}});
    if (!challenge_url) return outcome(PortalError::forbiddenTarget, false);
    const HttpResponse challenge_response = get(*challenge_url, true);
    if (token.cancelled() || challenge_response.error == HttpError::cancelled) return cancelled();
    if (portal_error(challenge_response) != PortalError::none) return teaching_error(challenge_response, false);
    const auto challenge_object = wire::object_from(challenge_response.body);
    if (!challenge_object) return outcome(PortalError::protocolConflict, false);
    const auto challenge = wire::challenge(*challenge_object);
    if (challenge.error != PortalError::none) return outcome(challenge.error, false);
    if (require_client_config && (!operation.binding->route || challenge.ip != operation.binding->route->source_ipv4))
        return outcome(PortalError::protocolConflict, false);
    const auto payload = srun::payload(credentials, challenge.challenge, challenge.ip, ac_id);
    const auto submit_url = wire::make_url(wire::kTeachingBase, "/cgi-bin/srun_portal",
                                           {{"ac_id", ac_id}, {"action", "login"}, {"callback", "_"}, {"chksum", payload.checksum},
                                            {"double_stack", "0"}, {"info", payload.info}, {"ip", challenge.ip}, {"n", "200"},
                                            {"name", "Windows"}, {"os", "Windows"}, {"password", "{MD5}" + payload.hash},
                                            {"type", "1"}, {"username", credentials.account}});
    if (!submit_url) return outcome(PortalError::forbiddenTarget, false);
    if (token.cancelled()) return cancelled();
    const HttpResponse submitted = get(*submit_url, false); // one credential-bearing request, never retry
    if (submitted.error == HttpError::cancelled || token.cancelled())
        return submitted.request_started ? outcome(PortalError::authenticationUncertain, true) : cancelled();
    if (portal_error(submitted) != PortalError::none) return teaching_error(submitted, true);
    const auto object = wire::object_from(submitted.body);
    if (!object) return outcome(PortalError::authenticationUncertain, true);
    if (wire::teaching_verdict(*object) == wire::LoginVerdict::accepted) {
        LoginAttempt ok; ok.outcome = Outcome::success; ok.message = "event.succeededTeaching"; return ok;
    }
    if (wire::teaching_verdict(*object) == wire::LoginVerdict::rejected)
        return outcome(PortalError::rejected, true, wire::rejection_kind(*object));
    return outcome(PortalError::authenticationUncertain, true);
}

LoginAttempt WinHttpService::dormitory(const Credentials& credentials, Scope& operation) {
    auto fixed = session(operation, true);
    if (!fixed) return cancelled();
    const auto& token = operation.token;
    // This exact bound session must freshly prove both HTTPS campus identity and
    // the dormitory page before a plaintext dormitory credential can be sent.
    HttpRequest identity;
    identity.url = "https://net.szu.edu.cn/srun_portal_pc";
    identity.timeout_ms = kAuthTimeoutMs; identity.max_bytes = wire::kMaxResponseBytes; identity.allow_cookies = true;
    const auto home = get(*fixed, identity, operation, token);
    if (token.cancelled() || home.error == HttpError::cancelled) return cancelled();
    if (const auto e = portal_error(home); e != PortalError::none) return outcome(e, false);
    if (!wire::is_campus_homepage(home.body, home.status, identity.url)) return outcome(PortalError::protocolConflict, false);
    identity.url = "http://172.30.255.42:801/eportal";
    const auto page = get(*fixed, identity, operation, token);
    if (token.cancelled() || page.error == HttpError::cancelled) return cancelled();
    if (const auto e = portal_error(page); e != PortalError::none) return outcome(e, false);
    if (!wire::is_dormitory_homepage(page.body, page.status, identity.url, true)) return outcome(PortalError::protocolConflict, false);
    const auto url = wire::make_url(wire::kDormitoryBase, "/eportal/portal/login",
                                    {{"login_method", "1"}, {"user_account", ",0," + credentials.account}, {"user_password", credentials.password}});
    if (!url) return outcome(PortalError::forbiddenTarget, false);
    HttpRequest request;
    request.url = *url; request.timeout_ms = kAuthTimeoutMs; request.max_bytes = wire::kMaxResponseBytes; request.allow_cookies = true;
    if (token.cancelled()) return cancelled();
    const auto submitted = get(*fixed, request, operation, token);
    if (submitted.error == HttpError::cancelled || token.cancelled())
        return submitted.request_started ? outcome(PortalError::authenticationUncertain, true) : cancelled();
    if (const auto e = portal_error(submitted); e != PortalError::none)
        return outcome(submitted.request_started ? wire::after_submission(e) : e, submitted.request_started);
    const auto object = wire::object_from(submitted.body);
    if (!object) return outcome(PortalError::authenticationUncertain, true);
    if (wire::dormitory_verdict(*object) == wire::LoginVerdict::accepted) {
        LoginAttempt ok; ok.outcome = Outcome::success; ok.message = "event.succeededDormitory"; return ok;
    }
    if (wire::dormitory_verdict(*object) == wire::LoginVerdict::rejected)
        return outcome(PortalError::rejected, true, wire::rejection_kind(*object));
    return outcome(PortalError::authenticationUncertain, true);
}

WebsiteResult WinHttpService::check_website(const std::string& url, bool follow_system_proxy, const CancelToken& token) {
    HttpRequest request;
    request.url = url;
    request.proxy = follow_system_proxy ? ProxyMode::system : ProxyMode::none;
    request.timeout_ms = kWebsiteTimeoutMs;
    request.headers_only = true;
    HttpResponse r;
    if (token.cancelled()) r.error = HttpError::cancelled;
    else r = hooks_.unbound_get ? hooks_.unbound_get(request, token) : http_get(request, token);
    if (token.cancelled()) {
        r.error = HttpError::cancelled; r.status = 0; r.body.clear();
        r.connection_failure = false; r.campus_redirect = false; r.campus_area_hint.reset();
    }
    WebsiteResult result;
    result.elapsed = r.elapsed;
    result.status = r.status;
    result.recovery_signal = r.website_recovery_signal();
    switch (r.error) {
        case HttpError::none: result.state = std::string(website::classify_status(r.status)); break;
        case HttpError::redirect: result.state = "redirected"; break;
        case HttpError::dns: result.state = "dns"; break;
        case HttpError::tls: result.state = "tls"; break;
        case HttpError::timeout: result.state = "timeout"; break;
        case HttpError::cancelled: result.state = "cancelled"; break;
        default: result.state = "network"; break;
    }
    return result;
}

compat::Input WinHttpService::compatibility(bool system_proxy_on, const std::string& tunnel, const CancelToken& token,
                                           bool include_current_path) {
    compat::Input input;
    input.proxy = system_proxy_on ? "on" : "off";
    input.tunnel = tunnel;
    const auto operation = scope(token);
    std::mutex mutex;
    auto run = [&](const char* url, ProxyMode proxy, std::string& out) {
        HttpRequest request;
        request.url = url;
        request.proxy = proxy;
        request.timeout_ms = kWebsiteTimeoutMs;
        request.headers_only = true;
        HttpResponse response;
        if (proxy == ProxyMode::none) {
            auto fixed = session(*operation, false);
            if (fixed) response = get(*fixed, request, *operation, operation->token);
            else response.error = HttpError::cancelled;
        } else {
            if (token.cancelled()) response.error = HttpError::cancelled;
            else response = hooks_.unbound_get ? hooks_.unbound_get(request, token) : http_get(request, token);
            if (token.cancelled()) {
                response.error = HttpError::cancelled;
                response.body.clear(); response.campus_area_hint.reset(); response.campus_redirect = false;
            }
        }
        const std::string token_text = token_for(response);
        std::lock_guard<std::mutex> lock(mutex);
        out = token_text;
    };
    const char* campus = "https://net.szu.edu.cn/srun_portal_pc";
    const char* pub = "https://www.apple.com/library/test/success.html";
    std::thread t1(run, campus, ProxyMode::none, std::ref(input.campus_direct));
    std::thread t2(run, pub, ProxyMode::none, std::ref(input.public_direct));
    std::thread t3, t4;
    if (system_proxy_on || include_current_path) {
        t3 = std::thread(run, campus, ProxyMode::system, std::ref(input.campus_system));
        t4 = std::thread(run, pub, ProxyMode::system, std::ref(input.public_system));
    }
    t1.join();
    t2.join();
    if (t3.joinable()) t3.join();
    if (t4.joinable()) t4.join();
    return input;
}

}  // namespace szu::win
