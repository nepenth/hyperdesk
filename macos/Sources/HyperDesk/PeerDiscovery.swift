import Foundation
import Network
import os

struct DesktopPeer: Sendable, Equatable {
    let id: String
    let name: String
    let available: Bool
    let latencyMs: Int?
    let tls: Bool
    let isMDNS: Bool
    let isSaved: Bool
    let viewing: Bool
    let deviceType: String?
    let url: URL?
    let hostIP: String?
    let lan: [LANInterface]
    let lastSeen: Date?

    var primaryLAN: LANInterface? { lan.first }
    var canWake: Bool { !lan.isEmpty }

    init(
        id: String,
        name: String,
        available: Bool,
        latencyMs: Int? = nil,
        tls: Bool = false,
        isMDNS: Bool = false,
        isSaved: Bool = false,
        viewing: Bool = false,
        deviceType: String? = nil,
        url: URL? = nil,
        hostIP: String? = nil,
        lan: [LANInterface] = [],
        lastSeen: Date? = nil
    ) {
        self.id = id
        self.name = name
        self.available = available
        self.latencyMs = latencyMs
        self.tls = tls
        self.isMDNS = isMDNS
        self.isSaved = isSaved
        self.viewing = viewing
        self.deviceType = deviceType
        self.url = url
        self.hostIP = hostIP
        self.lan = lan
        self.lastSeen = lastSeen
    }
}

struct ReverseControlActive: Error {}

enum PeerDiscovery {
    static let serviceType = "_hyperdesk._tcp"

    private struct BonjourCandidate: Sendable {
        let name: String
        let endpoint: NWEndpoint
        let id: String
        let publicHost: String
        let deviceType: String
        let tls: Bool
    }

    private static func sortedPeers(_ peers: [DesktopPeer]) -> [DesktopPeer] {
        peers.insertionSorted {
            if $0.available != $1.available { return $0.available }
            if $0.available, let a = $0.latencyMs, let b = $1.latencyMs, a != b {
                return a < b
            }
            return $0.name.localizedStandardCompare($1.name) == .orderedAscending
        }
    }

    static func parseRFC3339(_ raw: String?) -> Date? {
        guard let raw, !raw.isEmpty else { return nil }
        let b = Array(raw.utf8)
        guard b.count >= 20, b[4] == 45, b[7] == 45, (b[10] == 84 || b[10] == 116 || b[10] == 32),
              b[13] == 58, b[16] == 58 else { return nil }
        func num(_ i: Int, _ len: Int) -> Int? {
            guard i + len <= b.count else { return nil }
            var v = 0
            for k in i..<(i + len) {
                let d = Int(b[k]) - 48
                guard d >= 0 && d <= 9 else { return nil }
                v = v * 10 + d
            }
            return v
        }
        guard let year = num(0, 4), year >= 2000,
              let mon = num(5, 2), (1...12).contains(mon),
              let day = num(8, 2), (1...31).contains(day),
              let hour = num(11, 2), (0...23).contains(hour),
              let min = num(14, 2), (0...59).contains(min),
              let sec = num(17, 2), (0...60).contains(sec) else { return nil }
        var idx = 19
        if idx < b.count && b[idx] == 46 {
            idx += 1
            while idx < b.count && b[idx] >= 48 && b[idx] <= 57 { idx += 1 }
        }
        var tzOffset = 0
        guard idx < b.count else { return nil }
        if b[idx] == 90 || b[idx] == 122 {
            idx += 1
        } else if b[idx] == 43 || b[idx] == 45 {
            let sign = b[idx] == 43 ? 1 : -1
            guard idx + 6 <= b.count, b[idx + 3] == 58,
                  let tzh = num(idx + 1, 2), let tzm = num(idx + 4, 2) else { return nil }
            tzOffset = sign * (tzh * 3600 + tzm * 60)
            idx += 6
        } else {
            return nil
        }
        guard idx == b.count else { return nil }
        var t = tm()
        t.tm_year = Int32(year - 1900)
        t.tm_mon = Int32(mon - 1)
        t.tm_mday = Int32(day)
        t.tm_hour = Int32(hour)
        t.tm_min = Int32(min)
        t.tm_sec = Int32(sec)
        let epoch = timegm(&t)
        guard epoch > 0 else { return nil }
        return Date(timeIntervalSince1970: TimeInterval(epoch - tzOffset))
    }

