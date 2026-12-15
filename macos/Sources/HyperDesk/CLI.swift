import AppKit
import Darwin
import Foundation

/// CLI entrypoint embedded inside the HyperDesk binary.
enum HyperDeskCLI {
    private static let bundleID = "io.github.nepenth.hyperdesk"
    private static let adminPort = DirectNetworkConfig.defaultAdminPort
    private static let subcommands = [
        "start", "stop", "url", "status", "display", "network", "direct", "tls", "token", "password", "peer", "wake", "update", "help", "--help", "-h"
    ]

    static func shouldHandle(_ args: [String]) -> Bool {
        guard args.count >= 2 else { return false }
        let first = args[1]
        if first == "--daemon" || first == "--headless" || first.hasPrefix("-psn_") {
            return false
        }
        return subcommands.contains(first)
    }

    static func activateExistingIfRunning() {
        let myPID = ProcessInfo.processInfo.processIdentifier
        let existing = NSRunningApplication
            .runningApplications(withBundleIdentifier: bundleID)
            .contains { $0.processIdentifier != myPID }
        guard existing else { return }
        let appURL = resolveAppBundleURL()
        let proc = Process()
        proc.executableURL = URL(fileURLWithPath: "/usr/bin/open")
        proc.arguments = ["-a", appURL.path]
        try? proc.run()
        proc.waitUntilExit()
        exit(proc.terminationStatus)
    }

    static func run(_ args: [String]) -> Never {
        let cmd = args[1]
        let rest = Array(args.dropFirst(2))

        let code: Int32
        switch cmd {
        case "help", "--help", "-h":
            printHelp()
            code = 0
        case "start":
            code = runStart(args: rest)
        case "stop":
            code = runStop()
        case "url":
            code = runURL()
        case "status":
            code = runStatus()
        case "display":
            code = runDisplay(args: rest)
        case "network", "direct":
            code = runNetwork(args: rest)
        case "token":
            code = runToken(args: rest)
        case "password":
            code = runPassword(args: rest)
        case "tls":
            code = runTLS(args: rest)
        case "peer":
            code = runPeer(args: rest)
        case "wake":
            code = runWake(args: rest)
        case "update":
            code = runUpdate(args: rest)
        default:
            printHelp()
            code = 2
        }
        exit(code)
    }

    private static func printHelp() {
        out("""
        HyperDesk - High-performance LAN/VPN remote desktop

        Usage:
          hyperdesk                             Open the HyperDesk desktop window
          hyperdesk start [--headless]          Launch host in background and wait until ready
          hyperdesk stop                        Stop the running HyperDesk host
          hyperdesk status                      Show host status, URL, TLS, displays, and LAN/saved peers
          hyperdesk url                         Print this device's authenticated viewer URL
          hyperdesk display add --width W --height H [--hidpi]
                                                Create a virtual display
          hyperdesk display remove              Remove the virtual display
          hyperdesk network on [--port N]       Enable LAN / VPN listener
          hyperdesk network off                 Disable LAN / VPN listener
          hyperdesk token show                  Print the raw access token
          hyperdesk token rotate                Generate a new access token
          hyperdesk password set                Set or change host login password (Argon2id)
          hyperdesk password clear              Remove host login password (token-only)
          hyperdesk tls set --cert F --key F [--host H]
                                                Enable HTTPS with a PEM certificate and key
          hyperdesk tls off                     Disable HTTPS and fall back to HTTP
          hyperdesk peer list                   List saved LAN/VPN peers
          hyperdesk peer add <name> <host> [--port N] [--tls] [--token T] [--mac M]
                                                Save or update a peer
          hyperdesk peer remove <name|id>       Remove a saved peer
          hyperdesk wake <peer|mac> [--broadcast IP]
                                                Send a local LAN Wake-on-LAN packet
          hyperdesk update check                Check GitHub Releases for a signed macOS update
          hyperdesk update install              Download, verify, and install the latest macOS update
          hyperdesk --help                      Show this help message
        """)
    }

    // MARK: - Commands

