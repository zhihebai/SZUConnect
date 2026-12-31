#if os(macOS)
import Foundation
import CryptoKit

struct MacVersion: Comparable, Sendable {
    let components: [Int]
    init?(_ value: String) {
        let parts = value.split(separator: ".", omittingEmptySubsequences: false)
        guard parts.count == 3, parts.allSatisfy({ (1...8).contains($0.utf8.count) }),
              parts.allSatisfy({ part in Int(part).map { $0 >= 0 && String($0) == part } == true }) else { return nil }
        components = parts.compactMap { Int($0) }
    }
    static func < (lhs: Self, rhs: Self) -> Bool { lhs.components.lexicographicallyPrecedes(rhs.components) }
    var text: String { components.map(String.init).joined(separator: ".") }
}

enum UpdateFailure: Error { case connection, unavailable, invalid, location, installation }

struct MacRelease: Sendable, Equatable {
    let version: MacVersion
    let url: URL
    let count: Int
    let digest: String
    var changes: [String] = []
    var notes: URL { URL(string: SharedLinks.projectURL + "/releases/tag/v" + version.text)! }
    static let maxBytes = 64 * 1024 * 1024
    static let feed = URL(string: "https://api.github.com/repos/zhihebai/SZUConnect/releases?per_page=30")!

    func sameInstaller(as other: Self) -> Bool {
        version == other.version && url == other.url && count == other.count && digest == other.digest
    }

    // Only plain list items are shown in-app. The release page keeps the full Markdown.
    private struct Notes: Decodable {
        let text: String?

        init(from decoder: Decoder) {
            text = try? decoder.singleValueContainer().decode(String.self)
        }

        var changes: [String] {
            guard let text, text.utf8.count <= 32 * 1024,
                  !text.contains("```"), !text.contains("~~~"), !text.contains("<!--") else { return [] }
            var include = true
            var result: [String] = []
            for line in text.split(whereSeparator: \.isNewline) {
                let heading = line.trimmingCharacters(in: .whitespaces).lowercased()
                if heading.first == "#" {
                    include = heading == "## macos" || heading == "## 通用"
                    continue
                }
                guard include, line.hasPrefix("- ") || line.hasPrefix("* ") else { continue }
                let item = line.dropFirst(2).trimmingCharacters(in: .whitespaces)
                guard !item.isEmpty, item.utf8.count <= 1024,
                      item.rangeOfCharacter(from: .controlCharacters) == nil,
                      !item.contains(where: { "<>[]`".contains($0) }),
                      !["windows", "://", "www.", "javascript:", "data:"].contains(where: { heading.contains($0) })
                else { continue }
                let summary = item.count > 100 ? String(item.prefix(99)) + "…" : item
                if !result.contains(summary) { result.append(summary) }
                if result.count == 4 { break }
            }
            return result
        }
    }

    private struct Entry: Decodable {
        struct Asset: Decodable {
            let name, state, browser_download_url: String
            let digest: String?
            let size: Int
        }
        let tag_name: String
        let draft, prerelease: Bool
        let body: Notes?
        let assets: [Asset]
    }

    // A Windows-only release may be newer than the latest Mac release.
    static func newest(in data: Data, after current: MacVersion) throws -> Self? {
        let entries = try JSONDecoder().decode([Entry].self, from: data)
        var best: MacRelease?
        var incomplete = false
        for item in entries where !item.draft && !item.prerelease && item.tag_name.hasPrefix("v") {
            guard let version = MacVersion(String(item.tag_name.dropFirst())),
                  version > (best?.version ?? current) else { continue }
            let name = "SZUConnect-\(version.text)-macOS-universal.dmg"
            let matches = item.assets.filter { $0.name == name }
            guard let asset = matches.first else { continue }
            let path = SharedLinks.projectURL + "/releases/download/" + item.tag_name + "/" + name
            guard matches.count == 1, asset.state == "uploaded", asset.browser_download_url == path,
                  let url = URL(string: path), (1...maxBytes).contains(asset.size),
                  let digest = asset.digest, digest.hasPrefix("sha256:"), digest.utf8.count == 71,
                  digest.dropFirst(7).allSatisfy(\.isHexDigit) else { incomplete = true; continue }
            best = Self(version: version, url: url, count: asset.size, digest: String(digest.dropFirst(7)).lowercased(),
                        changes: item.body?.changes ?? [])
        }
        if best == nil && incomplete { throw UpdateFailure.unavailable }
        return best
    }