    private static func browseBonjour(selfID: String, timeoutMs: UInt64 = 700) async -> [BonjourCandidate] {
        let queue = DispatchQueue(label: "io.github.nepenth.hyperdesk.bonjour", qos: .userInitiated)
        let browser = NWBrowser(for: .bonjourWithTXTRecord(type: serviceType, domain: nil), using: .tcp)
        let collected = OSAllocatedUnfairLock(initialState: [String: BonjourCandidate]())
        let selfLower = selfID.lowercased()

        browser.browseResultsChangedHandler = { results, _ in
            var map: [String: BonjourCandidate] = [:]
            for result in results {
                guard case .service(let name, _, _, _) = result.endpoint else { continue }
                var id = name
                var publicHost = ""
                var deviceType = "desktop"
                var tls = false
                if case .bonjour(let txt) = result.metadata {
                    if let v = txt["id"], !v.isEmpty { id = v }
                    if let v = txt["host"], !v.isEmpty { publicHost = v }
                    if let v = txt["device"], !v.isEmpty { deviceType = v }
                    if let v = txt["tls"], v == "1" || v.lowercased() == "true" { tls = true }
                }
                if id.lowercased() == selfLower || name.lowercased() == selfLower {
                    continue
                }
                map[id.lowercased()] = BonjourCandidate(
                    name: name,
                    endpoint: result.endpoint,
                    id: id,
                    publicHost: publicHost,
                    deviceType: deviceType,
                    tls: tls
                )
            }
            let snapshot = map
            collected.withLock { $0 = snapshot }
        }

        browser.start(queue: queue)
        try? await Task.sleep(nanoseconds: timeoutMs * 1_000_000)
        browser.cancel()

        return collected.withLock { Array($0.values) }
    }

    private struct ProbeOutcome: Sendable {
        let reachable: Bool
        let rttMs: Int?
        let resolvedHost: String?
        let resolvedPort: UInt16?
    }

    private static func tcpProbe(endpoint: NWEndpoint, timeoutMs: UInt64 = 1200) async -> ProbeOutcome {
        let queue = DispatchQueue(label: "io.github.nepenth.hyperdesk.probe", qos: .userInitiated)
        let conn = NWConnection(to: endpoint, using: .tcp)
        let started = CFAbsoluteTimeGetCurrent()
        let finished = OSAllocatedUnfairLock(initialState: false)

        return await withCheckedContinuation { continuation in
            let finish: @Sendable (ProbeOutcome) -> Void = { outcome in
                let shouldResume = finished.withLock { done -> Bool in
                    if done { return false }
                    done = true
                    return true
                }
                guard shouldResume else { return }
                conn.cancel()
                continuation.resume(returning: outcome)
            }

            conn.stateUpdateHandler = { state in
                switch state {
                case .ready:
                    let ms = max(1, Int(((CFAbsoluteTimeGetCurrent() - started) * 1000).rounded()))
                    var hostOut: String?
                    var portOut: UInt16?
                    if case .hostPort(let h, let p) = conn.currentPath?.remoteEndpoint {
                        hostOut = cleanHostString("\(h)")
                        portOut = p.rawValue
                    }
                    finish(ProbeOutcome(reachable: true, rttMs: ms, resolvedHost: hostOut, resolvedPort: portOut))
                case .failed, .cancelled:
                    finish(ProbeOutcome(reachable: false, rttMs: nil, resolvedHost: nil, resolvedPort: nil))
                default:
                    break
                }
            }

            conn.start(queue: queue)
            queue.asyncAfter(deadline: .now() + .milliseconds(Int(timeoutMs))) {
                finish(ProbeOutcome(reachable: false, rttMs: nil, resolvedHost: nil, resolvedPort: nil))
            }
        }
    }

    private static func cleanHostString(_ raw: String) -> String {
        if let pct = raw.firstIndex(of: "%") {
            return String(raw[..<pct])
        }
        return raw
    }

