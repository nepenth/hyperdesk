import CArgon2
import Darwin
import Foundation
import Security

private enum PasswordKDF {
    static let queue = DispatchQueue(label: "io.github.nepenth.hyperdesk.argon2id", qos: .userInitiated)
}

struct DirectNetworkConfig: Equatable, Sendable {
    static let defaultAdminPort: UInt16 = 7442
    static let defaultPort: UInt16 = 7444
    static let minPasswordLength = Int(TR_PASSWORD_MIN_LEN)
    static let maxPasswordLength = Int(TR_PASSWORD_MAX_LEN)

    var enabled: Bool = true
    var port: UInt16 = defaultPort
    var bind: String = "0.0.0.0"
    var token: String = ""
    var passwordHash: String = ""
    var tlsCert: String = ""
    var tlsKey: String = ""
    var publicHost: String = ""

    var hasTLS: Bool { !tlsCert.isEmpty && !tlsKey.isEmpty }
    var hasPassword: Bool { !passwordHash.isEmpty }

    var sessionCookie: String {
        guard !token.isEmpty else { return "" }
        if passwordHash.isEmpty { return token }
        var out = [CChar](repeating: 0, count: 65)
        let ok = token.withCString { tokPtr in
            passwordHash.withCString { hashPtr in
                tr_auth_derive_session_cookie(tokPtr, hashPtr, &out, out.count)
            }
        }
        guard ok else { return "" }
        return String(cString: out)
    }

    var dictionary: [String: Any] {
        var dict: [String: Any] = [
            "enabled": enabled,
            "port": Int(port),
            "bind": bind,
            "token": token,
            "tlsCert": tlsCert,
            "tlsKey": tlsKey,
            "publicHost": publicHost
        ]
        if !passwordHash.isEmpty {
            dict["passwordHash"] = passwordHash
        }
        return dict
    }

    init(
        enabled: Bool = true,
        port: UInt16 = defaultPort,
        bind: String = "0.0.0.0",
        token: String = "",
        passwordHash: String = "",
        tlsCert: String = "",
        tlsKey: String = "",
        publicHost: String = ""
    ) {
        self.enabled = enabled
        self.port = port
        self.bind = bind.isEmpty ? "0.0.0.0" : bind
        self.token = token
        self.passwordHash = Self.isValidPasswordHash(passwordHash) ? passwordHash : ""
        self.tlsCert = tlsCert
        self.tlsKey = tlsKey
        self.publicHost = publicHost
    }

    init?(dictionary dict: [String: Any]) {
        guard let enabled = JSONObject.bool(dict, "enabled"),
              let port = JSONObject.int(dict, "port"), (0...65535).contains(port),
              let token = dict["token"] as? String else { return nil }
        self.enabled = enabled
        self.port = UInt16(port)
        let rawBind = (dict["bind"] as? String) ?? "0.0.0.0"
        self.bind = rawBind.isEmpty ? "0.0.0.0" : rawBind
        self.token = token
        let rawHash = (dict["passwordHash"] as? String) ?? ""
        self.passwordHash = Self.isValidPasswordHash(rawHash) ? rawHash : ""
        self.tlsCert = (dict["tlsCert"] as? String) ?? ""
        self.tlsKey = (dict["tlsKey"] as? String) ?? ""
        self.publicHost = (dict["publicHost"] as? String) ?? ""
    }

    static func isValidPasswordHash(_ encoded: String) -> Bool {
        guard !encoded.isEmpty else { return false }
        return encoded.withCString { tr_argon2id_is_valid_encoded($0) }
    }

    static func hashPassword(_ password: String) -> String? {
        let bytes = Array(password.utf8)
        guard bytes.count >= minPasswordLength, bytes.count <= maxPasswordLength else { return nil }
        var out = [CChar](repeating: 0, count: Int(TR_ARGON2ID_ENCODED_MAX))
        let ok = bytes.withUnsafeBufferPointer { buf -> Bool in
            guard let base = buf.baseAddress else { return false }
            return base.withMemoryRebound(to: CChar.self, capacity: buf.count) { cptr in
                tr_argon2id_hash_password(cptr, buf.count, &out, out.count)
            }
        }
        guard ok else { return nil }
        return String(cString: out)
    }

