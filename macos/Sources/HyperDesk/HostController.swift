import AppKit
import IOKit
import ServiceManagement

@MainActor
final class HostController {
    static let localDeviceType: String = {
        let battery = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AppleSmartBattery"))
        if battery != IO_OBJECT_NULL {
            IOObjectRelease(battery)
            return "laptop"
        }
        return "desktop"
    }()

    nonisolated static var appVersion: String {
        (Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String) ?? "0.2.0"
    }

    let displays = PlatformDisplays()
    let transfer = PlatformTransfer()
    let dropProbe = DropTargetProbe()
    var nativeFileDrag = NativeFileDrag()
    lazy var pasteAtAction: @MainActor (_ normX: Double, _ normY: Double, _ displayID: CGDirectDisplayID) async -> Bool = { [weak self] normX, normY, displayID in
        guard let self else { return false }
        return await self.dropProbe.pasteAt(normX: normX, normY: normY, displayID: displayID)
    }
    var deviceName: String { Host.current().localizedName ?? "Mac" }
    var displayError: String?
    var directConfig: DirectNetworkConfig = SettingsStore.loadDirectNetwork()
    let updater = AppUpdater()
    var updateSnapshot: AppUpdaterSnapshot = AppUpdaterSnapshot(
        current: HostController.appVersion,
        available: nil,
        notes: nil,
        state: .idle,
        progress: 0,
        error: nil
    )
    var onUpdateSnapshotChanged: ((AppUpdaterSnapshot) -> Void)?
    private(set) var directListening = false
    var directError: String?
    var onDirectConfigChanged: ((DirectNetworkConfig) async throws -> Void)?
    private var directUpdating = false
    private var directWaiters: [CheckedContinuation<Void, Never>] = []
    private var restoreTask: Task<Void, Never>?
    lazy var media: MediaEngine = {
        let engine = MediaEngine()
        engine.onAllSessionsClosed = { [weak self] in
            self?.scheduleDisplayRestore()
        }
        engine.onSessionCountChanged = { [weak self] count in
            self?.transfer.setWatching(count > 0)
        }
        transfer.onClipboardEvent = { [weak engine] json in
            engine?.broadcast(json)
        }
        return engine
    }()

    var primaryURLString: String? {
        guard directConfig.enabled else { return nil }
        let host: String
        if !directConfig.publicHost.isEmpty {
            host = directConfig.publicHost
        } else if let ip = DirectNetwork.interfaces().first?.address {
            host = ip
        } else {
            return nil
        }
        return DirectNetwork.baseURL(host: host, port: directConfig.port, tls: directConfig.hasTLS)
    }

    private func scheduleDisplayRestore() {
        restoreTask?.cancel()
        restoreTask = Task { [weak self] in
            try? await Task.sleep(for: .seconds(3))
            guard !Task.isCancelled, let self, self.media.sessionCount == 0 else { return }
            await self.displays.restorePhysicalModes()
        }
    }

