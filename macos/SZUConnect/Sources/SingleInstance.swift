#if os(macOS)
import Foundation
import Darwin

enum AppStartupSignals {
    static func configure() {
        // Install once before any model or network worker starts. With curl's
        // CURLOPT_NOSIGNAL, broken connections must return EPIPE, not kill the app.
        signal(SIGPIPE, SIG_IGN)
    }
}

/// An open descriptor owns the lock. The file is never unlinked, including on exit.
final class SingleInstanceLock {
    private let descriptor: Int32
    private init(descriptor: Int32) { self.descriptor = descriptor }
    deinit { close(descriptor) }

    private static func openFile(bundleIdentifier: String, cacheDirectory: URL,
                                 preview: Bool, create: Bool) throws -> Int32 {
        guard !bundleIdentifier.isEmpty, bundleIdentifier.utf8.count <= 200,
              bundleIdentifier.utf8.allSatisfy({ (48...57).contains($0) || (65...90).contains($0)
                  || (97...122).contains($0) || [45, 46, 95].contains($0) }) else {
            throw POSIXError(.EINVAL)
        }
        let directory = open(cacheDirectory.path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)
        guard directory >= 0 else { throw lastError() }
        defer { close(directory) }
        var directoryInfo = stat()
        guard fstat(directory, &directoryInfo) == 0 else { throw lastError() }
        guard directoryInfo.st_uid == geteuid(), directoryInfo.st_mode & 0o022 == 0 else {
            throw POSIXError(.EACCES)
        }
        let name = bundleIdentifier + (preview ? ".preview.lock" : ".instance.lock")
        let access = create ? O_RDWR | O_CREAT : O_RDONLY
        let fd = openat(directory, name, access | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, 0o600)
        guard fd >= 0 else { throw lastError() }
        var retained = false
        defer { if !retained { close(fd) } }
        var info = stat()
        guard fstat(fd, &info) == 0 else { throw lastError() }
        guard info.st_mode & S_IFMT == S_IFREG, info.st_uid == geteuid(), info.st_nlink == 1 else {
            throw POSIXError(.EACCES)
        }
        retained = true
        return fd
    }

    // Keep the production flock compatible with older releases. A separate
    // process lock lets us identify the preview without storing a stale PID.
    private static var previewLock: Darwin.flock {
        Darwin.flock(l_start: 0, l_len: 0, l_pid: 0, l_type: Int16(F_WRLCK), l_whence: Int16(SEEK_SET))
    }

    /// Only a *different* process may query this record. Closing a second
    /// descriptor in the owner process would release its own POSIX locks.
    static func previewOwner(bundleIdentifier: String, cacheDirectory: URL) -> pid_t? {
        guard let fd = try? openFile(bundleIdentifier: bundleIdentifier, cacheDirectory: cacheDirectory,
                                     preview: true, create: false) else { return nil }
        defer { close(fd) }
        var record = previewLock
        guard fcntl(fd, F_GETLK, &record) == 0, record.l_type == F_WRLCK, record.l_pid > 0 else { return nil }
        return record.l_pid
    }

    static func acquire(bundleIdentifier: String, cacheDirectory: URL, preview: Bool = false) throws -> SingleInstanceLock? {
        let fd = try openFile(bundleIdentifier: bundleIdentifier, cacheDirectory: cacheDirectory,
                              preview: preview, create: true)
        var retained = false
        defer { if !retained { close(fd) } }
        guard fchmod(fd, 0o600) == 0 else { throw lastError() }
        if preview {
            var record = previewLock
            guard fcntl(fd, F_SETLK, &record) == 0 else {
                if errno == EAGAIN || errno == EACCES { return nil }
                throw lastError()
            }
        } else if flock(fd, LOCK_EX | LOCK_NB) != 0 {
            if errno == EWOULDBLOCK { return nil }
            throw lastError()
        }
        retained = true
        return SingleInstanceLock(descriptor: fd)
    }

    private static func lastError() -> POSIXError { POSIXError(POSIXErrorCode(rawValue: errno) ?? .EIO) }
}
#endif
