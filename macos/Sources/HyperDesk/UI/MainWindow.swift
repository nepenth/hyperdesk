import AppKit

// MARK: - HubViewController

@MainActor
final class HubViewController: NSViewController {
    let model: HubViewModel
    private let onDesiredHeight: ((CGFloat) -> Void)?

    let rootView = ThemedView(
        frame: NSRect(x: 0, y: 0, width: HubTheme.windowWidth, height: HubTheme.initialHeight),
        translatesMask: true,
        style: .windowBackground
    )

    // Titlebar controls
    private let titleIconView: NSImageView = {
        let iv = NSImageView()
        iv.translatesAutoresizingMaskIntoConstraints = false
        iv.imageScaling = .scaleProportionallyUpOrDown
        if let icnsURL = Bundle.main.url(forResource: "HyperDesk", withExtension: "icns"),
           let img = NSImage(contentsOf: icnsURL) {
            iv.image = img
        } else {
            iv.image = NSApp?.applicationIconImage
        }
        iv.pinSize(width: 18, height: 18)
        iv.setContentHuggingPriority(.required, for: .horizontal)
        iv.setContentCompressionResistancePriority(.required, for: .horizontal)
        return iv
    }()
    private let titleLabel = HubTheme.makeLabel("HyperDesk", size: 13, weight: .semibold)
    private let tlsPill = ThemedView(pill: true, style: .fill(HubTheme.portalCyan, lightAlpha: 0.14, darkAlpha: 0.18))
    private let tlsLabel = HubTheme.makeLabel("HTTPS", size: 10, weight: .semibold, color: HubTheme.portalCyan)
    private let statusPill = ThemedView(pill: true)
    private let statusDot = HubTheme.makeDot(size: 7, color: HubTheme.portalReady)
    let statusLabel = HubTheme.makeLabel("", size: 12, weight: .semibold)

    // Scroll & body
    private let scrollView = NSScrollView()
    private let documentView = ThemedView(flipped: true)
    private let bodyStack = HubTheme.makeStack(orientation: .vertical, alignment: .width, spacing: 18)

    // Share section
    private let shareTitleLabel = HubTheme.makeLabel("", size: 12, weight: .semibold, color: .secondaryLabelColor)
    var permissionsBanner: PermissionsBanner!
    let shareCard = HubTheme.makeCard(cornerRadius: 14, hasShadow: true)
    let directCard = DirectShareCard()

    // Devices section
    private let devicesTitleLabel = HubTheme.makeLabel("", size: 12, weight: .semibold, color: .secondaryLabelColor)
    private let devicesSpinner = NSProgressIndicator()
    let emptyCard = HubTheme.makeCard(cornerRadius: 14, hasShadow: false)
    private let emptyIconView = NSImageView()
    private let emptyTitleLabel = HubTheme.makeLabel("", size: 14, weight: .semibold, singleLine: true)
    private let emptySubtitleLabel = HubTheme.makeLabel("", size: 12.5, color: .secondaryLabelColor, singleLine: false)
    let peersCard = HubTheme.makeCard(cornerRadius: 14, hasShadow: true)
    private let peersStack = HubTheme.makeStack(orientation: .vertical, alignment: .width, spacing: 0)

    // Footer
    private let footerBar = ThemedView(style: .footerBar)
    private let versionLabel = HubTheme.makeLabel("", size: 12, weight: .medium, monospaced: true, color: .secondaryLabelColor)
    private let updateButton = ModernButton(variant: .primary, compact: true)
    private let displayErrorLabel = HubTheme.makeLabel("", size: 12, color: .systemRed)
    private let remoteUnlockCheckbox = NSButton(checkboxWithTitle: "", target: nil, action: nil)
    private let launchAtLoginCheckbox = NSButton(checkboxWithTitle: "", target: nil, action: nil)

    private var observers: [NSObjectProtocol] = []
    private var peerRowsByID: [String: PeerRow] = [:]
    private var renderedPeerIDs: [String] = []
    private var renderedState: HubState?

    init(model: HubViewModel, onDesiredHeight: ((CGFloat) -> Void)? = nil) {
        self.model = model
        self.onDesiredHeight = onDesiredHeight
        super.init(nibName: nil, bundle: nil)
    }

    required convenience init?(coder: NSCoder) { fatalError() }

    deinit {
        for observer in observers {
            NotificationCenter.default.removeObserver(observer)
        }
    }