    func updateDirect(
        enabled: Bool? = nil,
        port: UInt16? = nil,
        bind: String? = nil,
        rotateToken: Bool = false,
        password: String? = nil,
        clearPassword: Bool = false,
        tlsCert: String? = nil,
        tlsKey: String? = nil,
        publicHost: String? = nil
    ) async throws -> DirectNetworkConfig {
        if directUpdating {
            await withCheckedContinuation { directWaiters.append($0) }
        }
        directUpdating = true
        defer {
            if directWaiters.isEmpty { directUpdating = false }
            else { directWaiters.removeFirst().resume() }
        }
        var next = directConfig
        if let enabled { next.enabled = enabled }
        if let port {
            guard port >= 1024, port != DirectNetworkConfig.defaultAdminPort else {
                throw PlatformError("Port must be between 1024 and 65535 (excluding admin port).", status: 400)
            }
            next.port = port
        }
        if let bind {
            next.bind = bind.isEmpty ? "0.0.0.0" : bind
        }
        if let tlsCert { next.tlsCert = tlsCert }
        if let tlsKey { next.tlsKey = tlsKey }
        if let publicHost { next.publicHost = publicHost }
        if next.tlsCert.isEmpty != next.tlsKey.isEmpty {
            throw PlatformError("Both tlsCert and tlsKey must be configured together (or both cleared).", status: 400)
        }
        if clearPassword || (password != nil && password!.isEmpty) {
            next.passwordHash = ""
        } else if let password {
            let byteCount = password.utf8.count
            guard byteCount >= DirectNetworkConfig.minPasswordLength,
                  byteCount <= DirectNetworkConfig.maxPasswordLength else {
                throw PlatformError("Password must be between \(DirectNetworkConfig.minPasswordLength) and \(DirectNetworkConfig.maxPasswordLength) characters.", status: 400)
            }
            guard let hashed = await DirectNetworkConfig.hashPasswordAsync(password) else {
                throw PlatformError("Failed to hash password.", status: 500)
            }
            next.passwordHash = hashed
        }
        if rotateToken || (next.enabled && next.token.isEmpty) {
            next.token = DirectNetworkConfig.generateToken()
        }
        do {
            try await onDirectConfigChanged?(next)
            do {
                try SettingsStore.saveDirectNetwork(next)
            } catch {
                try? await onDirectConfigChanged?(directConfig)
                throw error
            }
            if !next.enabled || next.token != directConfig.token || next.passwordHash != directConfig.passwordHash ||
               next.port != directConfig.port || next.tlsCert != directConfig.tlsCert || next.tlsKey != directConfig.tlsKey {
                media.endDirectViewers()
            }
            directListening = next.enabled
            directConfig = next
            directError = nil
            return next
        } catch {
            directError = error.localizedDescription
            throw error
        }
    }

    func directStatusPayload(includeToken: Bool) -> [String: Any] {
        let ifaces = DirectNetwork.interfaces()
        let tls = directConfig.hasTLS
        let addresses = ifaces.map { iface -> [String: Any] in
            var row: [String: Any] = [
                "interface": iface.name,
                "address": iface.address,
                "label": iface.label,
                "url": DirectNetwork.baseURL(host: iface.address, port: directConfig.port, tls: tls)
            ]
            if includeToken && !directConfig.token.isEmpty {
                row["shareUrl"] = DirectNetwork.shareURL(host: iface.address, port: directConfig.port, token: directConfig.token, tls: tls)
            }
            return row
        }
        var urls: [String] = []
        if !directConfig.publicHost.isEmpty {
            urls.append(includeToken && !directConfig.token.isEmpty
                ? DirectNetwork.shareURL(host: directConfig.publicHost, port: directConfig.port, token: directConfig.token, tls: tls)
                : DirectNetwork.baseURL(host: directConfig.publicHost, port: directConfig.port, tls: tls))
        }
        for iface in ifaces {
            urls.append(includeToken && !directConfig.token.isEmpty
                ? DirectNetwork.shareURL(host: iface.address, port: directConfig.port, token: directConfig.token, tls: tls)
                : DirectNetwork.baseURL(host: iface.address, port: directConfig.port, tls: tls))
        }
        var payload: [String: Any] = [
            "enabled": directConfig.enabled,
            "listening": directListening,
            "port": Int(directConfig.port),
            "bind": directConfig.bind,
            "tls": tls,
            "hasPassword": directConfig.hasPassword,
            "publicHost": directConfig.publicHost,
            "addresses": addresses,
            "urls": urls
        ]
        if let directError { payload["error"] = directError }
        if includeToken {
            payload["tlsCert"] = directConfig.tlsCert
            payload["tlsKey"] = directConfig.tlsKey
            if !directConfig.token.isEmpty {
                payload["token"] = directConfig.token
            }
        }
        return payload
    }

    private static let supportedFrameRates = [30, 60, 90, 120]

