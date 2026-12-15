import CryptoKit
import Darwin
import Foundation
import XCTest
@testable import HyperDesk

final class UpdaterTests: XCTestCase {
    func testSemverComparison() {
        XCTAssertEqual(AppUpdater.compareSemver("0.2.0", "0.2.0"), 0)
        XCTAssertEqual(AppUpdater.compareSemver("0.3.0", "0.2.0"), 1)
        XCTAssertEqual(AppUpdater.compareSemver("0.2.0", "0.3.0"), -1)
        XCTAssertEqual(AppUpdater.compareSemver("1.0.0", "0.9.9"), 1)
        XCTAssertEqual(AppUpdater.compareSemver("v0.2.1", "0.2.0"), 1)
    }

    func testEd25519CanonicalPayloadVerification() throws {
        let priv = Curve25519.Signing.PrivateKey()
        let pubB64 = priv.publicKey.rawRepresentation.base64EncodedString()
        let sha = String(repeating: "a", count: 64)
        let payload = AppUpdater.canonicalPayload(version: "0.3.0", platform: AppUpdater.platformKey, sha256Hex: sha, size: 123456)
        let sig = try priv.signature(for: payload).base64EncodedString()

        XCTAssertTrue(AppUpdater.verifyEd25519(payload: payload, signatureBase64: sig, publicKeyBase64: pubB64))

        // Tampered version must fail
        let badVer = AppUpdater.canonicalPayload(version: "0.3.1", platform: AppUpdater.platformKey, sha256Hex: sha, size: 123456)
        XCTAssertFalse(AppUpdater.verifyEd25519(payload: badVer, signatureBase64: sig, publicKeyBase64: pubB64))

        // Tampered size must fail
        let badSize = AppUpdater.canonicalPayload(version: "0.3.0", platform: AppUpdater.platformKey, sha256Hex: sha, size: 123457)
        XCTAssertFalse(AppUpdater.verifyEd25519(payload: badSize, signatureBase64: sig, publicKeyBase64: pubB64))

        // Wrong public key must fail
        let otherPub = Curve25519.Signing.PrivateKey().publicKey.rawRepresentation.base64EncodedString()
        XCTAssertFalse(AppUpdater.verifyEd25519(payload: payload, signatureBase64: sig, publicKeyBase64: otherPub))
    }

    func testEmbeddedPublicKeyIsValidCurve25519Key() {
        let raw = Data(base64Encoded: AppUpdater.embeddedPublicKeyBase64)
        XCTAssertEqual(raw?.count, 32)
        XCTAssertNotNil(raw.flatMap { try? Curve25519.Signing.PublicKey(rawRepresentation: $0) })
    }

    func testManifestParsingAndHostAllowlist() throws {
        let validJSON = """
        {
          "schema": 1,
          "version": "0.3.0",
          "notes": "Release notes",
          "pub_date": "2026-12-15T20:00:00Z",
          "platforms": {
            "darwin-aarch64": {
              "url": "https://github.com/nepenth/hyperdesk/releases/download/v0.3.0/HyperDesk-0.3.0-arm64.tar.xz",
              "sha256": "\(String(repeating: "f", count: 64))",
              "size": 987654,
              "signature": "AAAA"
            }
          }
        }
        """
        let manifest = try AppUpdater.parseManifest(Data(validJSON.utf8))
        XCTAssertEqual(manifest.version, "0.3.0")
        XCTAssertEqual(manifest.asset.size, 987654)

        // Disallowed host rejected
        let evilJSON = validJSON.replacingOccurrences(of: "https://github.com/", with: "https://evil.example/")
        XCTAssertThrowsError(try AppUpdater.parseManifest(Data(evilJSON.utf8)))

        // Non-HTTPS rejected
        let httpJSON = validJSON.replacingOccurrences(of: "https://github.com/", with: "http://github.com/")
        XCTAssertThrowsError(try AppUpdater.parseManifest(Data(httpJSON.utf8)))
    }

    func testSymlinkEscapeValidation() throws {
        let fm = FileManager.default
        let tmp = fm.temporaryDirectory.appendingPathComponent("hd-symlink-test-\(UUID().uuidString)")
        try fm.createDirectory(at: tmp.appendingPathComponent("Contents/Resources"), withIntermediateDirectories: true)
        defer { try? fm.removeItem(at: tmp) }

        // Internal relative symlink is allowed
        try fm.createSymbolicLink(
            atPath: tmp.appendingPathComponent("Contents/Resources/alias").path,
            withDestinationPath: "../Info.plist"
        )
        XCTAssertNoThrow(try AppUpdater.validateSymlinksWithinBundle(root: tmp))

        // Escaping relative symlink is rejected
        try fm.createSymbolicLink(
            atPath: tmp.appendingPathComponent("Contents/Resources/escape").path,
            withDestinationPath: "../../../outside"
        )
        XCTAssertThrowsError(try AppUpdater.validateSymlinksWithinBundle(root: tmp))
    }

    func testInstallPreservingIdentityKeepsBundleInode() throws {
        let fm = FileManager.default
        let tmp = fm.temporaryDirectory.appendingPathComponent("hd-swap-test-\(UUID().uuidString)")
        let installed = tmp.appendingPathComponent("HyperDesk.app")
        let staged = tmp.appendingPathComponent("stage/HyperDesk.app")
        try fm.createDirectory(at: installed.appendingPathComponent("Contents/MacOS"), withIntermediateDirectories: true)
        try fm.createDirectory(at: staged.appendingPathComponent("Contents/MacOS"), withIntermediateDirectories: true)
        defer { try? fm.removeItem(at: tmp) }

        try Data("old".utf8).write(to: installed.appendingPathComponent("Contents/MacOS/HyperDesk"))
        try Data("new".utf8).write(to: staged.appendingPathComponent("Contents/MacOS/HyperDesk"))

        var beforeStat = stat()
        XCTAssertEqual(lstat(installed.path, &beforeStat), 0)

        try AppUpdater.installPreservingIdentity(appURL: installed, stagedAppURL: staged)

        var afterStat = stat()
        XCTAssertEqual(lstat(installed.path, &afterStat), 0)
        // Bundle directory inode is preserved (Dock bookmark stays valid)
        XCTAssertEqual(beforeStat.st_ino, afterStat.st_ino)
        let content = try String(contentsOf: installed.appendingPathComponent("Contents/MacOS/HyperDesk"), encoding: .utf8)
        XCTAssertEqual(content, "new")
    }
}