    static func discover(
        selfName: String = Host.current().localizedName ?? "Mac",
        settingsURL: URL = SettingsStore.defaultURL,
        onPartial: (@Sendable ([DesktopPeer]) -> Void)? = nil
    ) async -> [DesktopPeer] {
        let selfIPs = Set(DirectNetwork.interfaces().map(\.address))
        let mdnsCandidates = await browseBonjour(selfID: selfName)
        let savedPeers = SettingsStore.loadPeers(from: settingsURL)
        let cachedWOL = WakeOnLAN.loadCachedPeers(from: settingsURL)

        var usedSavedIndices = Set<Int>()
        var results: [DesktopPeer] = []

        // Phase 1: Probe Bonjour LAN candidates first, and only attach a saved
        // peer's token when the actually connected IP + port matches the saved
        // peer's configured host + port (never matching on spoofable Bonjour
        // instance name or TXT id/host).
        await withTaskGroup(of: (DesktopPeer, Int?)?.self) { group in
            for cand in mdnsCandidates {
                let cached = cachedWOL[cand.id]
                group.addTask {
                    let probe = await tcpProbe(endpoint: cand.endpoint)
                    guard probe.reachable else { return nil }
                    if let resolved = probe.resolvedHost, selfIPs.contains(resolved) {
                        return nil
                    }
                    let port = probe.resolvedPort ?? DirectNetworkConfig.defaultPort
                    let matchedIdx = probe.resolvedHost.flatMap { resolvedIP in
                        savedPeers.firstIndex { sp in
                            sp.host == resolvedIP && sp.port == port
                        }
                    }
                    let matchedSaved = matchedIdx.map { savedPeers[$0] }

                    let peerURL: URL?
                    let effectiveTLS: Bool
                    if let sp = matchedSaved {
                        // Use saved peer's pinned host/port/TLS/token so an
                        // mDNS spoofer cannot redirect or downgrade TLS.
                        peerURL = sp.connectURL
                        effectiveTLS = sp.tls
                    } else {
                        let host = !cand.publicHost.isEmpty
                            ? cand.publicHost
                            : (probe.resolvedHost ?? "")
                        guard !host.isEmpty else { return nil }
                        peerURL = URL(string: DirectNetwork.baseURL(host: host, port: port, tls: cand.tls))
                        effectiveTLS = cand.tls
                    }

                    var lan = cached?.lan ?? []
                    if let sp = matchedSaved, !sp.mac.isEmpty, let norm = WakeOnLAN.normalizeMAC(sp.mac) {
                        lan = [LANInterface(mac: norm, ip: probe.resolvedHost ?? "", broadcast: sp.broadcast, subnet: sp.subnet)]
                    }
                    let peer = DesktopPeer(
                        id: cand.id,
                        name: matchedSaved?.name ?? cand.name,
                        available: true,
                        latencyMs: probe.rttMs,
                        tls: effectiveTLS,
                        isMDNS: true,
                        isSaved: matchedSaved != nil,
                        viewing: false,
                        deviceType: cand.deviceType,
                        url: peerURL,
                        hostIP: probe.resolvedHost,
                        lan: lan,
                        lastSeen: Date()
                    )
                    return (peer, matchedIdx)
                }
            }

            for await item in group {
                guard let (peer, matchedIdx) = item else { continue }
                if let matchedIdx { usedSavedIndices.insert(matchedIdx) }
                if !results.contains(where: { $0.id == peer.id }) {
                    results.append(peer)
                    if peer.available, let onPartial {
                        onPartial(sortedPeers(results))
                    }
                }
            }
        }

        // Phase 2: Probe remaining saved peers (hostname-pinned TLS peers,
        // routed VPN peers, and sleeping LAN peers for Wake-on-LAN).
        await withTaskGroup(of: DesktopPeer?.self) { group in
            for (idx, sp) in savedPeers.enumerated() where !usedSavedIndices.contains(idx) {
                let cached = cachedWOL[sp.id]
                group.addTask {
                    guard let port = NWEndpoint.Port(rawValue: sp.port) else { return nil }
                    let probe = await tcpProbe(endpoint: .hostPort(host: NWEndpoint.Host(sp.host), port: port))
                    var lan = cached?.lan ?? []
                    if !sp.mac.isEmpty, let norm = WakeOnLAN.normalizeMAC(sp.mac) {
                        lan = [LANInterface(mac: norm, ip: probe.resolvedHost ?? sp.host, broadcast: sp.broadcast, subnet: sp.subnet)]
                    }
                    return DesktopPeer(
                        id: sp.id,
                        name: sp.name,
                        available: probe.reachable,
                        latencyMs: probe.rttMs,
                        tls: sp.tls,
                        isMDNS: false,
                        isSaved: true,
                        viewing: false,
                        deviceType: sp.deviceType,
                        url: sp.connectURL,
                        hostIP: probe.resolvedHost ?? sp.host,
                        lan: lan,
                        lastSeen: probe.reachable ? Date() : nil
                    )
                }
            }

            for await peer in group {
                if let peer, !results.contains(where: { $0.id == peer.id }) {
                    results.append(peer)
                    if peer.available, let onPartial {
                        onPartial(sortedPeers(results))
                    }
                }
            }
        }

        let finalPeers = sortedPeers(results)
        WakeOnLAN.cacheOnlinePeers(finalPeers, to: settingsURL)
        return finalPeers
    }
}