    func handle(_ req: HostRequest) async -> HostResponse {
        do {
            let response: Any
            switch (req.method, req.path) {
            case ("GET", "/api/device"):
                response = [
                    "service": "hyperdesk",
                    "name": deviceName,
                    "deviceType": Self.localDeviceType,
                    "viewing": media.hasViewer(address: req.clientIP),
                    "lan": WakeOnLAN.activeLANInterfaces().map(\.dictionary)
                ] as [String: Any]
            case ("GET", "/api/control-state"):
                response = ["viewing": media.hasViewer(address: req.clientIP)]
            case ("POST", "/api/control-state"):
                media.endViewers(address: req.clientIP)
                response = ["viewing": false]
            case ("GET", "/api/status"):
                let permissions = PlatformPermissions.status()
                let localLANs = WakeOnLAN.activeLANInterfaces()
                let netPayload = directStatusPayload(includeToken: req.local)
                var status: [String: Any] = [
                    "name": deviceName,
                    "platform": "macos",
                    "url": primaryURLString as Any,
                    "version": Self.appVersion,
                    "sameDevice": req.local,
                    "networkError": directError as Any,
                    "displayError": displayError as Any,
                    "screenRecording": permissions["screen"] ?? false,
                    "accessibility": permissions["control"] ?? false,
                    "launchAtLogin": SMAppService.mainApp.status == .enabled,
                    "connections": media.sessionCount,
                    "sessions": await media.sessionSummaries(),
                    "displays": displays.list(),
                    "codecs": media.supportedCodecs,
                    "localSettings": req.local,
                    "update": await updater.snapshot.dictionary,
                    "network": netPayload,
                    "direct": netPayload,
                    "lan": localLANs.map(\.dictionary)
                ]
                let wakeable = wakeablePeersPayload(localLANs: localLANs)
                if !wakeable.isEmpty { status["wakeablePeers"] = wakeable }
                if let error = media.lastSessionError { status["lastSessionError"] = error }
                response = status
            case ("POST", "/api/update/check"):
                let snap = await updater.checkForUpdates(userInitiated: true)
                updateSnapshot = snap
                onUpdateSnapshotChanged?(snap)
                response = ["update": snap.dictionary]
            case ("POST", "/api/update/install"):
                let snap = await updater.startInstall()
                updateSnapshot = snap
                onUpdateSnapshotChanged?(snap)
                response = ["update": snap.dictionary]
            case ("POST", "/api/wake"):
                let body = try JSONObject.decode(req.body)
                let broadcastOverride = try JSONObject.optString(body, "broadcast")
                let localLANs = WakeOnLAN.activeLANInterfaces()
                let result: WakeResult
                if let peerQuery = try JSONObject.optString(body, "peer"), !peerQuery.isEmpty {
                    let saved = SettingsStore.loadPeers().first {
                        $0.id.caseInsensitiveCompare(peerQuery) == .orderedSame ||
                        $0.name.caseInsensitiveCompare(peerQuery) == .orderedSame ||
                        $0.host.caseInsensitiveCompare(peerQuery) == .orderedSame
                    }
                    if let saved, !saved.mac.isEmpty, let norm = WakeOnLAN.normalizeMAC(saved.mac) {
                        let iface = LANInterface(mac: norm, ip: "", broadcast: saved.broadcast, subnet: saved.subnet)
                        result = try WakeOnLAN.wakeInterfaces(
                            [iface], broadcastOverride: broadcastOverride,
                            localDeviceName: deviceName, localLANs: localLANs
                        )
                    } else {
                        let cached = WakeOnLAN.findCachedPeer(matching: peerQuery)
                        let targetInterfaces = WakeOnLAN.resolveInterfaces(for: peerQuery, cached: cached)
                        if !targetInterfaces.isEmpty {
                            result = try WakeOnLAN.wakeInterfaces(
                                targetInterfaces, broadcastOverride: broadcastOverride,
                                localDeviceName: deviceName, localLANs: localLANs
                            )
                        } else if let mac = WakeOnLAN.normalizeMAC(peerQuery) {
                            try WakeOnLAN.sendMagicPacket(mac: mac, broadcast: broadcastOverride, localLANs: localLANs)
                            result = WakeResult(mac: mac, via: deviceName, relayed: false)
                        } else {
                            throw PlatformError("No MAC address found for '\(peerQuery)'.", status: 404)
                        }
                    }
                } else {
                    guard let rawMAC = body["mac"] as? String, let mac = WakeOnLAN.normalizeMAC(rawMAC) else {
                        throw PlatformError("Invalid MAC address. Expected XX:XX:XX:XX:XX:XX.", status: 400)
                    }
                    try WakeOnLAN.sendMagicPacket(mac: mac, broadcast: broadcastOverride, localLANs: localLANs)
                    result = WakeResult(mac: mac, via: deviceName, relayed: false)
                }
                response = ["ok": true, "mac": result.mac, "via": result.via, "relayed": false]
            case ("POST", "/api/network"), ("POST", "/api/direct"):
                guard req.local else { throw PlatformError("Local access required.", status: 403) }
                let body = try JSONObject.decode(req.body)
                let enabled = try JSONObject.optBool(body, "enabled")
                let rotateA = try JSONObject.optBool(body, "rotateToken") == true
                let rotateB = try JSONObject.optBool(body, "rotate") == true
                let rotateToken = rotateA || rotateB
                let password = try JSONObject.optString(body, "password")
                let clearPassword = try JSONObject.optBool(body, "clearPassword") == true
                let bind = try JSONObject.optString(body, "bind")
                let tlsCert = try JSONObject.optString(body, "tlsCert")
                let tlsKey = try JSONObject.optString(body, "tlsKey")
                let publicHost = try JSONObject.optString(body, "publicHost")
                var portValue: UInt16?
                if let p = try JSONObject.optInt(body, "port") {
                    guard (1024...65535).contains(p) else {
                        throw PlatformError("Port must be between 1024 and 65535.", status: 400)
                    }
                    portValue = UInt16(p)
                }
                _ = try await updateDirect(
                    enabled: enabled, port: portValue, bind: bind,
                    rotateToken: rotateToken, password: password, clearPassword: clearPassword,
                    tlsCert: tlsCert, tlsKey: tlsKey, publicHost: publicHost
                )
                var payload = directStatusPayload(includeToken: true)
                if let u = primaryURLString { payload["url"] = u }
                response = payload
            case ("GET", "/api/peers"):
                guard req.local else { throw PlatformError("Local access required.", status: 403) }
                response = ["peers": SettingsStore.loadPeers().map(\.dictionary)]
            case ("POST", "/api/peers"):
                guard req.local else { throw PlatformError("Local access required.", status: 403) }
                let body = try JSONObject.decode(req.body)
                guard let peer = SavedPeer(dictionary: body) else {
                    throw PlatformError("Peer requires name, host, and valid port.", status: 400)
                }
                if !peer.mac.isEmpty && WakeOnLAN.normalizeMAC(peer.mac) == nil {
                    throw PlatformError("Invalid MAC address.", status: 400)
                }
                try SettingsStore.upsertPeer(peer)
                response = ["ok": true]
            case ("DELETE", let p) where p.hasPrefix("/api/peers/"):
                guard req.local else { throw PlatformError("Local access required.", status: 403) }
                let target = String(p.dropFirst("/api/peers/".count))
                guard !target.isEmpty, try SettingsStore.removePeer(target) else {
                    throw PlatformError("Peer not found.", status: 404)
                }
                response = ["ok": true]
            case ("POST", "/api/offer"):
                do {
                    PlatformPower.wakeDisplay()
                    let o = try JSONObject.decode(req.body)
                    guard let sdp = o["sdp"] as? String,
                          let displayID = o["displayID"] as? String,
                          let fps = JSONObject.int(o, "fps"),
                          let audio = JSONObject.bool(o, "audio") else {
                        throw PlatformError("Invalid offer payload.", status: 400)
                    }
                    guard let display = displays.resolve(displayID) else {
                        throw PlatformError("This display is unavailable.", status: 404)
                    }
                    guard Self.supportedFrameRates.contains(fps) else {
                        throw PlatformError("Unsupported frame rate.", status: 400)
                    }
                    let maxBitrateMbps = try JSONObject.optInt(o, "maxBitrateMbps")
                    let showCursor = try JSONObject.optBool(o, "showCursor") == true
                    let codec = try JSONObject.optString(o, "codec")
                    let preferredCodec = try JSONObject.optString(o, "preferredCodec")
                    let hevcLevel = try JSONObject.optInt(o, "hevcLevel")
                        .flatMap { CaptureLimits.hevcLevels.keys.contains($0) ? $0 : nil }
                    let rawMaxWidth = try JSONObject.optInt(o, "maxWidth")
                    let rawMaxHeight = try JSONObject.optInt(o, "maxHeight")
                    let maxCaptureSize: (width: Int, height: Int)? =
                        if let mw = rawMaxWidth, let mh = rawMaxHeight, mw > 0, mh > 0 {
                            (width: max(320, mw), height: max(320, mh))
                        } else {
                            nil
                        }
                    let trace = try JSONObject.optBool(o, "trace") == true
                    if req.direct {
                        guard directConfig.enabled, req.directToken == directConfig.sessionCookie else {
                            throw PlatformError("Access token revoked.", status: 401)
                        }
                    }
                    var hostIPs = DirectNetwork.resolvedHostIPs(hostHeader: req.hostHeader, clientIP: req.clientIP)
                    if hostIPs.isEmpty {
                        hostIPs = ["127.0.0.1"]
                    }
                    let result = try await media.answer(
                        sdp: sdp, displayID: display, fps: fps,
                        maxBitrateMbps: maxBitrateMbps, showCursor: showCursor,
                        codec: codec, preferredCodec: preferredCodec, hevcLevel: hevcLevel,
                        maxCaptureSize: maxCaptureSize, audio: audio,
                        hostIPs: hostIPs, clientIP: req.clientIP, direct: req.direct,
                        trace: trace
                    )
                    response = ["sessionID": result.sessionID, "sdp": result.sdp]
                } catch {
                    media.lastSessionError = error.localizedDescription
                    throw error
                }
            case ("POST", let p) where p.hasPrefix("/api/sessions/"):
                let parts = p.split(separator: "/")
                guard parts.count == 4 else { throw PlatformError("Unknown endpoint.", status: 404) }
                let sessionID = String(parts[2])
                let action = parts[3]
                let body = try JSONObject.decode(req.body)
                if action == "audio" {
                    guard let sdp = body["sdp"] as? String else {
                        throw PlatformError("Invalid audio offer.", status: 400)
                    }
                    guard let answer = try await media.enableAudio(sessionID: sessionID, sdp: sdp) else {
                        throw PlatformError("Session closed.", status: 404)
                    }
                    response = ["sdp": answer]
                } else if action == "stream" || action == "display" {
                    let targetDisplay: CGDirectDisplayID?
                    if action == "display" {
                        guard let requested = try JSONObject.optString(body, "displayId"),
                              let resolved = displays.resolve(requested) else {
                            throw PlatformError("Display not found.", status: 404)
                        }
                        targetDisplay = resolved
                    } else {
                        targetDisplay = nil
                    }
                    let maxBitrateMbps = try JSONObject.optInt(body, "maxBitrateMbps")
                    let updateBitrate = try JSONObject.optBool(body, "updateBitrate") == true
                    let fps = try JSONObject.optInt(body, "fps")
                    let showCursor = try JSONObject.optBool(body, "showCursor")
                    if let fps, !Self.supportedFrameRates.contains(fps) {
                        throw PlatformError("Unsupported frame rate.", status: 400)
                    }
                    let ok: Bool
                    if let targetDisplay {
                        ok = try await media.switchDisplay(
                            sessionID: sessionID, displayID: targetDisplay,
                            maxBitrateMbps: maxBitrateMbps, updateBitrate: updateBitrate,
                            fps: fps, showCursor: showCursor
                        )
                    } else {
                        ok = try await media.updateStream(
                            sessionID: sessionID, maxBitrateMbps: maxBitrateMbps,
                            updateBitrate: updateBitrate, fps: fps, showCursor: showCursor
                        )
                    }
                    guard ok else { throw PlatformError("Session closed.", status: 404) }
                    response = [:] as [String: String]
                } else {
                    throw PlatformError("Unknown endpoint.", status: 404)
                }
            case ("GET", let p) where p.hasPrefix("/api/sessions/") && p.hasSuffix("/stats"):
                let path = p.split(separator: "/")
                guard path.count == 4, let stats = await media.stats(sessionID: String(path[2])) else {
                    throw PlatformError("Session closed.", status: 404)
                }
                response = stats
            case ("DELETE", let p) where p.hasPrefix("/api/sessions/"):
                media.close(sessionID: String(p.dropFirst("/api/sessions/".count)))
                response = [:] as [String: String]
            case ("GET", "/api/drop-target"), ("POST", "/api/drop-target"):
                let x: Double?, y: Double?, displayParam: String?
                if req.method == "POST" {
                    let payload = try JSONObject.decode(req.body)
                    x = JSONObject.double(payload, "x")
                    y = JSONObject.double(payload, "y")
                    displayParam = payload["display"] as? String
                } else {
                    x = req.query["x"].flatMap(Double.init)
                    y = req.query["y"].flatMap(Double.init)
                    displayParam = req.query["display"]
                }
                guard let normX = x, let normY = y, normX.isFinite, normY.isFinite else {
                    throw PlatformError("Supply finite x and y coordinates.", status: 400)
                }
                let displayID = displayParam.flatMap { displays.resolve($0) } ?? CGMainDisplayID()
                let probed = await dropProbe.probe(normX: normX, normY: normY, displayID: displayID)
                if probed.kind == "folder", let folderPath = probed.path {
                    transfer.registerProbedFolder(folderPath)
                }
                response = probed.jsonObject
            case ("GET", "/api/clipboard"):
                response = ["text": transfer.clipboardText()]
            case ("POST", "/api/clipboard"):
                let payload = try JSONObject.decode(req.body)
                let html = payload["html"] as? String
                let text = payload["text"] as? String
                if html != nil || text != nil {
                    try transfer.setClipboardContent(text: text, html: html)
                    response = [:] as [String: String]
                } else if let files = payload["files"] as? [String] {
                    if payload["paste"] as? Bool == true,
                       let normX = JSONObject.double(payload, "x"),
                       let normY = JSONObject.double(payload, "y"),
                       normX.isFinite, normY.isFinite {
                        let resolved = try transfer.resolveClipboardFiles(files)
                        let displayID = (payload["display"] as? String).flatMap { displays.resolve($0) } ?? CGMainDisplayID()
                        let result = await nativeFileDrag.performDropWithFallback(
                            urls: resolved.map(\.url),
                            at: normX,
                            normY: normY,
                            displayID: displayID
                        ) { [weak self] in
                            guard let self else { return false }
                            self.transfer.writeClipboardFiles(resolved)
                            return await self.pasteAtAction(normX, normY, displayID)
                        }
                        if result.pending {
                            response = ["pasted": false, "dropped": false, "pending": true]
                        } else {
                            response = ["pasted": result.pasted, "dropped": result.dropped]
                        }
                    } else {
                        try transfer.setClipboardFiles(files)
                        response = [:] as [String: String]
                    }
                } else {
                    throw PlatformError("Expected clipboard text, html, or files.", status: 400)
                }
            case ("POST", "/api/displays"):
                let v = try JSONObject.decode(req.body)
                guard let width = JSONObject.int(v, "width"),
                      let height = JSONObject.int(v, "height"),
                      let hiDPI = JSONObject.bool(v, "hiDPI") else {
                    throw PlatformError("Supply width, height and hiDPI.", status: 400)
                }
                try await displays.setVirtual(width: width, height: height, hiDPI: hiDPI)
                displayError = nil
                guard let id = displays.resolve("virtual"), let row = displays.row(id) else {
                    throw PlatformError("The virtual display is unavailable.", status: 500)
                }
                response = row
            case ("POST", let p) where p.hasPrefix("/api/displays/") && p.hasSuffix("/mode"):
                let path = p.split(separator: "/")
                guard path.count == 4, let id = displays.resolve(String(path[2])) else {
                    throw PlatformError("This display is unavailable.", status: 404)
                }
                let mode = try JSONObject.decode(req.body)
                if try JSONObject.optBool(mode, "restore") == true {
                    try await displays.restoreMode(id)
                } else if let width = try JSONObject.optInt(mode, "width"),
                          let height = try JSONObject.optInt(mode, "height"),
                          let hiDPI = try JSONObject.optBool(mode, "hiDPI") {
                    try await displays.match(id, width: width, height: height, hiDPI: hiDPI)
                } else {
                    throw PlatformError("Supply width, height and hiDPI, or request restore.", status: 400)
                }
                await media.refreshDisplayGeometry(displayID: id)
                guard let row = displays.row(id) else { throw PlatformError("This display is unavailable.", status: 404) }
                response = row
            case ("DELETE", let p) where p.hasPrefix("/api/displays/"):
                let id = String(p.dropFirst("/api/displays/".count))
                guard displays.list().contains(where: { $0["isVirtual"] as? Bool == true && $0["id"] as? String == id }) else {
                    throw PlatformError("Virtual display not found.", status: 404)
                }
                try displays.removeVirtual()
                response = [:] as [String: String]
            default:
                throw PlatformError("Unknown endpoint.", status: 404)
            }
            return try .json(response)
        } catch is ReverseControlActive {
            return .error("Another device is already controlling this host.", status: 409, code: "reverse-control")
        } catch let error as PlatformError {
            return .error(error.localizedDescription, status: error.status)
        } catch {
            return .error(error.localizedDescription, status: 500)
        }
    }