    private static func runStart(args: [String]) -> Int32 {
        if let status = fetchStatus(), (status["network"] as? [String: Any]) != nil {
            return emitStatus(status, includePeers: false)
        }

        let appURL = resolveAppBundleURL()
        let proc = Process()
        proc.executableURL = URL(fileURLWithPath: "/usr/bin/open")
        proc.arguments = ["-g", "-a", appURL.path, "--args", "--headless"]
        do {
            try proc.run()
            proc.waitUntilExit()
        } catch {
            return fail("Could not launch HyperDesk: \(error.localizedDescription)")
        }

        var lastStatus: [String: Any]?
        for _ in 0..<40 {
            if let status = fetchStatus() {
                lastStatus = status
                if let net = status["network"] as? [String: Any],
                   (net["listening"] as? Bool) == true || (net["enabled"] as? Bool) == false {
                    return emitStatus(status, includePeers: false)
                }
            }
            Thread.sleep(forTimeInterval: 0.25)
        }
        if let lastStatus {
            return emitStatus(lastStatus, includePeers: false)
        }
        return fail("Timed out waiting for HyperDesk host on 127.0.0.1:\(adminPort).")
    }

    private static func runStop() -> Int32 {
        let running = NSRunningApplication.runningApplications(withBundleIdentifier: bundleID)
        let myPID = ProcessInfo.processInfo.processIdentifier
        var stopped = 0
        for app in running where app.processIdentifier != myPID {
            if app.terminate() { stopped += 1 }
        }
        out(stopped > 0 ? "Stopped HyperDesk." : "HyperDesk is not running.")
        return 0
    }

    private static func runURL() -> Int32 {
        guard let status = fetchStatus() else {
            return fail("HyperDesk is not running. Run `hyperdesk start` first.")
        }
        if let net = status["network"] as? [String: Any],
           let urls = net["urls"] as? [String],
           let first = urls.first, !first.isEmpty {
            out(first)
            return 0
        }
        if let url = status["url"] as? String, !url.isEmpty {
            out(url)
            return 0
        }
        return fail("No active LAN/VPN URL is available.")
    }

    private static func runStatus() -> Int32 {
        guard let status = fetchStatus() else {
            fputs("Status:   Not running\n", stderr)
            let lines = discoverPeerLines()
            if lines.isEmpty {
                fputs("Peers:    none\n", stderr)
            } else {
                printSection("Peers:", lines, stream: stderr)
            }
            fputs("\nAction required:\n  - HyperDesk is not running. Run `hyperdesk start`.\n", stderr)
            return 1
        }
        return emitStatus(status, includePeers: true)
    }

    private static func discoverPeerLines() -> [String] {
        let sem = DispatchSemaphore(value: 0)
        var lines: [String] = []
        Task {
            let peers = await PeerDiscovery.discover()
            lines = peers.map { peer in
                var meta: [String] = []
                meta.append(peer.available ? "online" : "offline")
                if peer.available {
                    if let ms = peer.latencyMs { meta.append("\(ms)ms") }
                    if peer.tls { meta.append("HTTPS") }
                    if peer.isMDNS { meta.append("mDNS") }
                    else if peer.isSaved { meta.append("saved") }
                }
                let summary = "\(peer.name) (\(meta.joined(separator: ", ")))"
                if let u = peer.url?.absoluteString {
                    return "\(summary): \(u)"
                }
                return summary
            }
            sem.signal()
        }
        sem.wait()
        return lines
    }

    private static func runDisplay(args: [String]) -> Int32 {
        guard let action = args.first else {
            return fail("Usage: hyperdesk display add --width W --height H [--hidpi] | remove")
        }
        switch action {
        case "add":
            let width = intFlag("--width", in: args) ?? 1920
            let height = intFlag("--height", in: args) ?? 1080
            let hiDPI = args.contains("--hidpi")
            let body: [String: Any] = ["width": width, "height": height, "hiDPI": hiDPI]
            let result = localRequest(method: "POST", path: "/api/displays", body: body)
            guard case .response(let code, let data) = result, code == 200, let data,
                  let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else {
                if case .transportError(let msg) = result { return fail(msg) }
                if case .response(_, let data) = result, let err = extractError(data) { return fail(err) }
                return fail("Could not create virtual display.")
            }
            let w = obj["width"] as? Int ?? width
            let h = obj["height"] as? Int ?? height
            let pw = obj["pixelWidth"] as? Int ?? w
            let ph = obj["pixelHeight"] as? Int ?? h
            out("Display:  \(w)x\(h) (\(pw)x\(ph) px)")
            return 0

        case "remove":
            guard let status = fetchStatus(),
                  let displays = status["displays"] as? [[String: Any]],
                  let virtual = displays.first(where: { ($0["isVirtual"] as? Bool) == true }),
                  let id = virtual["id"] as? String else {
                return fail("No virtual display is active.")
            }
            let result = localRequest(method: "DELETE", path: "/api/displays/\(id)", body: nil)
            guard case .response(let code, _) = result, code == 200 else {
                if case .transportError(let msg) = result { return fail(msg) }
                if case .response(_, let data) = result, let err = extractError(data) { return fail(err) }
                return fail("Could not remove virtual display.")
            }
            out("Display:  removed")
            return 0

        default:
            return fail("Unknown display subcommand: \(action)")
        }
    }

