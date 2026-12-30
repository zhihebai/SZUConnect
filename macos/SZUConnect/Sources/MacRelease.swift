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
    var notes: URL { URL(string: SharedLinks.projectURL + "/releases/tag/v" + version.text)! }
    static let maxBytes = 64 * 1024 * 1024
    static let feed = URL(string: "https://api.github.com/repos/zhihebai/SZUConnect/releases?per_page=30")!

    private struct Entry: Decodable {
        struct Asset: Decodable {
            let name, state, browser_download_url: String
            let digest: String?
            let size: Int
        }
        let tag_name: String
        let draft, prerelease: Bool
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
            best = Self(version: version, url: url, count: asset.size, digest: String(digest.dropFirst(7)).lowercased())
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

enum MacReleaseClient {
    static func fetch(_ release: MacRelease? = nil, progress: @Sendable (Int) -> Void = { _ in }) async throws -> Data {
        let config = URLSessionConfiguration.ephemeral
        config.httpCookieStorage = nil
        config.urlCredentialStorage = nil
        config.urlCache = nil
        config.timeoutIntervalForRequest = 20
        config.timeoutIntervalForResource = release == nil ? 30 : 240
        let session = URLSession(configuration: config)
        defer { session.invalidateAndCancel() }
        var request = URLRequest(url: release?.url ?? MacRelease.feed)
        request.setValue("SZUConnect-macOS", forHTTPHeaderField: "User-Agent")
        request.setValue(release == nil ? "application/vnd.github+json" : "application/octet-stream", forHTTPHeaderField: "Accept")
        let limit = release?.count ?? 2 * 1024 * 1024
        let (stream, response) = try await session.bytes(for: request, delegate: ReleaseRedirects(downloading: release != nil))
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