    private func wakeablePeersPayload(localLANs: [LANInterface]) -> [[String: Any]] {
        guard !localLANs.isEmpty else { return [] }
        var seenMACs = Set<String>()
        var rows: [[String: Any]] = []

        for peer in SettingsStore.loadPeers() {
            guard !peer.mac.isEmpty, let norm = WakeOnLAN.normalizeMAC(peer.mac) else { continue }
            let matched = peer.subnet.isEmpty
                ? localLANs.first
                : localLANs.first { WakeOnLAN.matchesSubnet(interfaces: [$0], subnet: peer.subnet, ip: nil) }
            guard let matched else { continue }
            seenMACs.insert(norm)
            rows.append([
                "id": peer.id,
                "name": peer.name,
                "mac": norm,
                "broadcast": peer.broadcast.isEmpty ? matched.broadcast : peer.broadcast,
                "subnet": peer.subnet.isEmpty ? matched.subnet : peer.subnet,
                "deviceType": peer.deviceType
            ])
        }

        for entry in WakeOnLAN.loadCachedPeers().values {
            guard let matched = entry.lan.first(where: {
                WakeOnLAN.matchesSubnet(interfaces: localLANs, subnet: $0.subnet, ip: $0.ip)
            }), !seenMACs.contains(matched.mac) else { continue }
            seenMACs.insert(matched.mac)
            var item: [String: Any] = [
                "id": entry.id,
                "name": entry.name,
                "mac": matched.mac,
                "broadcast": matched.broadcast,
                "subnet": matched.subnet
            ]
            if let dt = entry.deviceType, !dt.isEmpty { item["deviceType"] = dt }
            rows.append(item)
        }

        return rows.insertionSorted {
            let lhs = ($0["name"] as? String) ?? ""
            let rhs = ($1["name"] as? String) ?? ""
            return lhs.localizedStandardCompare(rhs) == .orderedAscending
        }
    }
}