    private static func readHiddenLine(prompt: String) -> String? {
        let isTTY = isatty(STDIN_FILENO) != 0
        var oldt = termios()
        var echoOff = false
        if isTTY {
            fputs(prompt, stderr)
            fflush(stderr)
            if tcgetattr(STDIN_FILENO, &oldt) == 0 {
                var newt = oldt
                newt.c_lflag &= ~tcflag_t(ECHO)
                if tcsetattr(STDIN_FILENO, TCSANOW, &newt) == 0 {
                    echoOff = true
                }
            }
        }
        let line = readLine(strippingNewline: true)
        if echoOff {
            _ = tcsetattr(STDIN_FILENO, TCSANOW, &oldt)
            fputs("\n", stderr)
        }
        return line
    }

    private static func runToken(args: [String]) -> Int32 {
        switch args.first {
        case "show":
            if let status = fetchStatus(),
               let net = status["network"] as? [String: Any],
               let tok = net["token"] as? String, !tok.isEmpty {
                out(tok)
                return 0
            }
            let cfg = SettingsStore.loadDirectNetwork()
            if !cfg.token.isEmpty {
                out(cfg.token)
                return 0
            }
            return fail("No access token configured yet. Run `hyperdesk start` first.")
        case "rotate":
            return runNetwork(args: ["rotate-token"])
        default:
            return fail("Usage: hyperdesk token show | rotate")
        }
    }

    private static func runPassword(args: [String]) -> Int32 {
        guard let action = args.first else {
            return fail("Usage: hyperdesk password set | clear")
        }
        switch action {
        case "clear":
            let result = localRequest(method: "POST", path: "/api/network", body: ["clearPassword": true], timeout: 10)
            switch result {
            case .notRunning:
                var cfg = SettingsStore.loadDirectNetwork()
                cfg.passwordHash = ""
                do {
                    try SettingsStore.saveDirectNetwork(cfg)
                } catch {
                    return fail(error.localizedDescription)
                }
                out("Host password cleared in settings.json.")
                return 0
            case .transportError(let msg):
                return fail(msg)
            case .response(let code, let data):
                guard code == 200 else {
                    return fail(extractError(data) ?? "Could not clear host password.")
                }
                out("Host password cleared (access token login remains active).")
                return 0
            }

        case "set":
            let password: String
            if args.count >= 2 && !args[1].hasPrefix("-") {
                password = args[1]
            } else {
                guard let first = readHiddenLine(prompt: "New HyperDesk password: ") else {
                    return fail("Aborted.")
                }
                if isatty(STDIN_FILENO) != 0 {
                    guard let second = readHiddenLine(prompt: "Confirm password: ") else {
                        return fail("Aborted.")
                    }
                    guard first == second else {
                        return fail("Passwords do not match.")
                    }
                }
                password = first
            }
            let byteCount = password.utf8.count
            guard byteCount >= DirectNetworkConfig.minPasswordLength,
                  byteCount <= DirectNetworkConfig.maxPasswordLength else {
                return fail("Password must be between \(DirectNetworkConfig.minPasswordLength) and \(DirectNetworkConfig.maxPasswordLength) characters.")
            }

            let result = localRequest(method: "POST", path: "/api/network", body: ["password": password], timeout: 15)
            switch result {
            case .notRunning:
                guard let hashed = DirectNetworkConfig.hashPassword(password) else {
                    return fail("Failed to hash password.")
                }
                var cfg = SettingsStore.loadDirectNetwork()
                cfg.passwordHash = hashed
                do {
                    try SettingsStore.saveDirectNetwork(cfg)
                } catch {
                    return fail(error.localizedDescription)
                }
                out("Host password saved (Argon2id) to settings.json.")
                return 0
            case .transportError(let msg):
                return fail(msg)
            case .response(let code, let data):
                guard code == 200 else {
                    return fail(extractError(data) ?? "Could not set host password.")
                }
                out("Host password updated (Argon2id). Existing viewer sessions were signed out.")
                return 0
            }

        default:
            return fail("Usage: hyperdesk password set | clear")
        }
    }