    static func hashPasswordAsync(_ password: String) async -> String? {
        await withCheckedContinuation { cont in
            PasswordKDF.queue.async {
                cont.resume(returning: hashPassword(password))
            }
        }
    }

    static func verifyPassword(_ password: String, against encodedHash: String) -> Bool {
        let bytes = Array(password.utf8)
        guard !encodedHash.isEmpty, !bytes.isEmpty, bytes.count <= maxPasswordLength else { return false }
        return encodedHash.withCString { hashPtr in
            bytes.withUnsafeBufferPointer { buf -> Bool in
                guard let base = buf.baseAddress else { return false }
                return base.withMemoryRebound(to: CChar.self, capacity: buf.count) { cptr in
                    tr_argon2id_verify(hashPtr, cptr, buf.count)
                }
            }
        }
    }

    static func verifyPasswordAsync(_ password: String, against encodedHash: String) async -> Bool {
        await withCheckedContinuation { cont in
            PasswordKDF.queue.async {
                cont.resume(returning: verifyPassword(password, against: encodedHash))
            }
        }
    }

    static func generateToken() -> String {
        var bytes = [UInt8](repeating: 0, count: 16)
        _ = SecRandomCopyBytes(kSecRandomDefault, bytes.count, &bytes)
        return bytes.map { String(format: "%02x", $0) }.joined()
    }

    static func constantTimeEqual(_ a: String, _ b: String) -> Bool {
        let lhs = Array(a.utf8)
        let rhs = Array(b.utf8)
        guard !lhs.isEmpty, lhs.count == rhs.count else { return false }
        var diff: UInt8 = 0
        for i in 0..<lhs.count {
            diff |= lhs[i] ^ rhs[i]
        }
        return diff == 0
    }
}

struct SavedPeer: Equatable, Sendable {
    var id: String
    var name: String
    var host: String
    var port: UInt16
    var tls: Bool
    var token: String
    var mac: String
    var broadcast: String
    var subnet: String
    var deviceType: String

    init(
        id: String,
        name: String,
        host: String,
        port: UInt16 = DirectNetworkConfig.defaultPort,
        tls: Bool = false,
        token: String = "",
        mac: String = "",
        broadcast: String = "",
        subnet: String = "",
        deviceType: String = "desktop"
    ) {
        self.id = id.isEmpty ? name : id
        self.name = name
        self.host = host
        self.port = port == 0 ? DirectNetworkConfig.defaultPort : port
        self.tls = tls
        self.token = token
        self.mac = mac
        self.broadcast = broadcast
        self.subnet = subnet
        self.deviceType = deviceType.isEmpty ? "desktop" : deviceType
    }

    var dictionary: [String: Any] {
        var dict: [String: Any] = [
            "id": id,
            "name": name,
            "host": host,
            "port": Int(port),
            "tls": tls,
            "deviceType": deviceType
        ]
        if !token.isEmpty { dict["token"] = token }
        if !mac.isEmpty { dict["mac"] = mac }
        if !broadcast.isEmpty { dict["broadcast"] = broadcast }
        if !subnet.isEmpty { dict["subnet"] = subnet }
        return dict
    }

    init?(dictionary dict: [String: Any]) {
        guard let name = dict["name"] as? String, !name.isEmpty,
              let host = dict["host"] as? String, !host.isEmpty else { return nil }
        let rawPort = JSONObject.int(dict, "port") ?? Int(DirectNetworkConfig.defaultPort)
        guard (1...65535).contains(rawPort) else { return nil }
        let id = (dict["id"] as? String).flatMap { $0.isEmpty ? nil : $0 } ?? name
        let tls = JSONObject.bool(dict, "tls") ?? false
        let token = (dict["token"] as? String) ?? ""
        let mac = (dict["mac"] as? String) ?? ""
        let broadcast = (dict["broadcast"] as? String) ?? ""
        let subnet = (dict["subnet"] as? String) ?? ""
        let deviceType = (dict["deviceType"] as? String) ?? "desktop"
        self.init(
            id: id,
            name: name,
            host: host,
            port: UInt16(rawPort),
            tls: tls,
            token: token,
            mac: mac,
            broadcast: broadcast,
            subnet: subnet,
            deviceType: deviceType
        )
    }