    func validate(_ bytes: Data) throws {
        guard bytes.count == count, SHA256.hash(data: bytes).map({ String(format: "%02x", $0) }).joined() == digest
        else { throw UpdateFailure.invalid }
    }
}

private final class ReleaseRedirects: NSObject, URLSessionTaskDelegate {
    let downloading: Bool
    init(downloading: Bool) { self.downloading = downloading }
    static func allowed(_ url: URL) -> Bool {
        let hosts = ["github.com", "release-assets.githubusercontent.com", "objects.githubusercontent.com",
                     "github-releases.githubusercontent.com"]
        return url.scheme == "https" && url.user == nil && url.password == nil && url.port == nil
            && hosts.contains(url.host?.lowercased() ?? "")
    }
    func urlSession(_ session: URLSession, task: URLSessionTask, willPerformHTTPRedirection response: HTTPURLResponse,
                    newRequest request: URLRequest, completionHandler: @escaping (URLRequest?) -> Void) {
        completionHandler(downloading && request.url.map(Self.allowed) == true ? request : nil)
    }
    func urlSession(_ session: URLSession, task: URLSessionTask, didReceive challenge: URLAuthenticationChallenge,
                    completionHandler: @escaping (URLSession.AuthChallengeDisposition, URLCredential?) -> Void) {
        let trust = challenge.protectionSpace.authenticationMethod == NSURLAuthenticationMethodServerTrust
        completionHandler(trust ? .performDefaultHandling : .cancelAuthenticationChallenge, nil)
    }
}