    private static func runTLS(args: [String]) -> Int32 {
        guard let action = args.first else {
            return fail("Usage: hyperdesk tls set --cert <pem> --key <pem> [--host <hostname>] | off")
        }
        var payload: [String: Any] = [:]
        switch action {
        case "off":
            payload["tlsCert"] = ""
            payload["tlsKey"] = ""
            payload["publicHost"] = ""
        case "set":
            guard let cert = stringFlag("--cert", in: args),
                  let key = stringFlag("--key", in: args) else {
                return fail("Both --cert and --key are required.")
            }
            payload["tlsCert"] = cert
            payload["tlsKey"] = key
            if let host = stringFlag("--host", in: args) {
                payload["publicHost"] = host
            }
        default:
            return fail("Unknown tls subcommand: \(action)")
        }

        let result = localRequest(method: "POST", path: "/api/network", body: payload, timeout: 10)
        switch result {
        case .notRunning:
            var cfg = SettingsStore.loadDirectNetwork()
            cfg.tlsCert = (payload["tlsCert"] as? String) ?? ""
            cfg.tlsKey = (payload["tlsKey"] as? String) ?? ""
            if let pub = payload["publicHost"] as? String { cfg.publicHost = pub }
            do {
                try SettingsStore.saveDirectNetwork(cfg)
            } catch {
                return fail(error.localizedDescription)
            }
            out("TLS settings saved (starts on next `hyperdesk start`).")
            return 0
        case .transportError(let message):
            return fail(message)
        case .response(let code, let data):
            guard code == 200, let data,
                  let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else {
                return fail(extractError(data) ?? "Could not update TLS settings.")
            }
            let tls = (obj["tls"] as? Bool) == true
            out("TLS:      \(tls ? "enabled (HTTPS)" : "disabled (HTTP)")")
            if let urls = obj["urls"] as? [String], !urls.isEmpty { printSection("URLs:", urls) }
            return 0
        }
    }

    private static func runPeer(args: [String]) -> Int32 {
        guard let action = args.first else {
            return fail("Usage: hyperdesk peer list | add <name> <host> [options] | remove <name|id>")
        }
        switch action {
        case "list":
            let peers = SettingsStore.loadPeers()
            if peers.isEmpty {
                out("No saved peers.")
                return 0
            }
            for p in peers {
                var line = "  \(p.name)  \(DirectNetwork.baseURL(host: p.host, port: p.port, tls: p.tls))"
                if !p.mac.isEmpty { line += "  mac=\(p.mac)" }
                out(line)
            }
            return 0
        case "add":
            guard args.count >= 3 else {
                return fail("Usage: hyperdesk peer add <name> <host> [--port N] [--tls] [--token T] [--mac M] [--broadcast IP]")
            }
            let name = args[1]
            let host = args[2]
            let port = UInt16(intFlag("--port", in: args) ?? Int(DirectNetworkConfig.defaultPort))
            let tls = args.contains("--tls")
            let token = stringFlag("--token", in: args) ?? ""
            var mac = ""
            if let rawMAC = stringFlag("--mac", in: args) {
                guard let norm = WakeOnLAN.normalizeMAC(rawMAC) else {
                    return fail("Invalid MAC address.")
                }
                mac = norm
            }
            let broadcast = stringFlag("--broadcast", in: args) ?? ""
            let deviceType = stringFlag("--device", in: args) ?? "desktop"
            let peer = SavedPeer(
                id: name, name: name, host: host, port: port, tls: tls,
                token: token, mac: mac, broadcast: broadcast, deviceType: deviceType
            )
            do {
                try SettingsStore.upsertPeer(peer)
            } catch {
                return fail(error.localizedDescription)
            }
            out("Saved peer '\(name)' (\(DirectNetwork.baseURL(host: host, port: port, tls: tls)))")
            return 0
        case "remove", "rm":
            guard args.count >= 2 else {
                return fail("Usage: hyperdesk peer remove <name|id>")
            }
            do {
                guard try SettingsStore.removePeer(args[1]) else {
                    return fail("Peer '\(args[1])' not found.")
                }
            } catch {
                return fail(error.localizedDescription)
            }
            out("Removed peer '\(args[1])'.")
            return 0
        default:
            return fail("Unknown peer subcommand: \(action)")
        }
    }

