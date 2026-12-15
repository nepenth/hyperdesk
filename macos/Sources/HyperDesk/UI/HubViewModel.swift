import AppKit
import ServiceManagement

struct HubState: Equatable {
    enum AICopyTarget: Equatable {
        case direct, discovery
    }

    let languageCode: String
    let deviceName: String
    let displayError: String?
    let screenRecording: Bool
    let accessibility: Bool
    let launchAtLogin: Bool
    let lockScreenAccess: Bool
    let connections: Int
    let peers: [DesktopPeer]
    let incomingPeerIDs: Set<String>
    let connectingPeerIDs: [String]
    let wakingPeerIDs: [String]
    let peerWakeFeedback: [String: HubViewModel.WakeFeedback]
    let copiedPeerID: String?
    let discovering: Bool
    let directEnabled: Bool
    let directPort: UInt16
    let directToken: String
    let directHasPassword: Bool
    let directTLS: Bool
    let directPublicHost: String
    let directInterfaces: [DirectNetworkInterface]
    let selectedDirectAddress: String
    let directError: String?
    let directCopied: Bool
    let aiCopiedTarget: AICopyTarget?
    let updateSnapshot: AppUpdaterSnapshot
    let appVersion: String

    var selectableAddresses: [DirectNetworkInterface] {
        var list: [DirectNetworkInterface] = []
        if !directPublicHost.isEmpty {
            let label = directTLS ? "HTTPS · \(directPublicHost)" : "Host · \(directPublicHost)"
            list.append(DirectNetworkInterface(name: "host", address: directPublicHost, label: label))
        }
        list.append(contentsOf: directInterfaces)
        return list
    }

    var directShareURL: String? {
        guard directEnabled, !directToken.isEmpty else { return nil }
        let choices = selectableAddresses
        let host = choices.first(where: { $0.address == selectedDirectAddress })?.address
            ?? choices.first?.address
        guard let host else { return nil }
        return DirectNetwork.shareURL(host: host, port: directPort, token: directToken, tls: directTLS)
    }
}

@MainActor
final class HubViewModel {
    private let host: HostController
    private let onOpenPeer: (DesktopPeer) async -> Void
    private let onPeersUpdated: ([DesktopPeer]) -> Void

    var onChange: ((HubState) -> Void)?
    private var batchDepth = 0
    private var pendingChange = false

    var deviceName = "" {
        didSet { if deviceName != oldValue { notifyChange() } }
    }
    var displayError: String? {
        didSet { if displayError != oldValue { notifyChange() } }
    }
    var screenRecording = false {
        didSet { if screenRecording != oldValue { notifyChange() } }
    }
    var accessibility = false {
        didSet { if accessibility != oldValue { notifyChange() } }
    }
    var launchAtLogin = false {
        didSet { if launchAtLogin != oldValue { notifyChange() } }
    }
    var lockScreenAccess = false {
        didSet { if lockScreenAccess != oldValue { notifyChange() } }
    }
    var connections = 0 {
        didSet { if connections != oldValue { notifyChange() } }
    }
    var peers: [DesktopPeer] = [] {
        didSet { if peers != oldValue { notifyChange() } }
    }
    var connectingPeerIDs: [String] = [] {
        didSet { if connectingPeerIDs != oldValue { notifyChange() } }
    }
    var wakingPeerIDs: [String] = [] {
        didSet { if wakingPeerIDs != oldValue { notifyChange() } }
    }
    struct WakeFeedback: Equatable {
        let message: String
        let isError: Bool
        var detail: String? = nil
    }
    var peerWakeFeedback: [String: WakeFeedback] = [:] {
        didSet { if peerWakeFeedback != oldValue { notifyChange() } }
    }
    var copiedPeerID: String? {
        didSet { if copiedPeerID != oldValue { notifyChange() } }
    }
    var aiCopiedTarget: HubState.AICopyTarget? {
        didSet { if aiCopiedTarget != oldValue { notifyChange() } }
    }
    var discovering = false {
        didSet { if discovering != oldValue { notifyChange() } }
    }
    var directEnabled = true {
        didSet { if directEnabled != oldValue { notifyChange() } }
    }
    var directPort: UInt16 = DirectNetworkConfig.defaultPort {
        didSet { if directPort != oldValue { notifyChange() } }
    }
    var directToken = "" {
        didSet { if directToken != oldValue { notifyChange() } }
    }
    var directHasPassword = false {
        didSet { if directHasPassword != oldValue { notifyChange() } }
    }
    var directTLS = false {
        didSet { if directTLS != oldValue { notifyChange() } }
    }
    var directPublicHost = "" {
        didSet { if directPublicHost != oldValue { notifyChange() } }
    }
    var directInterfaces: [DirectNetworkInterface] = [] {
        didSet { if directInterfaces != oldValue { notifyChange() } }
    }
    var selectedDirectAddress = "" {
        didSet { if selectedDirectAddress != oldValue { notifyChange() } }
    }
    var directError: String? {
        didSet { if directError != oldValue { notifyChange() } }
    }
    var directCopied = false {
        didSet { if directCopied != oldValue { notifyChange() } }
    }
    var updateSnapshot = AppUpdaterSnapshot(
        current: HostController.appVersion,
        available: nil,
        notes: nil,
        state: .idle,
        progress: 0,
        error: nil
    ) {
        didSet { if updateSnapshot != oldValue { notifyChange() } }
    }