    var connectURL: URL? {
        let str = token.isEmpty
            ? DirectNetwork.baseURL(host: host, port: port, tls: tls)
            : DirectNetwork.shareURL(host: host, port: port, token: token, tls: tls)
        return URL(string: str)
    }
}

struct DirectNetworkInterface: Equatable, Sendable {
    let name: String
    let address: String
    let label: String
}

enum DirectNetwork {
    static func interfaces() -> [DirectNetworkInterface] {
        var pointer: UnsafeMutablePointer<ifaddrs>?
        guard getifaddrs(&pointer) == 0, let first = pointer else { return [] }
        defer { freeifaddrs(first) }

        var seen: [String] = []
        var results: [DirectNetworkInterface] = []
        var cursor: UnsafeMutablePointer<ifaddrs>? = first
        while let current = cursor {
            defer { cursor = current.pointee.ifa_next }
            let flags = Int32(current.pointee.ifa_flags)
            guard (flags & IFF_UP) != 0,
                  (flags & IFF_RUNNING) != 0,
                  (flags & IFF_LOOPBACK) == 0,
                  let addr = current.pointee.ifa_addr,
                  addr.pointee.sa_family == UInt8(AF_INET) else { continue }

            var hostBuffer = [CChar](repeating: 0, count: Int(NI_MAXHOST))
            guard getnameinfo(addr, socklen_t(addr.pointee.sa_len),
                              &hostBuffer, socklen_t(hostBuffer.count),
                              nil, 0, NI_NUMERICHOST) == 0 else { continue }
            let ip = String(cString: hostBuffer)
            guard !isExcludedIPv4(ip), !seen.contains(ip) else { continue }
            seen.append(ip)

            let name = String(cString: current.pointee.ifa_name)
            let kind = classify(ip: ip, interfaceName: name)
            results.append(DirectNetworkInterface(name: name, address: ip, label: "\(kind) · \(ip)"))
        }

        return results.insertionSorted { lhs, rhs in
            let lRank = sortRank(lhs)
            let rRank = sortRank(rhs)
            if lRank != rRank { return lRank < rRank }
            if lhs.name != rhs.name { return lhs.name < rhs.name }
            return lhs.address < rhs.address
        }
    }

    static func resolveHostIP(hostHeader: String?, clientIP: String?) -> String? {
        let active = interfaces()
        guard !active.isEmpty else { return nil }
        if let rawHost = hostHeader {
            let host = stripPort(rawHost)
            if let matched = active.first(where: { $0.address == host }) {
                return matched.address
            }
        }
        if let clientIP {
            let clientParts = clientIP.split(separator: ".")
            if clientParts.count == 4 {
                let prefix24 = clientParts.prefix(3).joined(separator: ".") + "."
                if let matched = active.first(where: { $0.address.hasPrefix(prefix24) }) {
                    return matched.address
                }
                let prefix16 = clientParts.prefix(2).joined(separator: ".") + "."
                if let matched = active.first(where: { $0.address.hasPrefix(prefix16) }) {
                    return matched.address
                }
            }
        }
        return active.first?.address
    }

    static func resolvedHostIPs(hostHeader: String?, clientIP: String?) -> [String] {
        var out: [String] = []
        if let primary = resolveHostIP(hostHeader: hostHeader, clientIP: clientIP) {
            out.append(primary)
        }
        for iface in interfaces() where !out.contains(iface.address) {
            out.append(iface.address)
            if out.count >= 8 { break }
        }
        return out
    }