    private static func runNetwork(args: [String]) -> Int32 {
        guard let action = args.first else {
            return fail("Usage: hyperdesk network on [--port N] | off | rotate-token")
        }
        var payload: [String: Any] = [:]
        switch action {
        case "on":
            payload["enabled"] = true
            if let port = intFlag("--port", in: args) {
                payload["port"] = port
            }
        case "off":
            payload["enabled"] = false
        case "rotate-token":
            payload["rotateToken"] = true
        default:
            return fail("Unknown network subcommand: \(action)")
        }

        let result = localRequest(method: "POST", path: "/api/network", body: payload, timeout: 10)
        switch result {
        case .notRunning:
            var cfg = SettingsStore.loadDirectNetwork()
            if let enabled = payload["enabled"] as? Bool { cfg.enabled = enabled }
            if let port = payload["port"] as? Int {
                guard (1024...65535).contains(port), port != Int(adminPort) else {
                    return fail("Port must be between 1024 and 65535 (excluding admin port).")
                }
                cfg.port = UInt16(port)
            }
            if (payload["rotateToken"] as? Bool) == true || (cfg.enabled && cfg.token.isEmpty) {
                cfg.token = DirectNetworkConfig.generateToken()
            }
            do {
                try SettingsStore.saveDirectNetwork(cfg)
            } catch {
                return fail(error.localizedDescription)
            }
            let ifaces = DirectNetwork.interfaces()
            let urls = ifaces.map { DirectNetwork.shareURL(host: $0.address, port: cfg.port, token: cfg.token, tls: cfg.hasTLS) }
            out("Network:  \(cfg.enabled ? "enabled" : "disabled") (port \(cfg.port); starts on next `hyperdesk start`)")
            if cfg.enabled, !urls.isEmpty { printSection("URLs:", urls) }
            return 0
        case .transportError(let message):
            return fail(message)
        case .response(let code, let data):
            guard code == 200, let data,
                  let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else {
                return fail(extractError(data) ?? "Could not update network settings.")
            }
            let enabled = (obj["enabled"] as? Bool) == true
            let port = obj["port"] as? Int ?? Int(DirectNetworkConfig.defaultPort)
            let tls = (obj["tls"] as? Bool) == true
            out("Network:  \(enabled ? "enabled" : "disabled") (port \(port), \(tls ? "HTTPS" : "HTTP"))")
            if enabled, let urls = obj["urls"] as? [String], !urls.isEmpty { printSection("URLs:", urls) }
            return 0
        }
    }

    private static func runWake(args: [String]) -> Int32 {
        var target: String?
        var broadcastOverride: String?
        var i = 0
        while i < args.count {
            let arg = args[i]
            if arg == "--broadcast" {
                guard i + 1 < args.count else { return fail("Missing IPv4 address after --broadcast.") }
                broadcastOverride = args[i + 1]
                i += 2
            } else if arg == "--help" || arg == "-h" {
                out("Usage: hyperdesk wake <peer|mac> [--broadcast <ip>]")
                return 0
            } else if arg.hasPrefix("-") {
                return fail("Unknown flag: \(arg)")
            } else if target == nil {
                target = arg
                i += 1
            } else {
                return fail("Unexpected argument: \(arg)")
            }
        }
        guard let target, !target.isEmpty else {
            return fail("Usage: hyperdesk wake <peer|mac> [--broadcast <ip>]")
        }
        if let broadcastOverride, !WakeOnLAN.isValidBroadcastIPv4(broadcastOverride) {
            return fail("Invalid broadcast IPv4 address: \(broadcastOverride)")
        }

        let localName = Host.current().localizedName ?? "this Mac"
        let localLANs = WakeOnLAN.activeLANInterfaces()

        // 1. Check saved peers first
        if let saved = SettingsStore.loadPeers().first(where: {
            $0.id.caseInsensitiveCompare(target) == .orderedSame ||
            $0.name.caseInsensitiveCompare(target) == .orderedSame ||
            $0.host.caseInsensitiveCompare(target) == .orderedSame
        }), !saved.mac.isEmpty, let norm = WakeOnLAN.normalizeMAC(saved.mac) {
            do {
                let iface = LANInterface(mac: norm, ip: "", broadcast: saved.broadcast, subnet: saved.subnet)
                let res = try WakeOnLAN.wakeInterfaces([iface], broadcastOverride: broadcastOverride, localDeviceName: localName, localLANs: localLANs)
                out("Wake packet sent via \(res.via) (\(res.mac)).")
                return 0
            } catch {
                return fail(error.localizedDescription)
            }
        }

        // 2. Check WoL cache or raw MAC
        let cached = WakeOnLAN.findCachedPeer(matching: target)
        let targetInterfaces = WakeOnLAN.resolveInterfaces(for: target, cached: cached)
        if !targetInterfaces.isEmpty {
            do {
                let res = try WakeOnLAN.wakeInterfaces(targetInterfaces, broadcastOverride: broadcastOverride, localDeviceName: localName, localLANs: localLANs)
                out("Wake packet sent via \(res.via) (\(res.mac)).")
                return 0
            } catch {
                return fail(error.localizedDescription)
            }
        }
        if let rawMAC = WakeOnLAN.normalizeMAC(target) {
            do {
                try WakeOnLAN.sendMagicPacket(mac: rawMAC, broadcast: broadcastOverride, localLANs: localLANs)
                out("Wake packet sent via \(localName) (\(rawMAC)).")
                return 0
            } catch {
                return fail(error.localizedDescription)
            }
        }
        return fail("No MAC address found for '\(target)'. Save the peer with --mac or pass a MAC address (XX:XX:XX:XX:XX:XX).")
    }

