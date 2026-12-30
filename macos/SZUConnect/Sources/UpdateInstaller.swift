#if os(macOS)
import Foundation
import Security
import Darwin

/// A same-volume exchange leaves the previous bundle intact until restart is scheduled.
struct StagedMacUpdate: Sendable {
    let installed, replacement: URL
    let originalID, replacementID: AppUninstallFileIdentity
    let verifyOriginal: @Sendable (URL) throws -> Void
    private struct RelaunchFailure: Error {}

    func discard() {
        guard (try? AppUninstallTrash.identity(replacement)) == replacementID else { return }
        try? FileManager.default.removeItem(at: replacement)
        _ = rmdir(replacement.deletingLastPathComponent().path)
    }

    private func matches(swapped: Bool) -> Bool {
        (try? AppUninstallTrash.identity(installed)) == (swapped ? replacementID : originalID) &&
        (try? AppUninstallTrash.identity(replacement)) == (swapped ? originalID : replacementID)
    }

    // Commit and schedule in one turn of the main actor. Only a failed handoff needs recovery.
    @MainActor func exchange(relaunch: () throws -> Void) throws {
        try Task.checkCancellation()
        guard matches(swapped: false),
              renamex_np(replacement.path, installed.path, UInt32(RENAME_SWAP)) == 0
        else { throw UpdateFailure.installation }
        do {
            try Task.checkCancellation()
            try relaunch()
        } catch {
            throw RelaunchFailure()
        }
    }

    // Recovery must survive cancellation. Directory identity alone cannot attest to bundle contents.
    func recover(after error: Error) async {
        let swapped = error is RelaunchFailure
        await Task.detached {
            if swapped {
                do {
                    guard matches(swapped: true) else { return }
                    try verifyOriginal(replacement)
                    guard matches(swapped: true),
                          renamex_np(replacement.path, installed.path, UInt32(RENAME_SWAP)) == 0,
                          matches(swapped: false) else { return }
                    try verifyOriginal(installed)
                } catch { return } // Preserve both copies if either verification fails.
            }
            if matches(swapped: false) { discard() }
        }.value
    }

    @MainActor func scheduleReopen() throws {
        // LaunchServices must wait until the old single-instance lock is gone.
        // Neither the script nor its arguments contain any feed-supplied strings.
        let waiter = Process()
        waiter.executableURL = URL(fileURLWithPath: "/bin/sh")
        waiter.arguments = ["-c", """
            i=0
            while kill -0 "$1" 2>/dev/null; do
                [ "$i" -lt 300 ] || exit 1
                /bin/sleep 0.1
                i=$((i+1))
            done
            exec /usr/bin/open "$2"
            """, "reopen", String(getpid()), installed.path]
        waiter.environment = ["PATH": "/usr/bin:/bin"]
        waiter.standardInput = FileHandle.nullDevice
        waiter.standardOutput = FileHandle.nullDevice
        waiter.standardError = FileHandle.nullDevice
        try waiter.run()
    }
}

enum UpdateInstaller {
    private static func run(_ tool: String, _ arguments: [String], cleanup: Bool = false) throws {
        if !cleanup { try Task.checkCancellation() }
        let process = Process()
        process.executableURL = URL(fileURLWithPath: tool)
        process.arguments = arguments
        process.standardInput = FileHandle.nullDevice
        process.standardOutput = FileHandle.nullDevice
        process.standardError = FileHandle.nullDevice
        let finished = DispatchSemaphore(value: 0)
        process.terminationHandler = { _ in finished.signal() }
        try process.run()
        let deadline = ContinuousClock.now + .seconds(90)
        while finished.wait(timeout: .now() + 0.2) == .timedOut {
            if ContinuousClock.now > deadline || (!cleanup && Task.isCancelled) {
                if process.isRunning { process.terminate() }
                if finished.wait(timeout: .now() + 2) == .timedOut, process.isRunning {
                    kill(process.processIdentifier, SIGKILL)
                    process.waitUntilExit()
                }
                throw UpdateFailure.invalid
            }
        }
        guard process.terminationStatus == 0 else { throw UpdateFailure.invalid }
    }

    static func requirement(for team: String) throws -> String {
        guard team.utf8.count == 10, team.utf8.allSatisfy({ (48...57).contains($0) || (65...90).contains($0) })
        else { throw UpdateFailure.invalid }
        return "anchor apple generic and certificate 1[field.1.2.840.113635.100.6.2.6] exists" +
            " and certificate leaf[field.1.2.840.113635.100.6.1.13] exists and certificate leaf[subject.OU] = \"\(team)\""
    }

    static func prepare(_ release: MacRelease, data: Data) throws -> StagedMacUpdate {
        let app = Bundle.main.bundleURL.standardizedFileURL
        let parent = app.deletingLastPathComponent()
        let fm = FileManager.default
        guard Bundle.main.bundleIdentifier == AppUninstallService.bundleIdentifier,
              ["/Applications", fm.homeDirectoryForCurrentUser.appendingPathComponent("Applications").path].contains(parent.path),
              app.resolvingSymlinksInPath().path == app.path, fm.isWritableFile(atPath: parent.path),
              let current = MacVersion(AppBuildInfo.version), release.version > current else { throw UpdateFailure.location }
        return try stage(release, data: data, app: app, current: current, team: signingTeam())
    }