    static func baseURL(host: String, port: UInt16, tls: Bool = false) -> String {
        let scheme = tls ? "https" : "http"
        let isDefault = (tls && port == 443) || (!tls && port == 80)
        return isDefault ? "\(scheme)://\(host)" : "\(scheme)://\(host):\(port)"
    }

    static func shareURL(host: String, port: UInt16, token: String, tls: Bool = false) -> String {
        "\(baseURL(host: host, port: port, tls: tls))/?token=\(token)"
    }

    static func shareURL(ip: String, port: UInt16, token: String) -> String {
        shareURL(host: ip, port: port, token: token, tls: false)
    }

    static func baseURL(ip: String, port: UInt16) -> String {
        baseURL(host: ip, port: port, tls: false)
    }

    static func isExcludedIPv4(_ ip: String) -> Bool {
        ip.hasPrefix("127.") ||
        ip.hasPrefix("169.254.") ||
        ip.hasPrefix("198.18.") ||
        ip.hasPrefix("198.19.")
    }

    static func stripPort(_ authority: String) -> String {
        if authority.hasPrefix("[") {
            if let end = authority.firstIndex(of: "]") {
                return String(authority[authority.index(after: authority.startIndex)..<end])
            }
            return authority
        }
        if let colon = authority.lastIndex(of: ":") {
            return String(authority[..<colon])
        }
        return authority
    }

    private static func classify(ip: String, interfaceName: String) -> String {
        let parts = ip.split(separator: ".").compactMap { Int($0) }
        if parts.count == 4 {
            if interfaceName.hasPrefix("utun") || interfaceName.hasPrefix("wg") || interfaceName.hasPrefix("tun") {
                return "VPN"
            }
            if parts[0] == 192 && parts[1] == 168 {
                return "LAN"
            }
            if parts[0] == 10 || (parts[0] == 172 && (16...31).contains(parts[1])) {
                return interfaceName.hasPrefix("en") ? "LAN" : "Private"
            }
        }
        return interfaceName
    }

    private static func sortRank(_ item: DirectNetworkInterface) -> Int {
        if item.label.hasPrefix("LAN") && item.name.hasPrefix("en") { return 0 }
        if item.label.hasPrefix("LAN") { return 1 }
        if item.label.hasPrefix("VPN") { return 2 }
        if item.label.hasPrefix("Private") { return 3 }
        return 4
    }
}

enum JSONObject {
    static func decode(_ data: Data) throws -> [String: Any] {
        guard let obj = try? JSONSerialization.jsonObject(with: data),
              let dict = obj as? [String: Any] else {
            throw PlatformError("Invalid JSON object.", status: 400)
        }
        return dict
    }

    static func bool(_ dict: [String: Any], _ key: String) -> Bool? {
        guard let num = dict[key] as? NSNumber, CFGetTypeID(num) == CFBooleanGetTypeID() else { return nil }
        return num.boolValue
    }

    static func int(_ dict: [String: Any], _ key: String) -> Int? {
        guard let num = dict[key] as? NSNumber, CFGetTypeID(num) != CFBooleanGetTypeID() else { return nil }
        return Int(exactly: num)
    }

    static func double(_ dict: [String: Any], _ key: String) -> Double? {
        guard let num = dict[key] as? NSNumber, CFGetTypeID(num) != CFBooleanGetTypeID() else { return nil }
        return num.doubleValue
    }

    static func optBool(_ dict: [String: Any], _ key: String) throws -> Bool? {
        guard let raw = dict[key], !(raw is NSNull) else { return nil }
        guard let v = bool(dict, key) else { throw PlatformError("Invalid \(key).", status: 400) }
        return v
    }

    static func optInt(_ dict: [String: Any], _ key: String) throws -> Int? {
        guard let raw = dict[key], !(raw is NSNull) else { return nil }
        guard let v = int(dict, key) else { throw PlatformError("Invalid \(key).", status: 400) }
        return v
    }