    private static func runUpdate(args: [String]) -> Int32 {
        let action = args.first ?? "check"
        switch action {
        case "check":
            let result = localRequest(method: "POST", path: "/api/update/check", body: [:], timeout: 25)
            guard case .response(let code, let data) = result, code == 200, let data,
                  let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
                  let upd = obj["update"] as? [String: Any] else {
                if case .notRunning = result { return fail("HyperDesk is not running. Run `hyperdesk start` first.") }
                if case .transportError(let msg) = result { return fail(msg) }
                if case .response(_, let data) = result, let err = extractError(data) { return fail(err) }
                return fail("Could not check for updates.")
            }
            let current = (upd["current"] as? String) ?? HostController.appVersion
            if let err = upd["error"] as? String, !err.isEmpty {
                return fail("Update check failed: \(err)")
            }
            if let avail = upd["available"] as? String, !avail.isEmpty {
                out("Update available: v\(avail) (current: v\(current))")
                out("Run `hyperdesk update install` to verify and install.")
            } else {
                out("HyperDesk v\(current) is up to date.")
            }
            return 0
        case "install":
            let result = localRequest(method: "POST", path: "/api/update/install", body: [:], timeout: 30)
            guard case .response(let code, let data) = result, code == 200, let data,
                  let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
                  let upd = obj["update"] as? [String: Any] else {
                if case .notRunning = result { return fail("HyperDesk is not running. Run `hyperdesk start` first.") }
                if case .transportError(let msg) = result { return fail(msg) }
                if case .response(_, let data) = result, let err = extractError(data) { return fail(err) }
                return fail("Could not start update install.")
            }
            if let err = upd["error"] as? String, !err.isEmpty {
                return fail("Update failed: \(err)")
            }
            if let avail = upd["available"] as? String, !avail.isEmpty {
                out("Downloading, verifying (Ed25519), and installing HyperDesk v\(avail)…")
                out("HyperDesk will relaunch automatically once installed.")
            } else {
                out("HyperDesk is already up to date.")
            }
            return 0
        default:
            return fail("Usage: hyperdesk update check | install")
        }
    }

    // MARK: - Helpers

