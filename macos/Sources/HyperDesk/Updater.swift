import AppKit
import CryptoKit
import Darwin
import Foundation

struct AppUpdaterSnapshot: Equatable, Sendable {
    enum State: String, Equatable, Sendable {
        case idle
        case checking
        case available
        case downloading
        case verifying
        case installing
        case error
    }

    var current: String
    var available: String?
    var notes: String?
    var state: State
    var progress: Double
    var error: String?

    var isBusy: Bool {
        state == .checking || state == .downloading || state == .verifying || state == .installing
    }

    var dictionary: [String: Any] {
        var d: [String: Any] = [
            "current": current,
            "state": state.rawValue,
            "progress": progress
        ]
        if let available, !available.isEmpty { d["available"] = available }
        if let notes, !notes.isEmpty { d["notes"] = notes }
        if let error, !error.isEmpty { d["error"] = error }
        return d
    }
}

struct UpdaterManifest: Equatable, Sendable {
    struct PlatformAsset: Equatable, Sendable {
        let url: URL
        let sha256: String
        let size: Int64
        let signature: String
    }

    let version: String
    let notes: String
    let pubDate: String
    let asset: PlatformAsset
}

enum UpdaterError: LocalizedError, Sendable {
    case invalidManifest(String)
    case disallowedURL(String)
    case invalidSignature
    case checksumMismatch
    case sizeMismatch
    case bundleValidationFailed(String)
    case notAppBundle
    case installFailed(String)

    var errorDescription: String? {
        switch self {
        case .invalidManifest(let msg): return "Invalid update metadata: \(msg)"
        case .disallowedURL(let msg): return "Blocked update URL: \(msg)"
        case .invalidSignature: return "Update signature verification failed."
        case .checksumMismatch: return "Downloaded update checksum did not match."
        case .sizeMismatch: return "Downloaded update size did not match."
        case .bundleValidationFailed(let msg): return "Update bundle validation failed: \(msg)"
        case .notAppBundle: return "In-app updates require running from HyperDesk.app."
        case .installFailed(let msg): return "Could not install update: \(msg)"
        }
    }
}