    static func optString(_ dict: [String: Any], _ key: String) throws -> String? {
        guard let raw = dict[key], !(raw is NSNull) else { return nil }
        guard let v = raw as? String else { throw PlatformError("Invalid \(key).", status: 400) }
        return v
    }
}

enum SettingsStore {
    private static let lock = NSLock()

    static var defaultURL: URL {
        if let override = ProcessInfo.processInfo.environment["HYPERDESK_SETTINGS_PATH"], !override.isEmpty {
            return URL(fileURLWithPath: override)
        }
        let support = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
        return support.appending(path: "HyperDesk/settings.json")
    }

    static func loadDirectNetwork(from url: URL = defaultURL) -> DirectNetworkConfig {
        let root = readDictionary(from: url)
        let sub = (root["network"] as? [String: Any]) ?? (root["directNetwork"] as? [String: Any])
        guard let sub, var decoded = DirectNetworkConfig(dictionary: sub) else {
            return DirectNetworkConfig()
        }
        if decoded.port == 0 { decoded.port = DirectNetworkConfig.defaultPort }
        return decoded
    }

    static func saveDirectNetwork(_ config: DirectNetworkConfig, to url: URL = defaultURL) throws {
        try update(at: url) { root in
            root["network"] = config.dictionary
            root.removeValue(forKey: "directNetwork")
        }
    }

    static func loadPeers(from url: URL = defaultURL) -> [SavedPeer] {
        guard let arr = readDictionary(from: url)["peers"] as? [[String: Any]] else { return [] }
        return arr.compactMap(SavedPeer.init(dictionary:))
    }

    static func upsertPeer(_ peer: SavedPeer, to url: URL = defaultURL) throws {
        try update(at: url) { root in
            var peers = ((root["peers"] as? [[String: Any]]) ?? []).compactMap(SavedPeer.init(dictionary:))
            if let idx = peers.firstIndex(where: {
                $0.id.caseInsensitiveCompare(peer.id) == .orderedSame ||
                $0.name.caseInsensitiveCompare(peer.name) == .orderedSame
            }) {
                peers[idx] = peer
            } else {
                peers.append(peer)
            }
            root["peers"] = peers.map(\.dictionary)
        }
    }

    @discardableResult
    static func removePeer(_ idOrName: String, from url: URL = defaultURL) throws -> Bool {
        var removed = false
        try update(at: url) { root in
            var peers = ((root["peers"] as? [[String: Any]]) ?? []).compactMap(SavedPeer.init(dictionary:))
            let before = peers.count
            peers.removeAll {
                $0.id.caseInsensitiveCompare(idOrName) == .orderedSame ||
                $0.name.caseInsensitiveCompare(idOrName) == .orderedSame
            }
            removed = peers.count != before
            if removed {
                root["peers"] = peers.map(\.dictionary)
            }
        }
        return removed
    }

    static func update(at url: URL = defaultURL, _ mutate: (inout [String: Any]) -> Void) throws {
        lock.lock()
        defer { lock.unlock() }
        var root = readDictionaryUnlocked(from: url)
        mutate(&root)
        try writeDictionaryUnlocked(root, to: url)
    }

    static func readDictionary(from url: URL = defaultURL) -> [String: Any] {
        lock.lock()
        defer { lock.unlock() }
        return readDictionaryUnlocked(from: url)
    }

    static func writeDictionary(_ dict: [String: Any], to url: URL = defaultURL) throws {
        lock.lock()
        defer { lock.unlock() }
        try writeDictionaryUnlocked(dict, to: url)
    }

    private static func readDictionaryUnlocked(from url: URL) -> [String: Any] {
        guard let data = try? Data(contentsOf: url),
              let dict = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            return [:]
        }
        return dict
    }

    private static func writeDictionaryUnlocked(_ dict: [String: Any], to url: URL) throws {
        try FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
        let data = try JSONSerialization.data(withJSONObject: dict, options: [.prettyPrinted, .sortedKeys])
        try data.write(to: url, options: .atomic)
        try? FileManager.default.setAttributes([.posixPermissions: 0o600], ofItemAtPath: url.path)
    }
}