    private static func emitStatus(_ status: [String: Any], includePeers: Bool) -> Int32 {
        let screenRecording = (status["screenRecording"] as? Bool) == true
        let accessibility = (status["accessibility"] as? Bool) == true
        let url = status["url"] as? String
        let displays = status["displays"] as? [[String: Any]] ?? []
        let net = (status["network"] as? [String: Any]) ?? (status["direct"] as? [String: Any])
        let netEnabled = (net?["enabled"] as? Bool) == true
        let netListening = (net?["listening"] as? Bool) == true
        let netTLS = (net?["tls"] as? Bool) == true
        let hasPassword = (net?["hasPassword"] as? Bool) == true
        let netURLs = net?["urls"] as? [String] ?? []
        let netPort = net?["port"] as? Int ?? Int(DirectNetworkConfig.defaultPort)
        let version = (status["version"] as? String) ?? HostController.appVersion

        var actions: [String] = []
        if !screenRecording {
            actions.append("Enable Screen Recording for HyperDesk in System Settings -> Privacy & Security -> Screen Recording.")
        }
        if !accessibility {
            actions.append("Enable Accessibility for HyperDesk in System Settings -> Privacy & Security -> Accessibility.")
        }
        if !netEnabled || !netListening || net?["error"] != nil {
            actions.append((net?["error"] as? String) ?? "Enable the network listener (`hyperdesk network on`).")
        }
        if displays.isEmpty {
            actions.append("No display detected. Run `hyperdesk display add --width 1920 --height 1080 --hidpi` to create a virtual display.")
        }

        let ready = actions.isEmpty
        let name = status["name"] as? String ?? "Mac"
        out("Device:   \(name)")
        out("Version:  \(version)")
        let osVer = ProcessInfo.processInfo.operatingSystemVersion
        let osStr = "\(osVer.majorVersion).\(osVer.minorVersion).\(osVer.patchVersion)"
        #if arch(arm64)
        let arch = "arm64"
        #elseif arch(x86_64)
        let arch = "x86_64"
        #else
        let arch = "unknown"
        #endif
        let codecList = (status["codecs"] as? [String] ?? []).joined(separator: ",")
        out("Host:     macOS \(osStr) (\(arch)), codecs=\(codecList.isEmpty ? "none" : codecList)")
        out("Status:   \(ready ? "Ready" : "Action required")")
        out("URL:      \(url ?? "(unavailable)")")
        if netEnabled {
            printSection("Network:  \(netListening ? "listening" : "error") (port \(netPort), \(netTLS ? "HTTPS/TLS" : "HTTP"))", netURLs)
        } else {
            out("Network:  disabled")
        }
        out("Password: \(hasPassword ? "set (Argon2id, alongside access token)" : "not set (access token only)")")
        if displays.isEmpty {
            out("Displays: none")
        } else {
            printSection("Displays:", displays.map(formatDisplayLine))
        }
        let sessions = status["sessions"] as? [[String: Any]] ?? []
        let connections = status["connections"] as? Int ?? 0
        if !sessions.isEmpty {
            printSection("Sessions:", sessions.map(formatSessionLine))
        } else if connections > 0 {
            out("Sessions: \(connections)")
        } else {
            out("Sessions: none")
        }
        if let lastErr = str(status, "lastSessionError") {
            out("LastError: \(lastErr)")
        }
        if let dispErr = str(status, "displayError") {
            out("DisplayErr: \(dispErr)")
        }
        if includePeers {
            let peers = discoverPeerLines()
            if peers.isEmpty {
                out("Peers:    none")
            } else {
                printSection("Peers:", peers)
            }
        }
        if !actions.isEmpty { printSection("\nAction required:", actions) }
        return 0
    }

    @inline(never)
    private static func str(_ dict: [String: Any], _ key: String) -> String? {
        guard let raw = (dict[key] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines),
              !raw.isEmpty else { return nil }
        return raw
    }

    @inline(never)
    private static func intVal(_ dict: [String: Any], _ key: String) -> Int {
        (dict[key] as? Int) ?? (dict[key] as? Double).map { Int($0.rounded()) } ?? 0
    }

    @inline(never)
    private static func out(_ line: String) {
        fputs("\(line)\n", stdout)
    }

    @inline(never)
    private static func printSection(_ header: String, _ items: [String], stream: UnsafeMutablePointer<FILE> = stdout) {
        fputs("\(header)\n", stream)
        for item in items { fputs("  - \(item)\n", stream) }
    }

    private static func formatDisplayLine(_ display: [String: Any]) -> String {
        let name = str(display, "name") ?? str(display, "id") ?? "Display"
        let width = intVal(display, "width"), height = intVal(display, "height")
        let pixelWidth = intVal(display, "pixelWidth"), pixelHeight = intVal(display, "pixelHeight")
        let hz = intVal(display, "refreshRate")

        var meta: [String] = []
        if width > 0 && height > 0 { meta.append("\(width)x\(height)") }
        if pixelWidth > 0 && pixelHeight > 0 && (pixelWidth != width || pixelHeight != height) {
            meta.append("\(pixelWidth)x\(pixelHeight) px")
        }
        if hz > 0 { meta.append("\(hz)Hz") }
        if (display["primary"] as? Bool) == true { meta.append("primary") }
        if (display["isVirtual"] as? Bool) == true { meta.append("virtual") }
        if (display["hdr"] as? Bool) == true { meta.append("HDR") }
        return meta.isEmpty ? name : "\(name) (\(meta.joined(separator: ", ")))"
    }