    static func recheck(_ item: StagedMacUpdate, version: MacVersion) async throws {
        guard let current = MacVersion(AppBuildInfo.version), current < version,
              item.installed == Bundle.main.bundleURL.standardizedFileURL else { throw UpdateFailure.invalid }
        let publisher = try requirement(for: signingTeam())
        try verify(item.installed, version: current, publisher: publisher)
        try verify(item.replacement, version: version, publisher: publisher)
    }

    private static func signingTeam() throws -> String {
        var running: SecCode?, signed: SecStaticCode?, info: CFDictionary?
        guard SecCodeCopySelf([], &running) == errSecSuccess, let running,
              SecCodeCopyStaticCode(running, [], &signed) == errSecSuccess, let signed,
              SecCodeCopySigningInformation(signed, SecCSFlags(rawValue: kSecCSSigningInformation), &info) == errSecSuccess,
              let team = (info as? [String: Any])?[kSecCodeInfoTeamIdentifier as String] as? String
        else { throw UpdateFailure.invalid }
        return team
    }

    static func stage(_ release: MacRelease, data: Data, app: URL, current: MacVersion, team: String) throws -> StagedMacUpdate {
        let originalID = try AppUninstallTrash.identity(app)
        let publisher = try requirement(for: team)
        try release.validate(data)
        guard release.version > current else { throw UpdateFailure.invalid }
        let originalBuild = try verify(app, version: current, publisher: publisher)
        let fm = FileManager.default
        let scratch = fm.temporaryDirectory.appendingPathComponent(UUID().uuidString, isDirectory: true)
        try fm.createDirectory(at: scratch, withIntermediateDirectories: false, attributes: [.posixPermissions: 0o700])
        let image = scratch.appendingPathComponent("update.dmg")
        let mount = scratch.appendingPathComponent("volume", isDirectory: true)
        defer {
            // Never recursively delete a mountpoint, even on partial attach/detach failure.
            try? fm.removeItem(at: image)
            _ = rmdir(mount.path)
            _ = rmdir(scratch.path)
        }
        try data.write(to: image, options: .withoutOverwriting)
        try run("/usr/bin/codesign", ["--verify", "--strict", "-R=" + publisher, image.path])
        try run("/usr/sbin/spctl", ["--assess", "--type", "open", "--context", "context:primary-signature", image.path])
        defer {
            if fm.fileExists(atPath: mount.path) {
                try? run("/usr/bin/hdiutil", ["detach", mount.path], cleanup: true)
            }
        }
        try run("/usr/bin/hdiutil", ["attach", "-readonly", "-nobrowse", "-noautoopen", "-mountpoint", mount.path, image.path])
        let source = mount.appendingPathComponent(SharedCopy.t("app.name") + ".app", isDirectory: true)
        try verify(source, version: release.version, publisher: publisher)
        // macOS manages the lifetime of this private same-volume replacement directory.
        // On success it holds the previous app, outside the user's Applications folder.
        let directory: URL
        do {
            directory = try fm.url(for: .itemReplacementDirectory, in: .userDomainMask,
                                   appropriateFor: app, create: true)
        }
        catch { throw UpdateFailure.location }
        let replacement = directory.appendingPathComponent(app.lastPathComponent, isDirectory: true)
        do {
            try run("/usr/bin/ditto", [source.path, replacement.path])
            let newID = try AppUninstallTrash.identity(replacement)
            try verify(replacement, version: release.version, publisher: publisher)
            try Task.checkCancellation()
            return StagedMacUpdate(installed: app, replacement: replacement, originalID: originalID, replacementID: newID) { candidate in
                guard try verify(candidate, version: current, publisher: publisher) == originalBuild
                else { throw UpdateFailure.invalid }
            }
        } catch {
            try? fm.removeItem(at: directory)
            throw error
        }
    }

    @discardableResult
    private static func verify(_ app: URL, version: MacVersion, publisher: String) throws -> String {
        _ = try AppUninstallTrash.identity(app)
        let identifier = AppUninstallService.bundleIdentifier
        let requirement = publisher + " and identifier \"\(identifier)\""
        try run("/usr/bin/codesign", ["--verify", "--deep", "--strict", "--all-architectures", "-R=" + requirement, app.path])
        try run("/usr/sbin/spctl", ["--assess", "--type", "execute", app.path])
        let plist = try Data(contentsOf: app.appendingPathComponent("Contents/Info.plist"))
        guard let info = try PropertyListSerialization.propertyList(from: plist, format: nil) as? [String: Any],
              info["CFBundleIdentifier"] as? String == identifier,
              info["CFBundleExecutable"] as? String == "SZUConnect",
              FileManager.default.isExecutableFile(atPath: app.appendingPathComponent("Contents/MacOS/SZUConnect").path),
              info["CFBundleShortVersionString"] as? String == version.text,
              let build = info["CFBundleVersion"] as? String, (Int(build) ?? 0) > 0,
              let minimum = info["LSMinimumSystemVersion"] as? String,
              let os = MacVersion(minimum) ?? MacVersion(minimum + ".0"),
              ProcessInfo.processInfo.isOperatingSystemAtLeast(OperatingSystemVersion(
                majorVersion: os.components[0], minorVersion: os.components[1], patchVersion: os.components[2]))
        else { throw UpdateFailure.invalid }
        return build
    }
}
#endif