    override func loadView() {
        self.view = rootView
    }

    override func viewDidLoad() {
        super.viewDidLoad()
        buildHierarchy()
        bindCallbacks()
        render(model.makeState(), force: true)
    }

    private func buildHierarchy() {
        rootView.onRefreshShortcut = { [weak self] in
            guard let self else { return }
            Task { await self.model.refreshPeers() }
        }

        // 1. Titlebar (44 pt total: 6 pt top padding + 36 pt bar)
        let titlebarContainer = NSView()
        titlebarContainer.translatesAutoresizingMaskIntoConstraints = false
        let titlebarBar = NSView()
        titlebarBar.translatesAutoresizingMaskIntoConstraints = false
        titlebarContainer.addSubview(titlebarBar)
        rootView.addSubview(titlebarContainer)

        titleLabel.setContentHuggingPriority(.required, for: .horizontal)
        tlsLabel.setContentHuggingPriority(.required, for: .horizontal)
        tlsPill.addSubview(tlsLabel)
        tlsLabel.pinEdges(to: tlsPill, horizontal: 6, vertical: 2)
        tlsPill.isHidden = true

        let titleStack = HubTheme.makeStack([titleIconView, titleLabel, tlsPill], orientation: .horizontal, alignment: .centerY, spacing: 6)
        titleStack.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)

        // Status pill
        let statusStack = HubTheme.makeStack([statusDot, statusLabel], orientation: .horizontal, alignment: .centerY, spacing: 6)
        statusPill.addSubview(statusStack)
        statusStack.pinEdges(to: statusPill, horizontal: 10, vertical: 5)

        titlebarBar.addSubview(titleStack)
        titlebarBar.addSubview(statusPill)

        let statusLeading = statusPill.leadingAnchor.constraint(greaterThanOrEqualTo: titleStack.trailingAnchor, constant: 8)
        statusLeading.priority = NSLayoutConstraint.Priority(499)

        NSLayoutConstraint.activate([
            titlebarContainer.topAnchor.constraint(equalTo: rootView.topAnchor),
            titlebarContainer.leadingAnchor.constraint(equalTo: rootView.leadingAnchor),
            titlebarContainer.trailingAnchor.constraint(equalTo: rootView.trailingAnchor),
            titlebarContainer.heightAnchor.constraint(equalToConstant: HubTheme.titlebarHeight),

            titlebarBar.topAnchor.constraint(equalTo: titlebarContainer.topAnchor, constant: 6),
            titlebarBar.leadingAnchor.constraint(equalTo: titlebarContainer.leadingAnchor),
            titlebarBar.trailingAnchor.constraint(equalTo: titlebarContainer.trailingAnchor),
            titlebarBar.heightAnchor.constraint(equalToConstant: 36),

            titleStack.centerXAnchor.constraint(equalTo: titlebarBar.centerXAnchor),
            titleStack.centerYAnchor.constraint(equalTo: titlebarBar.centerYAnchor),

            statusLeading,
            statusPill.trailingAnchor.constraint(equalTo: titlebarBar.trailingAnchor, constant: -13),
            statusPill.centerYAnchor.constraint(equalTo: titlebarBar.centerYAnchor)
        ])

        // 2. ScrollView & Body
        scrollView.translatesAutoresizingMaskIntoConstraints = false
        scrollView.drawsBackground = false
        scrollView.hasVerticalScroller = true
        scrollView.hasHorizontalScroller = false
        scrollView.autohidesScrollers = true
        scrollView.borderType = .noBorder
        scrollView.scrollerStyle = .overlay
        rootView.addSubview(scrollView)

        scrollView.documentView = documentView
        documentView.addSubview(bodyStack)
        documentView.widthAnchor.constraint(equalTo: scrollView.contentView.widthAnchor).isActive = true
        bodyStack.pinEdges(to: documentView, top: 10, leading: 18, bottom: 18, trailing: 18)

        // Share section
        permissionsBanner = PermissionsBanner { [weak self] kind in self?.model.requestPermission(kind) }
        shareCard.addSubview(directCard.view)
        directCard.view.pinEdges(to: shareCard, inset: 16)

        let shareSection = HubTheme.makeStack([shareTitleLabel, permissionsBanner.view, shareCard], orientation: .vertical, alignment: .width, spacing: 9)
        bodyStack.addArrangedSubview(shareSection)