    private static func formatSessionLine(_ session: [String: Any]) -> String {
        let width = intVal(session, "width"), height = intVal(session, "height")
        let fps = intVal(session, "fps")

        var meta: [String] = []
        if width > 0 && height > 0 { meta.append("\(width)x\(height)") }
        if fps > 0 { meta.append("\(fps)fps") }
        if let enc = str(session, "encoder") ?? str(session, "codec") { meta.append(enc) }
        meta.append("direct")
        if let state = str(session, "connectionState") { meta.append(state) }
        if let ice = str(session, "iceState"), ice != "connected" { meta.append("ice=\(ice)") }
        if session["framesEncoded"] is NSNumber { meta.append("frames=\(intVal(session, "framesEncoded"))") }
        if !meta.isEmpty { return meta.joined(separator: ", ") }
        return str(session, "id") ?? "active"
    }

    private enum LocalRequestResult {
        case response(Int, Data?)
        case notRunning
        case transportError(String)
    }

    private static func fetchStatus() -> [String: Any]? {
        guard case .response(let code, let data) = localRequest(method: "GET", path: "/api/status", body: nil),
              code == 200, let data else { return nil }
        return try? JSONSerialization.jsonObject(with: data) as? [String: Any]
    }

    private static func localRequest(method: String, path: String, body: [String: Any]?, timeout: TimeInterval = 5) -> LocalRequestResult {
        guard let url = URL(string: "http://127.0.0.1:\(adminPort)\(path)") else {
            return .transportError("Invalid local API URL.")
        }
        var req = URLRequest(url: url, cachePolicy: .reloadIgnoringLocalCacheData, timeoutInterval: timeout)
        req.httpMethod = method
        if method != "GET" && method != "HEAD" {
            req.setValue("http://127.0.0.1:\(adminPort)", forHTTPHeaderField: "Origin")
        }
        if let body, let encoded = try? JSONSerialization.data(withJSONObject: body) {
            req.httpBody = encoded
            req.setValue("application/json", forHTTPHeaderField: "Content-Type")
        }
        let sem = DispatchSemaphore(value: 0)
        var result: LocalRequestResult = .transportError("Could not reach local HyperDesk host.")
        URLSession.shared.dataTask(with: req) { data, response, error in
            if let http = response as? HTTPURLResponse {
                result = .response(http.statusCode, data)
            } else if let urlErr = error as? URLError, urlErr.code == .cannotConnectToHost {
                result = .notRunning
            } else {
                result = .transportError(error?.localizedDescription ?? "Could not reach local HyperDesk host.")
            }
            sem.signal()
        }.resume()
        sem.wait()
        return result
    }

    private static func resolveAppBundleURL() -> URL {
        if let exec = Bundle.main.executableURL?.resolvingSymlinksInPath() {
            let bundle = exec.deletingLastPathComponent().deletingLastPathComponent().deletingLastPathComponent()
            if bundle.pathExtension == "app" {
                return bundle
            }
        }
        let bundleURL = Bundle.main.bundleURL.resolvingSymlinksInPath()
        if bundleURL.pathExtension == "app" {
            return bundleURL
        }
        let systemApp = URL(fileURLWithPath: "/Applications/HyperDesk.app")
        if FileManager.default.fileExists(atPath: systemApp.path) {
            return systemApp
        }
        return FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent("Applications/HyperDesk.app")
    }

    private static func intFlag(_ flag: String, in args: [String]) -> Int? {
        guard let idx = args.firstIndex(of: flag), idx + 1 < args.count else { return nil }
        return Int(args[idx + 1])
    }

    private static func stringFlag(_ flag: String, in args: [String]) -> String? {
        guard let idx = args.firstIndex(of: flag), idx + 1 < args.count else { return nil }
        return args[idx + 1]
    }

    private static func extractError(_ data: Data?) -> String? {
        guard let data,
              let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
              let err = obj["error"] as? String else { return nil }
        return err
    }

    private static func fail(_ message: String) -> Int32 {
        fputs("Error: \(message)\n", stderr)
        return 1
    }
}