actor MacReleaseClient {
    static let shared = MacReleaseClient()
    private var resumeAPI: ContinuousClock.Instant?
    private let readFeed: @Sendable () async throws -> Data
    private let fallback: @Sendable (MacVersion) async throws -> MacRelease?

    init(readFeed: @escaping @Sendable () async throws -> Data = { try await fetch() },
         fallback: @escaping @Sendable (MacVersion) async throws -> MacRelease? = { try await latestRelease(after: $0) }) {
        self.readFeed = readFeed
        self.fallback = fallback
    }

    struct RateLimit: Error {
        let delay: TimeInterval

        init?(_ response: HTTPURLResponse, now: Date = Date()) {
            let retry = response.value(forHTTPHeaderField: "Retry-After")
            let empty = response.value(forHTTPHeaderField: "X-RateLimit-Remaining") == "0"
            guard response.statusCode == 429 || (response.statusCode == 403 && (empty || retry != nil)) else { return nil }
            let reset = response.value(forHTTPHeaderField: "X-RateLimit-Reset").flatMap(TimeInterval.init)
            let remaining = empty ? (reset ?? 0) - now.timeIntervalSince1970 : 0
            let seconds = max(remaining, retry.flatMap(TimeInterval.init) ?? 0)
            delay = seconds.isFinite && seconds > 0 ? min(seconds + 1, 86400) : 900
        }
    }

    func newest(after version: MacVersion) async throws -> MacRelease? {
        try Task.checkCancellation()
        if let resumeAPI, resumeAPI > .now { return try await fallback(version) }
        do {
            let data = try await readFeed()
            try Task.checkCancellation()
            return try MacRelease.newest(in: data, after: version)
        } catch let limit as RateLimit {
            resumeAPI = .now.advanced(by: .seconds(limit.delay))
        }
        try Task.checkCancellation()
        return try await fallback(version)
    }

    static func stableVersion(_ response: HTTPURLResponse) throws -> MacVersion {
        let prefix = SharedLinks.projectURL + "/releases/tag/v"
        guard response.statusCode == 302, let target = response.value(forHTTPHeaderField: "Location"),
              target.hasPrefix(prefix), let version = MacVersion(String(target.dropFirst(prefix.count))),
              target == prefix + version.text else { throw UpdateFailure.unavailable }
        return version
    }

    static func checksum(_ data: Data, name: String) throws -> String {
        guard data.count <= 64 * 1024, let text = String(data: data, encoding: .utf8) else {
            throw UpdateFailure.unavailable
        }
        let entries = text.split(whereSeparator: \.isNewline).filter { $0.hasSuffix(name) }
        guard entries.count == 1, let line = entries.first, line.dropFirst(64) == "  " + name,
              line.prefix(64).allSatisfy({ $0.isASCII && $0.isHexDigit }) else { throw UpdateFailure.unavailable }
        return line.prefix(64).lowercased()
    }

    // The latest redirect identifies the stable tag. Rebuild both URLs here so a
    // release change cannot mix the digest of one version with another installer.
    static func latestRelease(after current: MacVersion) async throws -> MacRelease? {
        let session = makeSession(timeout: 15)
        defer { session.invalidateAndCancel() }
        func response(_ url: URL, head: Bool, asset: Bool) async throws -> (URLSession.AsyncBytes, HTTPURLResponse) {
            try Task.checkCancellation()
            var request = URLRequest(url: url)
            request.httpMethod = head ? "HEAD" : "GET"
            request.setValue("SZUConnect-macOS", forHTTPHeaderField: "User-Agent")
            let (bytes, raw) = try await session.bytes(for: request, delegate: ReleaseRedirects(downloading: asset))
            guard let http = raw as? HTTPURLResponse, !asset || http.statusCode == 200 else {
                throw UpdateFailure.unavailable
            }
            return (bytes, http)
        }

        let latest = URL(string: SharedLinks.projectURL + "/releases/latest")!
        let (_, redirect) = try await response(latest, head: true, asset: false)
        let version = try stableVersion(redirect)
        guard version > current else { return nil }
        let base = SharedLinks.projectURL + "/releases/download/v" + version.text + "/"
        let name = "SZUConnect-" + version.text + "-macOS-universal.dmg"
        let url = URL(string: base + name)!
        let (stream, _) = try await response(URL(string: base + "SHA256SUMS.txt")!, head: false, asset: true)
        var data = Data()
        for try await byte in stream {
            guard data.count < 64 * 1024 else { throw UpdateFailure.unavailable }
            data.append(byte)
        }
        let digest = try checksum(data, name: name)
        let (_, metadata) = try await response(url, head: true, asset: true)
        guard let length = metadata.value(forHTTPHeaderField: "Content-Length").flatMap(Int.init),
              (1...MacRelease.maxBytes).contains(length) else { throw UpdateFailure.unavailable }
        return MacRelease(version: version, url: url, count: length, digest: digest)
    }

    private static func makeSession(timeout: TimeInterval) -> URLSession {
        let config = URLSessionConfiguration.ephemeral
        config.httpCookieStorage = nil
        config.urlCredentialStorage = nil
        config.urlCache = nil
        config.timeoutIntervalForRequest = 20
        config.timeoutIntervalForResource = timeout
        return URLSession(configuration: config)
    }

    static func fetch(_ release: MacRelease? = nil, progress: @Sendable (Int) -> Void = { _ in }) async throws -> Data {
        let session = makeSession(timeout: release == nil ? 30 : 240)
        defer { session.invalidateAndCancel() }
        var request = URLRequest(url: release?.url ?? MacRelease.feed)
        request.setValue("SZUConnect-macOS", forHTTPHeaderField: "User-Agent")
        request.setValue(release == nil ? "application/vnd.github+json" : "application/octet-stream", forHTTPHeaderField: "Accept")
        let limit = release?.count ?? 2 * 1024 * 1024
        let (stream, response) = try await session.bytes(for: request, delegate: ReleaseRedirects(downloading: release != nil))
        if release == nil, let http = response as? HTTPURLResponse, let limit = RateLimit(http) { throw limit }
        guard let http = response as? HTTPURLResponse, http.statusCode == 200,
              http.expectedContentLength <= limit else { throw UpdateFailure.connection }
        var data = Data()
        var percent = 0
        for try await byte in stream {
            if data.count.isMultiple(of: 16384) {
                try Task.checkCancellation()
                let value = data.count * 100 / limit
                if release != nil && value > percent { percent = value; progress(value) }
            }
            guard data.count < limit else { throw UpdateFailure.invalid }
            data.append(byte)
        }
        try Task.checkCancellation()
        try release?.validate(data)
        return data
    }
}
#endif