        // Devices section
        devicesSpinner.style = .spinning
        devicesSpinner.controlSize = .mini
        devicesSpinner.translatesAutoresizingMaskIntoConstraints = false
        devicesSpinner.isHidden = true
        devicesTitleLabel.setContentHuggingPriority(.required, for: .horizontal)

        let devicesHeader = HubTheme.makeStack([devicesTitleLabel, devicesSpinner, HubTheme.makeSpacer(priority: .init(1))], orientation: .horizontal, alignment: .centerY, spacing: 6)

        emptyIconView.translatesAutoresizingMaskIntoConstraints = false
        emptyIconView.contentTintColor = .secondaryLabelColor
        emptyIconView.setContentHuggingPriority(.required, for: .horizontal)
        emptyIconView.setContentCompressionResistancePriority(.required, for: .horizontal)
        emptySubtitleLabel.preferredMaxLayoutWidth = 380
        let emptyTextStack = HubTheme.makeStack([emptyTitleLabel, emptySubtitleLabel], orientation: .vertical, alignment: .leading, spacing: 4)
        emptyTextStack.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)
        let emptyRow = HubTheme.makeStack([emptyIconView, emptyTextStack], orientation: .horizontal, alignment: .centerY, spacing: 14)
        emptyCard.addSubview(emptyRow)
        emptyRow.pinEdges(to: emptyCard, inset: 16)

        peersCard.addSubview(peersStack)
        peersStack.pinEdges(to: peersCard)

        let devicesSection = HubTheme.makeStack([devicesHeader, emptyCard, peersCard], orientation: .vertical, alignment: .width, spacing: 9)
        bodyStack.addArrangedSubview(devicesSection)

        // 3. Footer Divider & Footer Bar
        let footerDivider = HubTheme.makeDivider(alpha: 0.5)
        rootView.addSubview(footerDivider)
        rootView.addSubview(footerBar)

        versionLabel.setContentHuggingPriority(.required, for: .horizontal)
        versionLabel.setContentCompressionResistancePriority(.required, for: .horizontal)
        displayErrorLabel.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)

        for (cb, action) in [(remoteUnlockCheckbox, #selector(toggleRemoteUnlock(_:))), (launchAtLoginCheckbox, #selector(toggleLaunchAtLogin(_:)))] {
            cb.target = self
            cb.action = action
            cb.translatesAutoresizingMaskIntoConstraints = false
            cb.setContentHuggingPriority(.required, for: .horizontal)
        }

        updateButton.isHidden = true
        updateButton.onClick = { [weak self] in self?.model.installUpdate() }

        let footerStack = HubTheme.makeStack([
            versionLabel,
            updateButton,
            displayErrorLabel,
            HubTheme.makeSpacer(),
            remoteUnlockCheckbox,
            launchAtLoginCheckbox
        ], orientation: .horizontal, alignment: .centerY, spacing: 10)
        footerBar.addSubview(footerStack)
        footerStack.pinEdges(to: footerBar, horizontal: 18, vertical: 12)

        let rootWidth = rootView.widthAnchor.constraint(equalToConstant: HubTheme.windowWidth)
        rootWidth.priority = NSLayoutConstraint.Priority(999)

        NSLayoutConstraint.activate([
            rootWidth,
            scrollView.topAnchor.constraint(equalTo: titlebarContainer.bottomAnchor),
            scrollView.leadingAnchor.constraint(equalTo: rootView.leadingAnchor),
            scrollView.trailingAnchor.constraint(equalTo: rootView.trailingAnchor),
            scrollView.bottomAnchor.constraint(equalTo: footerDivider.topAnchor),

            footerDivider.leadingAnchor.constraint(equalTo: rootView.leadingAnchor),
            footerDivider.trailingAnchor.constraint(equalTo: rootView.trailingAnchor),
            footerDivider.bottomAnchor.constraint(equalTo: footerBar.topAnchor),

            footerBar.leadingAnchor.constraint(equalTo: rootView.leadingAnchor),
            footerBar.trailingAnchor.constraint(equalTo: rootView.trailingAnchor),
            footerBar.bottomAnchor.constraint(equalTo: rootView.bottomAnchor)
        ])
    }

    private func bindCallbacks() {
        directCard.onToggleEnabled = { [weak self] in self?.model.setDirectEnabled($0) }
        directCard.onSelectAddress = { [weak self] in self?.model.selectedDirectAddress = $0 }
        directCard.onCopyLink = { [weak self] in self?.model.copyDirectURL() }
        directCard.onRotateToken = { [weak self] in self?.model.rotateDirectToken() }
        directCard.onCopyErrorForAI = { [weak self] in self?.model.copyTroubleshootingForAI(.direct) }
        directCard.onSetPort = { [weak self] port in
            guard let self else { return nil }
            return await self.model.setDirectPort(port)
        }
        directCard.onSetPassword = { [weak self] password in
            guard let self else { return nil }
            return await self.model.setDirectPassword(password)
        }
        directCard.onClearPassword = { [weak self] in
            guard let self else { return nil }
            return await self.model.clearDirectPassword()
        }

        model.onChange = { [weak self] state in self?.render(state) }

        let langObs = NotificationCenter.default.addObserver(forName: AppLanguage.didChangeNotification, object: nil, queue: .main) { [weak self] _ in
            Task { @MainActor [weak self] in
                guard let self else { return }
                self.render(self.model.makeState())
            }
        }
        observers = [langObs]
    }

    func render(_ state: HubState, force: Bool = false) {
        guard force || state != renderedState else { return }
        renderedState = state

        let lang = AppLanguage.shared
        let permissionsReady = state.screenRecording && state.accessibility

        // Titlebar status & TLS badge
        let online = state.directEnabled && state.directError == nil
        tlsPill.isHidden = !(online && state.directTLS)
        let ready = online && permissionsReady
        statusLabel.stringValue = !online
            ? lang.t("status.offline")
            : (!permissionsReady
                ? lang.t("status.setupNeeded")
                : (state.connections > 0
                    ? lang.t("status.connected", ["count": "\(state.connections)"])
                    : lang.t("status.ready")))
        let statusColor: NSColor = ready ? HubTheme.portalReady : .systemOrange
        statusLabel.textColor = ready ? NSColor.labelColor.withAlphaComponent(0.82) : .systemOrange
        statusDot.style = .fill(statusColor)
        statusPill.style = .fill(statusColor, lightAlpha: 0.12, darkAlpha: 0.15)

        // Share section
        shareTitleLabel.stringValue = lang.t("share.title")
        permissionsBanner.view.isHidden = permissionsReady
        shareCard.isHidden = !permissionsReady
        if !permissionsReady {
            directCard.closePortPopover()
            permissionsBanner.update(state: state, lang: lang)
        } else {
            directCard.update(state: state, lang: lang)
        }

        // Devices section
        devicesTitleLabel.stringValue = lang.t("devices.title")
        let showSpinner = state.discovering && state.peers.isEmpty
        devicesSpinner.isHidden = !showSpinner
        if showSpinner { devicesSpinner.startAnimation(nil) } else { devicesSpinner.stopAnimation(nil) }

        if state.peers.isEmpty {
            emptyCard.isHidden = false
            peersCard.isHidden = true
            clearPeerRowsIfNeeded()
            emptyIconView.image = HubTheme.symbolImage("laptopcomputer.and.iphone", size: 22, weight: .regular)
            emptyTitleLabel.stringValue = state.discovering ? lang.t("devices.looking") : lang.t("devices.emptyTitle")
            emptySubtitleLabel.stringValue = lang.t("devices.emptySub")
        } else {
            emptyCard.isHidden = true
            peersCard.isHidden = false
            syncPeerRows(state: state, lang: lang)
        }

        // Footer
        versionLabel.stringValue = "v\(state.appVersion)"
        let upd = state.updateSnapshot
        if let avail = upd.available, upd.state == .available || upd.state == .error {
            updateButton.isHidden = false
            updateButton.isEnabled = true
            updateButton.isLoading = false
            updateButton.configure(title: "Update v\(avail)", leadingSymbol: "arrow.down.circle")
            updateButton.toolTip = upd.error ?? upd.notes ?? "Install HyperDesk v\(avail)"
        } else if upd.state == .downloading || upd.state == .verifying || upd.state == .installing {
            updateButton.isHidden = false
            updateButton.isEnabled = false
            updateButton.isLoading = true
            let label = upd.state == .installing ? "Installing…" : "Updating…"
            updateButton.configure(title: label)
            updateButton.toolTip = label
        } else {
            updateButton.isHidden = true
            updateButton.isLoading = false
        }
        displayErrorLabel.stringValue = state.displayError ?? ""
        displayErrorLabel.isHidden = (state.displayError == nil)

        let checkboxAttrs: [NSAttributedString.Key: Any] = [
            .font: NSFont.systemFont(ofSize: 12.5),
            .foregroundColor: NSColor.secondaryLabelColor
        ]
        remoteUnlockCheckbox.attributedTitle = NSAttributedString(string: lang.t("footer.remoteUnlock"), attributes: checkboxAttrs)
        remoteUnlockCheckbox.state = state.lockScreenAccess ? .on : .off
        remoteUnlockCheckbox.toolTip = lang.t("footer.remoteUnlockHelp")

        launchAtLoginCheckbox.attributedTitle = NSAttributedString(string: lang.t("footer.launchAtLogin"), attributes: checkboxAttrs)
        launchAtLoginCheckbox.state = state.launchAtLogin ? .on : .off

        notifyDesiredHeight()
    }

    private func removeAllPeerStackSubviews() {
        for view in peersStack.arrangedSubviews {
            peersStack.removeArrangedSubview(view)
            view.removeFromSuperview()
        }
    }

    private func clearPeerRowsIfNeeded() {
        guard !renderedPeerIDs.isEmpty else { return }
        removeAllPeerStackSubviews()
        peerRowsByID.removeAll()
        renderedPeerIDs.removeAll()
    }

    private func syncPeerRows(state: HubState, lang: AppLanguage) {
        let newIDs = state.peers.map(\.id)

        if newIDs != renderedPeerIDs {
            for id in Array(peerRowsByID.keys) where !newIDs.contains(id) {
                peerRowsByID.removeValue(forKey: id)
            }
            removeAllPeerStackSubviews()

            for (index, peer) in state.peers.enumerated() {
                if index > 0 {
                    peersStack.addArrangedSubview(HubTheme.makeDivider(alpha: 0.45, leadingInset: 62))
                }
                let row: PeerRow
                if let existing = peerRowsByID[peer.id] {
                    row = existing
                } else {
                    let created = PeerRow(
                        peer: peer,
                        incoming: state.incomingPeerIDs.contains(peer.id),
                        isConnecting: state.connectingPeerIDs.contains(peer.id),
                        isWaking: state.wakingPeerIDs.contains(peer.id),
                        wakeFeedback: state.peerWakeFeedback[peer.id],
                        copiedURL: state.copiedPeerID == peer.id,
                        onConnect: { [weak self] targetPeer in self?.model.connect(to: targetPeer) },
                        onWake: { [weak self] targetPeer in self?.model.wake(peer: targetPeer) },
                        onCopyURL: { [weak self] targetPeer in self?.model.copyPeerURL(targetPeer) }
                    )
                    peerRowsByID[peer.id] = created
                    row = created
                }
                peersStack.addArrangedSubview(row.view)
            }
            renderedPeerIDs = newIDs
        }

        for peer in state.peers {
            peerRowsByID[peer.id]?.update(
                peer: peer,
                incoming: state.incomingPeerIDs.contains(peer.id),
                isConnecting: state.connectingPeerIDs.contains(peer.id),
                isWaking: state.wakingPeerIDs.contains(peer.id),
                wakeFeedback: state.peerWakeFeedback[peer.id],
                copiedURL: state.copiedPeerID == peer.id,
                lang: lang
            )
        }
    }

    func naturalContentHeight() -> CGFloat {
        rootView.layoutSubtreeIfNeeded()
        documentView.layoutSubtreeIfNeeded()
        let scrollContentHeight = documentView.fittingSize.height
        let footerHeight = max(44, footerBar.fittingSize.height + 1)
        return scrollContentHeight + HubTheme.titlebarHeight + footerHeight
    }

    private func notifyDesiredHeight() {
        let desired = naturalContentHeight()
        if desired > 0 {
            onDesiredHeight?(desired)
        }
    }

    @objc private func toggleRemoteUnlock(_ sender: NSButton) {
        let desired = sender.state == .on
        render(model.makeState(), force: true)
        model.setLockScreenAccess(desired)
    }

    @objc private func toggleLaunchAtLogin(_ sender: NSButton) {
        let desired = sender.state == .on
        render(model.makeState(), force: true)
        model.setLaunchAtLogin(desired)
    }
}