/// Signed GitHub Releases macOS auto-updater with identity-preserving `Contents` swap.
actor AppUpdater {
    static let platformKey = "darwin-aarch64"
    static let bundleIdentifier = "io.github.nepenth.hyperdesk"
    static let canonicalPrefix = "hyperdesk-update-v1"
    static let embeddedPublicKeyBase64 = "eZ9ATC2cSVCjfV0oZt/SyUIfsWCF3CpoD/wiGWp4Q3g="
    static let defaultEndpoint = URL(string: "https://github.com/nepenth/hyperdesk/releases/latest/download/latest.json")!
    static let maxArchiveBytes: Int64 = 100 * 1024 * 1024
    static let allowedHosts: Set<String> = [
        "github.com",
        "objects.githubusercontent.com",
        "release-assets.githubusercontent.com"
    ]

    private let currentVersion: String
    private let endpointURL: URL
    private let publicKeyBase64: String
    private let allowLoopbackForTests: Bool
    private var latestManifest: UpdaterManifest?
    private var periodicTask: Task<Void, Never>?
    private var installTask: Task<Void, Never>?
    private var stateChangeHandler: (@Sendable (AppUpdaterSnapshot) -> Void)?

    private(set) var snapshot: AppUpdaterSnapshot

    init(
        currentVersion: String = HostController.appVersion,
        endpointURL: URL? = nil,
        publicKeyBase64: String? = nil
    ) {
        self.currentVersion = currentVersion
        if let endpointURL {
            self.endpointURL = endpointURL
            self.allowLoopbackForTests = Self.isLoopbackURL(endpointURL)
        } else if let raw = ProcessInfo.processInfo.environment["HYPERDESK_UPDATER_ENDPOINT"],
                  let parsed = URL(string: raw) {
            self.endpointURL = parsed
            self.allowLoopbackForTests = Self.isLoopbackURL(parsed)
        } else {
            self.endpointURL = Self.defaultEndpoint
            self.allowLoopbackForTests = false
        }
        self.publicKeyBase64 = publicKeyBase64
            ?? ProcessInfo.processInfo.environment["HYPERDESK_UPDATER_PUBKEY"]
            ?? Self.embeddedPublicKeyBase64
        self.snapshot = AppUpdaterSnapshot(
            current: currentVersion,
            available: nil,
            notes: nil,
            state: .idle,
            progress: 0,
            error: nil
        )
    }

    func setOnStateChange(_ handler: (@Sendable (AppUpdaterSnapshot) -> Void)?) {
        self.stateChangeHandler = handler
    }

    func startPeriodicChecks() {
        guard periodicTask == nil else { return }
        periodicTask = Task { [weak self] in
            try? await Task.sleep(for: .seconds(15))
            while !Task.isCancelled {
                guard let self else { return }
                _ = await self.checkForUpdates(userInitiated: false)
                try? await Task.sleep(for: .seconds(6 * 3600))
            }
        }
    }

    func stop() {
        periodicTask?.cancel()
        periodicTask = nil
    }

    func checkForUpdates(userInitiated: Bool) async -> AppUpdaterSnapshot {
        if snapshot.state == .downloading || snapshot.state == .verifying || snapshot.state == .installing {
            return snapshot
        }
        if userInitiated {
            publish(AppUpdaterSnapshot(
                current: currentVersion,
                available: snapshot.available,
                notes: snapshot.notes,
                state: .checking,
                progress: 0,
                error: nil
            ))
        }
        do {
            let manifest = try await fetchManifest()
            if Self.compareSemver(manifest.version, currentVersion) > 0 {
                latestManifest = manifest
                publish(AppUpdaterSnapshot(
                    current: currentVersion,
                    available: manifest.version,
                    notes: manifest.notes,
                    state: .available,
                    progress: 0,
                    error: nil
                ))
            } else {
                latestManifest = nil
                publish(AppUpdaterSnapshot(
                    current: currentVersion,
                    available: nil,
                    notes: nil,
                    state: .idle,
                    progress: 0,
                    error: nil
                ))
            }
        } catch {
            NSLog("HyperDesk updater check failed: %@", error.localizedDescription)
            if userInitiated {
                publish(AppUpdaterSnapshot(
                    current: currentVersion,
                    available: snapshot.available,
                    notes: snapshot.notes,
                    state: .error,
                    progress: 0,
                    error: error.localizedDescription
                ))
            }
        }
        return snapshot
    }

    func startInstall() async -> AppUpdaterSnapshot {
        if snapshot.state == .downloading || snapshot.state == .verifying || snapshot.state == .installing {
            return snapshot
        }
        if latestManifest == nil {
            _ = await checkForUpdates(userInitiated: true)
        }
        guard let manifest = latestManifest else {
            return snapshot
        }
        publish(AppUpdaterSnapshot(
            current: currentVersion,
            available: manifest.version,
            notes: manifest.notes,
            state: .downloading,
            progress: 0,
            error: nil
        ))
        installTask = Task { [weak self] in
            guard let self else { return }
            await self.performInstall(manifest)
        }
        return snapshot
    }

    private func publish(_ next: AppUpdaterSnapshot) {
        snapshot = next
        stateChangeHandler?(next)
    }

    private func fetchManifest() async throws -> UpdaterManifest {
        guard Self.isAllowedURL(endpointURL, allowLoopback: allowLoopbackForTests) else {
            throw UpdaterError.disallowedURL(endpointURL.absoluteString)
        }
        var request = URLRequest(url: endpointURL)
        request.cachePolicy = .reloadIgnoringLocalCacheData
        request.timeoutInterval = 20
        request.setValue("HyperDesk/\(currentVersion) (macOS)", forHTTPHeaderField: "User-Agent")

        let (data, response) = try await URLSession.shared.data(for: request)
        guard let http = response as? HTTPURLResponse, (200...299).contains(http.statusCode) else {
            let code = (response as? HTTPURLResponse)?.statusCode ?? 0
            throw UpdaterError.invalidManifest("HTTP \(code)")
        }
        return try Self.parseManifest(data, allowLoopback: allowLoopbackForTests)
    }

    private func performInstall(_ manifest: UpdaterManifest) async {
        var tempArchiveURL: URL?
        var stagingRoot: URL?
        defer {
            if let tempArchiveURL { try? FileManager.default.removeItem(at: tempArchiveURL) }
            if let stagingRoot { try? FileManager.default.removeItem(at: stagingRoot) }
        }
        do {
            guard let appURL = Self.currentAppBundleURL() else {
                throw UpdaterError.notAppBundle
            }
            guard Self.isAllowedURL(manifest.asset.url, allowLoopback: allowLoopbackForTests) else {
                throw UpdaterError.disallowedURL(manifest.asset.url.absoluteString)
            }
            guard manifest.asset.size > 0, manifest.asset.size <= Self.maxArchiveBytes else {
                throw UpdaterError.sizeMismatch
            }

            let tmpArchive = FileManager.default.temporaryDirectory
                .appendingPathComponent("hyperdesk-update-\(UUID().uuidString).tar.xz")
            tempArchiveURL = tmpArchive

            let (downloadedSHA, downloadedSize) = try await downloadArchive(
                from: manifest.asset.url,
                expectedSize: manifest.asset.size,
                to: tmpArchive
            )

            publish(AppUpdaterSnapshot(
                current: currentVersion,
                available: manifest.version,
                notes: manifest.notes,
                state: .verifying,
                progress: 1.0,
                error: nil
            ))

            guard downloadedSize == manifest.asset.size else {
                throw UpdaterError.sizeMismatch
            }
            guard downloadedSHA.lowercased() == manifest.asset.sha256.lowercased() else {
                throw UpdaterError.checksumMismatch
            }
            let payload = Self.canonicalPayload(
                version: manifest.version,
                platform: Self.platformKey,
                sha256Hex: downloadedSHA,
                size: downloadedSize
            )
            guard Self.verifyEd25519(
                payload: payload,
                signatureBase64: manifest.asset.signature,
                publicKeyBase64: publicKeyBase64
            ) else {
                throw UpdaterError.invalidSignature
            }

            publish(AppUpdaterSnapshot(
                current: currentVersion,
                available: manifest.version,
                notes: manifest.notes,
                state: .installing,
                progress: 1.0,
                error: nil
            ))

            let stageDir = try Self.makeSameVolumeStagingDirectory(for: appURL)
            stagingRoot = stageDir

            try await Self.extractTarXZ(archive: tmpArchive, destination: stageDir)
            let stagedApp = stageDir.appendingPathComponent("HyperDesk.app")
            try Self.validateExtractedBundle(at: stagedApp, verifyCodeSign: true)

            try Self.installPreservingIdentity(appURL: appURL, stagedAppURL: stagedApp)
            Self.refreshBundleRegistration(appURL: appURL)
            try Self.spawnRelaunchHelper(pid: ProcessInfo.processInfo.processIdentifier, appURL: appURL)

            await MainActor.run {
                NSApp?.terminate(nil)
            }
            try? await Task.sleep(for: .seconds(1.5))
            Darwin.exit(0)
        } catch {
            NSLog("HyperDesk updater install failed: %@", error.localizedDescription)
            publish(AppUpdaterSnapshot(
                current: currentVersion,
                available: manifest.version,
                notes: manifest.notes,
                state: .error,
                progress: 0,
                error: error.localizedDescription
            ))
        }
    }

    private func downloadArchive(
        from url: URL,
        expectedSize: Int64,
        to destination: URL
    ) async throws -> (sha256: String, size: Int64) {
        var request = URLRequest(url: url)
        request.cachePolicy = .reloadIgnoringLocalCacheData
        request.timeoutInterval = 120
        request.setValue("HyperDesk/\(currentVersion) (macOS)", forHTTPHeaderField: "User-Agent")

        let (downloadedURL, response) = try await URLSession.shared.download(for: request)
        defer { try? FileManager.default.removeItem(at: downloadedURL) }
        guard let http = response as? HTTPURLResponse, (200...299).contains(http.statusCode) else {
            let code = (response as? HTTPURLResponse)?.statusCode ?? 0
            throw UpdaterError.installFailed("Download failed (HTTP \(code)).")
        }
        if let finalURL = http.url, !Self.isAllowedURL(finalURL, allowLoopback: allowLoopbackForTests) {
            throw UpdaterError.disallowedURL(finalURL.absoluteString)
        }

        let fm = FileManager.default
        if fm.fileExists(atPath: destination.path) {
            try fm.removeItem(at: destination)
        }
        try fm.moveItem(at: downloadedURL, to: destination)
        try fm.setAttributes([.posixPermissions: 0o600], ofItemAtPath: destination.path)

        let handle = try FileHandle(forReadingFrom: destination)
        defer { try? handle.close() }
        var hasher = SHA256()
        var total: Int64 = 0
        while let chunk = try handle.read(upToCount: 65536), !chunk.isEmpty {
            total += Int64(chunk.count)
            if total > Self.maxArchiveBytes {
                throw UpdaterError.sizeMismatch
            }
            hasher.update(data: chunk)
        }
        let digest = hasher.finalize().map { String(format: "%02x", $0) }.joined()
        return (digest, total)
    }

    // MARK: - Pure Verification & Install Helpers (Unit-Tested)

    static func canonicalPayload(version: String, platform: String, sha256Hex: String, size: Int64) -> Data {
        Data("\(canonicalPrefix)\n\(version)\n\(platform)\n\(sha256Hex.lowercased())\n\(size)\n".utf8)
    }

    static func verifyEd25519(payload: Data, signatureBase64: String, publicKeyBase64: String) -> Bool {
        guard let keyBytes = Data(base64Encoded: publicKeyBase64),
              let sigBytes = Data(base64Encoded: signatureBase64),
              let pubKey = try? Curve25519.Signing.PublicKey(rawRepresentation: keyBytes) else {
            return false
        }
        return pubKey.isValidSignature(sigBytes, for: payload)
    }

    static func parseManifest(_ data: Data, allowLoopback: Bool = false) throws -> UpdaterManifest {
        guard let root = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            throw UpdaterError.invalidManifest("JSON object expected.")
        }
        guard let rawVersion = root["version"] as? String else {
            throw UpdaterError.invalidManifest("Missing version.")
        }
        let version = rawVersion.hasPrefix("v") ? String(rawVersion.dropFirst()) : rawVersion
        guard parseSemver(version) != nil else {
            throw UpdaterError.invalidManifest("Invalid version '\(rawVersion)'.")
        }
        guard let platforms = root["platforms"] as? [String: Any],
              let entry = platforms[platformKey] as? [String: Any],
              let urlStr = entry["url"] as? String,
              let url = URL(string: urlStr),
              let sha256 = entry["sha256"] as? String,
              sha256.count == 64,
              sha256.allSatisfy({ $0.isHexDigit }),
              let rawSize = (entry["size"] as? NSNumber)?.int64Value,
              rawSize > 0, rawSize <= maxArchiveBytes,
              let signature = entry["signature"] as? String,
              !signature.isEmpty else {
            throw UpdaterError.invalidManifest("Missing or invalid \(platformKey) platform metadata.")
        }
        guard isAllowedURL(url, allowLoopback: allowLoopback) else {
            throw UpdaterError.disallowedURL(url.absoluteString)
        }
        let notes = (root["notes"] as? String) ?? ""
        let pubDate = (root["pub_date"] as? String) ?? ""
        return UpdaterManifest(
            version: version,
            notes: notes,
            pubDate: pubDate,
            asset: UpdaterManifest.PlatformAsset(
                url: url,
                sha256: sha256.lowercased(),
                size: rawSize,
                signature: signature
            )
        )
    }

    static func parseSemver(_ raw: String) -> (Int, Int, Int)? {
        let trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        let stripped = trimmed.hasPrefix("v") ? String(trimmed.dropFirst()) : trimmed
        let core = stripped.split(separator: "-", maxSplits: 1).first.map(String.init) ?? stripped
        let parts = core.split(separator: ".")
        guard parts.count == 3,
              let major = Int(parts[0]), major >= 0,
              let minor = Int(parts[1]), minor >= 0,
              let patch = Int(parts[2]), patch >= 0 else {
            return nil
        }
        return (major, minor, patch)
    }

    static func compareSemver(_ lhs: String, _ rhs: String) -> Int {
        guard let a = parseSemver(lhs), let b = parseSemver(rhs) else { return 0 }
        if a.0 != b.0 { return a.0 < b.0 ? -1 : 1 }
        if a.1 != b.1 { return a.1 < b.1 ? -1 : 1 }
        if a.2 != b.2 { return a.2 < b.2 ? -1 : 1 }
        return 0
    }

    static func isLoopbackURL(_ url: URL) -> Bool {
        guard let host = url.host?.lowercased() else { return false }
        return host == "127.0.0.1" || host == "localhost"
    }

    static func isAllowedURL(_ url: URL, allowLoopback: Bool) -> Bool {
        guard let scheme = url.scheme?.lowercased(), let host = url.host?.lowercased() else {
            return false
        }
        if allowLoopback && (scheme == "http" || scheme == "https") && isLoopbackURL(url) {
            return true
        }
        guard scheme == "https" else { return false }
        return allowedHosts.contains(host)
    }

    static func currentAppBundleURL() -> URL? {
        let bundleURL = Bundle.main.bundleURL.resolvingSymlinksInPath()
        guard bundleURL.pathExtension == "app" else { return nil }
        let contents = bundleURL.appendingPathComponent("Contents")
        var isDir: ObjCBool = false
        guard FileManager.default.fileExists(atPath: contents.path, isDirectory: &isDir), isDir.boolValue else {
            return nil
        }
        return bundleURL
    }

    static func makeSameVolumeStagingDirectory(for appURL: URL) throws -> URL {
        var appStat = stat()
        guard lstat(appURL.path, &appStat) == 0 else {
            throw UpdaterError.installFailed("Cannot stat \(appURL.path).")
        }
        let candidates = [
            FileManager.default.temporaryDirectory,
            appURL.deletingLastPathComponent()
        ]
        for dir in candidates {
            var dirStat = stat()
            if stat(dir.path, &dirStat) == 0, dirStat.st_dev == appStat.st_dev {
                let stage = dir.appendingPathComponent(".hyperdesk-update-\(UUID().uuidString)")
                try FileManager.default.createDirectory(at: stage, withIntermediateDirectories: true, attributes: [.posixPermissions: 0o700])
                return stage
            }
        }
        throw UpdaterError.installFailed("No writable staging directory on the same volume as HyperDesk.app.")
    }

    static func extractTarXZ(archive: URL, destination: URL) async throws {
        try await Task.detached(priority: .userInitiated) {
            let proc = Process()
            proc.executableURL = URL(fileURLWithPath: "/usr/bin/tar")
            proc.arguments = ["-xJf", archive.path, "-C", destination.path]
            let errPipe = Pipe()
            proc.standardError = errPipe
            try proc.run()
            proc.waitUntilExit()
            guard proc.terminationStatus == 0 else {
                let msg = String(data: errPipe.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8) ?? ""
                throw UpdaterError.installFailed("Archive extraction failed: \(msg.trimmingCharacters(in: .whitespacesAndNewlines))")
            }
        }.value
    }

    static func validateExtractedBundle(at stagedApp: URL, verifyCodeSign: Bool) throws {
        let fm = FileManager.default
        var isDir: ObjCBool = false
        guard fm.fileExists(atPath: stagedApp.path, isDirectory: &isDir), isDir.boolValue else {
            throw UpdaterError.bundleValidationFailed("Archive did not contain HyperDesk.app.")
        }
        let topEntries = (try fm.contentsOfDirectory(atPath: stagedApp.path)).filter { $0 != ".DS_Store" }
        guard topEntries == ["Contents"] else {
            throw UpdaterError.bundleValidationFailed("Unexpected top-level bundle entries: \(topEntries)")
        }
        try validateSymlinksWithinBundle(root: stagedApp)

        let plistURL = stagedApp.appendingPathComponent("Contents/Info.plist")
        guard let plistData = try? Data(contentsOf: plistURL),
              let plist = try? PropertyListSerialization.propertyList(from: plistData, format: nil) as? [String: Any],
              (plist["CFBundleIdentifier"] as? String) == bundleIdentifier else {
            throw UpdaterError.bundleValidationFailed("Bundle identifier mismatch.")
        }
        let exeURL = stagedApp.appendingPathComponent("Contents/MacOS/HyperDesk")
        var exeIsDir: ObjCBool = false
        guard fm.fileExists(atPath: exeURL.path, isDirectory: &exeIsDir), !exeIsDir.boolValue else {
            throw UpdaterError.bundleValidationFailed("Missing Contents/MacOS/HyperDesk executable.")
        }

        if verifyCodeSign {
            let proc = Process()
            proc.executableURL = URL(fileURLWithPath: "/usr/bin/codesign")
            proc.arguments = ["--verify", "--deep", "--strict", stagedApp.path]
            let errPipe = Pipe()
            proc.standardError = errPipe
            try proc.run()
            proc.waitUntilExit()
            guard proc.terminationStatus == 0 else {
                let msg = String(data: errPipe.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8) ?? ""
                throw UpdaterError.bundleValidationFailed("codesign verification failed: \(msg.trimmingCharacters(in: .whitespacesAndNewlines))")
            }
        }
    }

    /// Rejects any symlink inside the extracted bundle that points outside the bundle root.
    static func validateSymlinksWithinBundle(root: URL) throws {
        let fm = FileManager.default
        let rootPath = root.standardizedFileURL.path
        guard let enumerator = fm.enumerator(
            at: root,
            includingPropertiesForKeys: [.isSymbolicLinkKey],
            options: []
        ) else {
            throw UpdaterError.bundleValidationFailed("Could not inspect extracted bundle.")
        }
        for case let item as URL in enumerator {
            let vals = try item.resourceValues(forKeys: [.isSymbolicLinkKey])
            guard vals.isSymbolicLink == true else { continue }
            let target = try fm.destinationOfSymbolicLink(atPath: item.path)
            if target.hasPrefix("/") {
                throw UpdaterError.bundleValidationFailed("Absolute symlink not allowed: \(item.lastPathComponent) -> \(target)")
            }
            let relPath = item.standardizedFileURL.path.replacingOccurrences(of: rootPath + "/", with: "")
            let parentComponents = (relPath as NSString).deletingLastPathComponent
                .split(separator: "/").filter { !$0.isEmpty && $0 != "." }
            var depth = parentComponents.count
            for comp in target.split(separator: "/") {
                if comp == "." || comp.isEmpty { continue }
                if comp == ".." {
                    if depth == 0 {
                        throw UpdaterError.bundleValidationFailed("Symlink escapes bundle: \(relPath) -> \(target)")
                    }
                    depth -= 1
                } else {
                    depth += 1
                }
            }
        }
    }

    /// Atomically swaps `Contents` inside `appURL` using `renamex_np(RENAME_SWAP)` so the `.app`
    /// directory inode and macOS Dock bookmark remain intact (matching Synara Desktop's macOS updater).
    static func installPreservingIdentity(appURL: URL, stagedAppURL: URL) throws {
        let installedContents = appURL.appendingPathComponent("Contents")
        let stagedContents = stagedAppURL.appendingPathComponent("Contents")
        let rc = stagedContents.path.withCString { fromPtr in
            installedContents.path.withCString { toPtr in
                renamex_np(fromPtr, toPtr, UInt32(RENAME_SWAP))
            }
        }
        if rc == 0 {
            return
        }
        let err = errno
        // Fallback when filesystem doesn't support RENAME_SWAP (e.g. non-APFS volume)
        if err == ENOTSUP || err == EOPNOTSUPP || err == ENOSYS || err == EINVAL || err == EXDEV {
            let backup = appURL.deletingLastPathComponent()
                .appendingPathComponent(".HyperDesk-prev-\(UUID().uuidString).app")
            let fm = FileManager.default
            try fm.moveItem(at: appURL, to: backup)
            do {
                try fm.moveItem(at: stagedAppURL, to: appURL)
                try? fm.removeItem(at: backup)
                return
            } catch {
                try? fm.moveItem(at: backup, to: appURL)
                throw UpdaterError.installFailed(error.localizedDescription)
            }
        }
        throw UpdaterError.installFailed(String(cString: strerror(err)))
    }

    static func refreshBundleRegistration(appURL: URL) {
        _ = utimensat(AT_FDCWD, appURL.path, nil, 0)
        let lsregister = "/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister"
        if FileManager.default.isExecutableFile(atPath: lsregister) {
            let proc = Process()
            proc.executableURL = URL(fileURLWithPath: lsregister)
            proc.arguments = ["-f", appURL.path]
            try? proc.run()
            proc.waitUntilExit()
        }
    }

    /// Spawns a detached helper shell that waits for `pid` to exit (up to 30s), then launches
    /// `appURL` via LaunchServices (`/usr/bin/open`) so the Dock never sees two instances.
    static func spawnRelaunchHelper(pid: Int32, appURL: URL) throws {
        let script = """
        trap '' HUP
        i=0
        while kill -0 "$1" 2>/dev/null && [ "$i" -lt 300 ]; do sleep 0.1; i=$((i+1)); done
        exec /usr/bin/open "$2"
        """
        let proc = Process()
        proc.executableURL = URL(fileURLWithPath: "/bin/sh")
        proc.arguments = ["-c", script, "hyperdesk-relaunch", "\(pid)", appURL.path]
        proc.standardInput = FileHandle.nullDevice
        proc.standardOutput = FileHandle.nullDevice
        proc.standardError = FileHandle.nullDevice
        try proc.run()
    }
}