    private var directInFlight = false
    private var desiredDirectEnabled: Bool?
    private var directCopyResetTask: Task<Void, Never>?
    private var peerCopyResetTask: Task<Void, Never>?
    private var aiCopyResetTask: Task<Void, Never>?

    init(
        host: HostController,
        onOpenPeer: @escaping (DesktopPeer) async -> Void,
        onPeersUpdated: @escaping ([DesktopPeer]) -> Void
    ) {
        self.host = host
        self.onOpenPeer = onOpenPeer
        self.onPeersUpdated = onPeersUpdated
        refreshLocal()
    }

    deinit {
        directCopyResetTask?.cancel()
        peerCopyResetTask?.cancel()
        aiCopyResetTask?.cancel()
        for task in wakeFeedbackTasks.values {
            task.cancel()
        }
    }

    func makeState() -> HubState {
        let incoming = Set(peers.compactMap { host.media.isControlled(by: $0.hostIP) ? $0.id : nil })
        return HubState(
            languageCode: AppLanguage.shared.resolvedCode,
            deviceName: deviceName,
            displayError: displayError,
            screenRecording: screenRecording,
            accessibility: accessibility,
            launchAtLogin: launchAtLogin,
            lockScreenAccess: lockScreenAccess,
            connections: connections,
            peers: peers,
            incomingPeerIDs: incoming,
            connectingPeerIDs: connectingPeerIDs,
            wakingPeerIDs: wakingPeerIDs,
            peerWakeFeedback: peerWakeFeedback,
            copiedPeerID: copiedPeerID,
            discovering: discovering,
            directEnabled: directEnabled,
            directPort: directPort,
            directToken: directToken,
            directHasPassword: directHasPassword,
            directTLS: directTLS,
            directPublicHost: directPublicHost,
            directInterfaces: directInterfaces,
            selectedDirectAddress: selectedDirectAddress,
            directError: directError,
            directCopied: directCopied,
            aiCopiedTarget: aiCopiedTarget,
            updateSnapshot: updateSnapshot,
            appVersion: HostController.appVersion
        )
    }

    func notifyChange() {
        if batchDepth > 0 {
            pendingChange = true
            return
        }
        onChange?(makeState())
    }

    func performBatch(_ updates: () -> Void) {
        batchDepth += 1
        updates()
        batchDepth -= 1
        if batchDepth == 0 && pendingChange {
            pendingChange = false
            onChange?(makeState())
        }
    }

    func refreshLocal() {
        performBatch {
            deviceName = Host.current().localizedName ?? "Mac"
            displayError = host.displayError
            let perms = PlatformPermissions.status()
            screenRecording = perms["screen"] ?? false
            accessibility = perms["control"] ?? false
            launchAtLogin = SMAppService.mainApp.status == .enabled
            lockScreenAccess = PrivilegedDaemonService.isEnabled
            connections = host.media.sessionCount
            if !directInFlight {
                directEnabled = host.directConfig.enabled
            }
            directPort = host.directConfig.port
            directToken = host.directConfig.token
            directHasPassword = host.directConfig.hasPassword
            directTLS = host.directConfig.hasTLS
            directPublicHost = host.directConfig.publicHost
            directError = host.directError
            updateSnapshot = host.updateSnapshot
            let ifaces = DirectNetwork.interfaces()
            directInterfaces = ifaces
            let allAddrs = (directPublicHost.isEmpty ? [] : [directPublicHost]) + ifaces.map(\.address)
            if !allAddrs.contains(selectedDirectAddress) {
                selectedDirectAddress = allAddrs.first ?? ""
            }
        }
    }

    private var refreshInFlight = false

    func refreshPeers(background: Bool = false) async {
        guard !refreshInFlight else { return }
        refreshInFlight = true
        if !background && peers.isEmpty {
            discovering = true
        }
        defer {
            refreshInFlight = false
            discovering = false
        }
        let onPartial: (@Sendable ([DesktopPeer]) -> Void)?
        if peers.isEmpty {
            onPartial = { [weak self] partial in
                _ = Task { @MainActor [weak self] in
                    guard let self, self.refreshInFlight, partial.count > self.peers.count else { return }
                    self.peers = partial
                    self.onPeersUpdated(partial)
                }
            }
        } else {
            onPartial = nil
        }
        let found = await PeerDiscovery.discover(selfName: deviceName, onPartial: onPartial)
        peers = found
        onPeersUpdated(found)
    }

    func setDirectEnabled(_ enabled: Bool) {
        directEnabled = enabled
        desiredDirectEnabled = enabled
        guard !directInFlight else { return }
        directInFlight = true
        Task { [weak self] in
            guard let self else { return }
            defer {
                self.directInFlight = false
                self.refreshLocal()
            }
            while let target = self.desiredDirectEnabled {
                self.desiredDirectEnabled = nil
                do {
                    _ = try await self.host.updateDirect(enabled: target)
                    self.performBatch {
                        self.directPort = self.host.directConfig.port
                        self.directToken = self.host.directConfig.token
                        self.directTLS = self.host.directConfig.hasTLS
                        self.directPublicHost = self.host.directConfig.publicHost
                        self.directError = self.host.directError
                    }
                } catch {
                    NSLog("HyperDesk Network: %@", error.localizedDescription)
                    self.directError = error.localizedDescription
                }
            }
        }
    }

    func rotateDirectToken() {
        Task { [weak self] in
            guard let self else { return }
            do {
                _ = try await self.host.updateDirect(rotateToken: true)
            } catch {
                NSLog("HyperDesk Network: %@", error.localizedDescription)
            }
            self.refreshLocal()
        }
    }

    func setDirectPort(_ port: UInt16) async -> String? {
        do {
            _ = try await host.updateDirect(port: port)
            refreshLocal()
            return nil
        } catch {
            refreshLocal()
            return error.localizedDescription
        }
    }

    func setDirectPassword(_ password: String) async -> String? {
        do {
            _ = try await host.updateDirect(password: password)
            refreshLocal()
            return nil
        } catch {
            refreshLocal()
            return error.localizedDescription
        }
    }

    func clearDirectPassword() async -> String? {
        do {
            _ = try await host.updateDirect(clearPassword: true)
            refreshLocal()
            return nil
        } catch {
            refreshLocal()
            return error.localizedDescription
        }
    }

    func copyDirectURL() {
        guard let url = makeState().directShareURL else { return }
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString(url, forType: .string)
        directCopied = true
        directCopyResetTask?.cancel()
        directCopyResetTask = Task { @MainActor [weak self] in
            try? await Task.sleep(for: .seconds(1.6))
            guard !Task.isCancelled, let self else { return }
            self.directCopied = false
        }
    }

    func copyPeerURL(_ peer: DesktopPeer) {
        guard let url = peer.url else { return }
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString(url.absoluteString, forType: .string)
        copiedPeerID = peer.id
        peerCopyResetTask?.cancel()
        peerCopyResetTask = Task { @MainActor [weak self] in
            try? await Task.sleep(nanoseconds: 1_500_000_000)
            guard !Task.isCancelled, let self else { return }
            self.copiedPeerID = nil
        }
    }

    func copyTroubleshootingForAI(_ target: HubState.AICopyTarget) {
        let err = directError ?? "Unknown error"
        let status = "enabled=\(directEnabled), port=\(directPort), tls=\(directTLS), interfaces=\(directInterfaces.count)"
        AITroubleshoot.copyPrompt(context: "HyperDesk LAN/VPN host (port \(directPort))", error: err, status: status)
        aiCopiedTarget = target
        aiCopyResetTask?.cancel()
        aiCopyResetTask = Task { @MainActor [weak self] in
            try? await Task.sleep(nanoseconds: 2_000_000_000)
            guard !Task.isCancelled, let self else { return }
            if self.aiCopiedTarget == target {
                self.aiCopiedTarget = nil
            }
        }
    }

    func requestPermission(_ kind: String) {
        _ = PlatformPermissions.request(kind)
        refreshLocal()
    }

    func setLaunchAtLogin(_ enabled: Bool) {
        Task { [weak self] in
            guard let self else { return }
            do {
                if enabled { try SMAppService.mainApp.register() }
                else { try await SMAppService.mainApp.unregister() }
            } catch {
                NSLog("HyperDesk login item: %@", error.localizedDescription)
            }
            self.refreshLocal()
        }
    }

    func checkForUpdates() {
        Task { [weak self] in
            guard let self else { return }
            let snap = await self.host.updater.checkForUpdates(userInitiated: true)
            self.host.updateSnapshot = snap
            self.updateSnapshot = snap
        }
    }

    func installUpdate() {
        Task { [weak self] in
            guard let self else { return }
            let snap = await self.host.updater.startInstall()
            self.host.updateSnapshot = snap
            self.updateSnapshot = snap
        }
    }

    func setLockScreenAccess(_ enabled: Bool) {
        Task { [weak self] in
            guard let self else { return }
            do {
                try PrivilegedDaemonService.setEnabled(enabled)
            } catch {
                NSLog("HyperDesk daemon: %@", error.localizedDescription)
            }
            self.refreshLocal()
        }
    }

    func connect(to peer: DesktopPeer) {
        guard !connectingPeerIDs.contains(peer.id) else { return }
        Task { [weak self] in
            await self?.onOpenPeer(peer)
        }
    }

    private var wakeFeedbackTasks: [String: Task<Void, Never>] = [:]

    func wake(peer: DesktopPeer) {
        guard !peer.available, !peer.lan.isEmpty, !wakingPeerIDs.contains(peer.id) else { return }
        let peerID = peer.id
        let targetLANs = peer.lan
        let localName = deviceName
        wakingPeerIDs.append(peerID)
        peerWakeFeedback[peerID] = nil
        wakeFeedbackTasks[peerID]?.cancel()
        Task { [weak self] in
            guard let self else { return }
            defer { self.wakingPeerIDs.removeAll { $0 == peerID } }
            do {
                let result = try WakeOnLAN.wakeInterfaces(
                    targetLANs,
                    localDeviceName: localName
                )
                let msg = AppLanguage.shared.t("devices.wakeSentVia", ["host": result.via])
                self.peerWakeFeedback[peerID] = WakeFeedback(message: msg, isError: false)
                self.wakeFeedbackTasks[peerID] = Task { [weak self] in
                    try? await Task.sleep(for: .seconds(4))
                    guard !Task.isCancelled, let self else { return }
                    self.peerWakeFeedback[peerID] = nil
                    await self.refreshPeers(background: true)
                }
            } catch {
                let raw = error.localizedDescription
                let msg = AppLanguage.shared.t("devices.wakeFailed")
                self.peerWakeFeedback[peerID] = WakeFeedback(
                    message: msg,
                    isError: true,
                    detail: raw.isEmpty ? nil : raw
                )
                self.wakeFeedbackTasks[peerID] = Task { [weak self] in
                    try? await Task.sleep(for: .seconds(5))
                    guard !Task.isCancelled, let self else { return }
                    self.peerWakeFeedback[peerID] = nil
                }
            }
        }
    }
}
