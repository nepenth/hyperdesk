import AppKit
import QuartzCore

// MARK: - Core Reusable AppKit Views

/// Single appearance-reactive NSView covering cards, dividers, dots, pills, flipped containers, and root view.
final class ThemedView: NSView {
    enum Style {
        case none
        case windowBackground
        case fill(NSColor, lightAlpha: CGFloat, darkAlpha: CGFloat)
        case card(hasShadow: Bool)
        case warningBanner
        case footerBar

        static func fill(_ color: NSColor, alpha: CGFloat = 1) -> Style {
            .fill(color, lightAlpha: alpha, darkAlpha: alpha)
        }
    }

    var isFlippedView = false
    var isPill = false
    var onRefreshShortcut: (() -> Void)?
    var style: Style {
        didSet { refreshAppearance() }
    }
    var onAppearance: ((ThemedView, Bool) -> Void)? {
        didSet { refreshAppearance() }
    }

    override var isFlipped: Bool { isFlippedView }

    init(
        frame: NSRect = .zero,
        flipped: Bool = false,
        pill: Bool = false,
        translatesMask: Bool = false,
        style: Style = .none,
        onAppearance: ((ThemedView, Bool) -> Void)? = nil
    ) {
        self.isFlippedView = flipped
        self.isPill = pill
        self.style = style
        self.onAppearance = onAppearance
        super.init(frame: frame)
        wantsLayer = true
        translatesAutoresizingMaskIntoConstraints = translatesMask
        refreshAppearance()
    }

    required convenience init?(coder: NSCoder) { fatalError() }

    override func layout() {
        super.layout()
        if isPill {
            layer?.cornerRadius = bounds.height / 2
        }
    }

    override func performKeyEquivalent(with event: NSEvent) -> Bool {
        if let onRefreshShortcut,
           event.modifierFlags.intersection(.deviceIndependentFlagsMask) == .command,
           event.charactersIgnoringModifiers?.lowercased() == "r" {
            onRefreshShortcut()
            return true
        }
        return super.performKeyEquivalent(with: event)
    }

    override func viewDidChangeEffectiveAppearance() {
        super.viewDidChangeEffectiveAppearance()
        refreshAppearance()
    }

    func refreshAppearance() {
        if case .none = style, onAppearance == nil { return }
        let dark = HubTheme.isDark(effectiveAppearance)
        effectiveAppearance.performAsCurrentDrawingAppearance {
            if let layer {
                switch style {
                case .none:
                    break
                case .windowBackground:
                    layer.backgroundColor = (dark ? HubTheme.darkWindowBg : HubTheme.lightWindowBg).cgColor
                case .fill(let color, let lightAlpha, let darkAlpha):
                    let alpha = dark ? darkAlpha : lightAlpha
                    layer.backgroundColor = (alpha < 1 ? color.withAlphaComponent(alpha) : color).cgColor
                case .card(let hasShadow):
                    layer.backgroundColor = (dark ? HubTheme.darkCardBg : NSColor.controlBackgroundColor).cgColor
                    layer.borderColor = (dark ? HubTheme.darkCardBorder : HubTheme.lightCardBorder).cgColor
                    if hasShadow {
                        layer.shadowColor = (dark
                            ? NSColor(srgbRed: 0.01, green: 0.02, blue: 0.07, alpha: 0.52)
                            : NSColor.black.withAlphaComponent(0.05)).cgColor
                    }
                case .warningBanner:
                    layer.backgroundColor = NSColor.systemOrange.withAlphaComponent(dark ? 0.10 : 0.065).cgColor
                    layer.borderColor = NSColor.systemOrange.withAlphaComponent(0.24).cgColor
                    layer.shadowOpacity = 0
                case .footerBar:
                    layer.backgroundColor = (dark ? HubTheme.darkFooterBg : HubTheme.lightWindowBg).cgColor
                }
            }
            onAppearance?(self, dark)
        }
    }
}

/// Lightweight custom-drawn NSView for vector indicators (signal bars, progress ring).
final class CustomDrawView: NSView {
    enum Content {
        case signalBars(active: Int, isRelayed: Bool)
        case progressRing(Double)
    }

    var content: Content {
        didSet { needsDisplay = true }
    }

    init(width: CGFloat, height: CGFloat, content: Content) {
        self.content = content
        super.init(frame: .zero)
        translatesAutoresizingMaskIntoConstraints = false
        pinSize(width: width, height: height)
    }

    required convenience init?(coder: NSCoder) { fatalError() }

    override func draw(_ dirtyRect: NSRect) {
        switch content {
        case .signalBars(let active, let isRelayed):
            let activeColor: NSColor = isRelayed ? .systemOrange : HubTheme.portalReady
            let inactiveColor = NSColor.labelColor.withAlphaComponent(0.18)
            for idx in 0..<3 {
                let rect = NSRect(x: CGFloat(idx) * 4.0, y: 0, width: 2.5, height: CGFloat(4 + idx * 3))
                (idx < active ? activeColor : inactiveColor).setFill()
                NSBezierPath(roundedRect: rect, xRadius: 1, yRadius: 1).fill()
            }
        case .progressRing(let progress):
            let center = CGPoint(x: bounds.midX, y: bounds.midY)
            let radius: CGFloat = 6.5

            let track = NSBezierPath()
            track.appendArc(withCenter: center, radius: radius, startAngle: 0, endAngle: 360)
            track.lineWidth = 2
            NSColor.labelColor.withAlphaComponent(0.14).setStroke()
            track.stroke()

            let clamped = CGFloat(min(1.0, max(0.04, progress)))
            let arc = NSBezierPath()
            arc.appendArc(withCenter: center, radius: radius, startAngle: 90, endAngle: 90 - clamped * 360, clockwise: true)
            arc.lineWidth = 2
            arc.lineCapStyle = .round
            HubTheme.portalAccent(dark: HubTheme.isDark(effectiveAppearance)).setStroke()
            arc.stroke()
        }
    }

    override func viewDidChangeEffectiveAppearance() {
        super.viewDidChangeEffectiveAppearance()
        needsDisplay = true
    }
}

/// Value-type wrapper combining a themed rounded square and a centered SF Symbol.
@MainActor
struct IconBadge {
    enum Tone {
        case accent, muted, warning, warningStrong, success

        func tint(dark: Bool) -> NSColor {
            switch self {
            case .accent: HubTheme.portalAccent(dark: dark)
            case .muted: .secondaryLabelColor
            case .warning, .warningStrong: .systemOrange
            case .success: HubTheme.successGreen
            }
        }

        var bgLightAlpha: CGFloat {
            switch self {
            case .accent: 0.12
            case .muted: 0.10
            case .warning, .success: 0.11
            case .warningStrong: 0.14
            }
        }

        var bgDarkAlpha: CGFloat {
            switch self {
            case .accent: 0.16
            case .muted: 0.10
            case .warning, .success: 0.18
            case .warningStrong: 0.22
            }
        }
    }

    let view: ThemedView
    private let imageView = NSImageView()
    private let symbolSize: CGFloat
    private let symbolWeight: NSFont.Weight

    init(
        size: CGFloat,
        cornerRadius: CGFloat,
        symbol: String,
        symbolSize: CGFloat,
        symbolWeight: NSFont.Weight = .medium,
        tone: Tone
    ) {
        self.symbolSize = symbolSize
        self.symbolWeight = symbolWeight
        self.view = ThemedView()
        view.layer?.cornerRadius = cornerRadius
        view.layer?.cornerCurve = .continuous
        view.pinSize(width: size, height: size)

        imageView.translatesAutoresizingMaskIntoConstraints = false
        imageView.imageScaling = .scaleProportionallyDown
        view.addSubview(imageView)
        imageView.pinCenter(in: view)

        configure(symbol: symbol, tone: tone)
    }

    func configure(symbol: String, tone: Tone) {
        imageView.image = HubTheme.symbolImage(symbol, size: symbolSize, weight: symbolWeight)
        let img = imageView
        view.style = .none
        view.onAppearance = { container, dark in
            let tint = tone.tint(dark: dark)
            img.contentTintColor = tint
            let alpha = dark ? tone.bgDarkAlpha : tone.bgLightAlpha
            container.layer?.backgroundColor = tint.withAlphaComponent(alpha).cgColor
            container.layer?.borderWidth = (dark && tone == .accent) ? 1 : 0
            container.layer?.borderColor = (dark && tone == .accent)
                ? tint.withAlphaComponent(0.24).cgColor
                : nil
        }
    }
}

// MARK: - HubActionControl & ModernButton

/// Accessible, keyboard-focusable control used for all custom clickable controls in the Hub.
class HubActionControl: NSControl {
    var onClick: (() -> Void)?
    var customAccessibilityRole: NSAccessibility.Role = .button
    var customAccessibilityLabel: String?
    var customAccessibilityValue: Any?
    var focusRingCornerRadius: CGFloat = 8
    var isPill = false
    var pointingHandCursor = false
    var tracksHover = false
    var hoverFill: (color: NSColor, restAlpha: CGFloat, hoverAlpha: CGFloat)? {
        didSet { refreshAppearance() }
    }
    weak var hoverLabel: NSTextField?
    var onAppearance: ((HubActionControl, Bool, Bool) -> Void)? {
        didSet { refreshAppearance() }
    }

    private(set) var isHovering = false
    private var hoverTrackingArea: NSTrackingArea?

    override var acceptsFirstResponder: Bool { isEnabled }

    override var canBecomeKeyView: Bool {
        isEnabled && !isHiddenOrHasHiddenAncestor
    }

    override var focusRingMaskBounds: NSRect { bounds }

    override func layout() {
        super.layout()
        if isPill {
            let radius = bounds.height / 2
            layer?.cornerRadius = radius
            focusRingCornerRadius = radius
        }
    }

    override func resetCursorRects() {
        if pointingHandCursor {
            addCursorRect(bounds, cursor: .pointingHand)
        }
    }

    override func updateTrackingAreas() {
        super.updateTrackingAreas()
        guard tracksHover else { return }
        if let hoverTrackingArea { removeTrackingArea(hoverTrackingArea) }
        let area = NSTrackingArea(
            rect: bounds,
            options: [.mouseEnteredAndExited, .activeInKeyWindow, .inVisibleRect],
            owner: self,
            userInfo: nil
        )
        addTrackingArea(area)
        hoverTrackingArea = area
    }

    override func mouseEntered(with event: NSEvent) {
        guard tracksHover else { return }
        if !isHovering {
            isHovering = true
            refreshAppearance()
        }
    }

    override func mouseExited(with event: NSEvent) {
        guard tracksHover else { return }
        if isHovering {
            isHovering = false
            refreshAppearance()
        }
    }

    override func mouseDown(with event: NSEvent) {
        guard isEnabled else { return }
        performPrimaryAction()
    }

    override func viewDidChangeEffectiveAppearance() {
        super.viewDidChangeEffectiveAppearance()
        refreshAppearance()
    }

    func refreshAppearance() {
        if let hoverLabel {
            hoverLabel.textColor = isHovering ? .labelColor : .secondaryLabelColor
        }
        guard hoverFill != nil || onAppearance != nil else { return }
        let dark = HubTheme.isDark(effectiveAppearance)
        effectiveAppearance.performAsCurrentDrawingAppearance {
            if let hoverFill {
                let alpha = isHovering ? hoverFill.hoverAlpha : hoverFill.restAlpha
                layer?.backgroundColor = (alpha > 0 ? hoverFill.color.withAlphaComponent(alpha) : .clear).cgColor
            }
            onAppearance?(self, dark, isHovering)
        }
    }

    override func drawFocusRingMask() {
        let radius = focusRingCornerRadius > 0 ? focusRingCornerRadius : bounds.height / 2
        NSBezierPath(roundedRect: bounds, xRadius: radius, yRadius: radius).fill()
    }

    func performPrimaryAction() {
        guard isEnabled else { return }
        onClick?()
    }

    override func keyDown(with event: NSEvent) {
        guard isEnabled else {
            super.keyDown(with: event)
            return
        }
        if let chars = event.charactersIgnoringModifiers,
           chars == " " || chars == "\r" || chars == "\u{0003}" {
            performPrimaryAction()
            return
        }
        super.keyDown(with: event)
    }

    override func isAccessibilityElement() -> Bool { true }

    override func accessibilityRole() -> NSAccessibility.Role? {
        customAccessibilityRole
    }

    override func accessibilityLabel() -> String? {
        if let customAccessibilityLabel, !customAccessibilityLabel.isEmpty {
            return customAccessibilityLabel
        }
        if let tip = toolTip, !tip.isEmpty {
            return tip
        }
        return nil
    }

    override func accessibilityValue() -> Any? {
        customAccessibilityValue
    }

    override func accessibilityPerformPress() -> Bool {
        guard isEnabled else { return false }
        performPrimaryAction()
        return true
    }
}

final class ModernButton: HubActionControl {
    enum Variant: Equatable {
        case primary, success, secondary, icon
    }

    var variant: Variant {
        didSet { if variant != oldValue { updateVisuals() } }
    }
    let compact: Bool

    var isLoading: Bool = false {
        didSet { if isLoading != oldValue { updateLoadingState() } }
    }

    override var isEnabled: Bool {
        didSet { updateVisuals() }
    }

    private var pressed = false {
        didSet { if pressed != oldValue { updateVisuals() } }
    }

    private let gradientLayer = CAGradientLayer()
    private let contentStack = NSStackView()
    private let leadingIconView = NSImageView()
    private let titleLabel: NSTextField
    private let trailingIconView = NSImageView()
    private let spinner = NSProgressIndicator()
    private var minWidthConstraint: NSLayoutConstraint?

    init(
        variant: Variant,
        compact: Bool = false,
        minWidth: CGFloat? = nil,
        title: String = "",
        leadingSymbol: String? = nil,
        trailingSymbol: String? = nil,
        onClick: (() -> Void)? = nil
    ) {
        self.variant = variant
        self.compact = compact
        self.titleLabel = HubTheme.makeLabel(
            title,
            size: compact ? 12.5 : 13,
            weight: .semibold,
            color: .white,
            singleLine: true
        )
        super.init(frame: .zero)
        self.onClick = onClick
        self.tracksHover = true
        wantsLayer = true
        translatesAutoresizingMaskIntoConstraints = false

        let radius: CGFloat = compact ? 8 : 9
        focusRingCornerRadius = radius
        layer?.cornerRadius = radius
        layer?.cornerCurve = .continuous
        layer?.borderWidth = 1
        layer?.masksToBounds = false

        gradientLayer.cornerRadius = radius
        gradientLayer.cornerCurve = .continuous
        gradientLayer.startPoint = CGPoint(x: 0.5, y: 1.0)
        gradientLayer.endPoint = CGPoint(x: 0.5, y: 0.0)
        layer?.insertSublayer(gradientLayer, at: 0)

        contentStack.orientation = .horizontal
        contentStack.alignment = .centerY
        contentStack.spacing = trailingSymbol != nil ? 4 : 6
        contentStack.setHuggingPriority(.required, for: .horizontal)
        contentStack.translatesAutoresizingMaskIntoConstraints = false
        addSubview(contentStack)

        for iv in [leadingIconView, trailingIconView] {
            iv.translatesAutoresizingMaskIntoConstraints = false
            iv.imageScaling = .scaleProportionallyDown
            iv.setContentHuggingPriority(.required, for: .horizontal)
        }

        contentStack.addArrangedSubview(leadingIconView)
        contentStack.addArrangedSubview(titleLabel)
        contentStack.addArrangedSubview(trailingIconView)

        spinner.style = .spinning
        spinner.controlSize = .mini
        spinner.translatesAutoresizingMaskIntoConstraints = false
        spinner.isHidden = true
        addSubview(spinner)

        titleLabel.setContentHuggingPriority(.required, for: .horizontal)
        titleLabel.setContentCompressionResistancePriority(.required, for: .horizontal)

        let hPad: CGFloat = variant == .icon ? 0 : (compact ? 11 : 14)
        let height: CGFloat = compact ? 28 : 34
        let hugLeading = contentStack.leadingAnchor.constraint(equalTo: leadingAnchor, constant: hPad)
        hugLeading.priority = NSLayoutConstraint.Priority(999)
        let hugTrailing = contentStack.trailingAnchor.constraint(equalTo: trailingAnchor, constant: -hPad)
        hugTrailing.priority = NSLayoutConstraint.Priority(999)
        var constraints: [NSLayoutConstraint] = [
            heightAnchor.constraint(equalToConstant: height),
            contentStack.centerXAnchor.constraint(equalTo: centerXAnchor),
            contentStack.centerYAnchor.constraint(equalTo: centerYAnchor),
            contentStack.leadingAnchor.constraint(greaterThanOrEqualTo: leadingAnchor, constant: hPad),
            contentStack.trailingAnchor.constraint(lessThanOrEqualTo: trailingAnchor, constant: -hPad),
            hugLeading,
            hugTrailing,
            spinner.centerXAnchor.constraint(equalTo: centerXAnchor),
            spinner.centerYAnchor.constraint(equalTo: centerYAnchor)
        ]
        if let mw = minWidth ?? (variant == .icon ? 36 : nil) {
            let c = widthAnchor.constraint(greaterThanOrEqualToConstant: mw)
            minWidthConstraint = c
            constraints.append(c)
        }
        NSLayoutConstraint.activate(constraints)

        setContentHuggingPriority(.required, for: .horizontal)
        setContentCompressionResistancePriority(.required, for: .horizontal)

        configure(title: title, leadingSymbol: leadingSymbol, trailingSymbol: trailingSymbol)
        updateVisuals()
    }

    required convenience init?(coder: NSCoder) { fatalError() }

    @discardableResult
    func setStableWidth(
        forTitles titles: [String],
        leadingSymbols: [String] = [],
        trailingSymbols: [String] = [],
        minWidth: CGFloat = 0
    ) -> CGFloat {
        let font = titleLabel.font ?? NSFont.systemFont(ofSize: compact ? 12.5 : 13, weight: .semibold)
        let maxTextWidth = titles
            .map { ceil(($0 as NSString).size(withAttributes: [.font: font]).width) }
            .max() ?? 0
        let maxLeadingWidth = leadingSymbols
            .compactMap { HubTheme.symbolImage($0, size: compact ? 12.5 : 13, weight: .semibold)?.size.width }
            .max() ?? 0
        let maxTrailingWidth = trailingSymbols
            .compactMap { HubTheme.symbolImage($0, size: 10, weight: .bold)?.size.width }
            .max() ?? 0
        let hPad: CGFloat = variant == .icon ? 0 : (compact ? 11 : 14)
        let leadingPart: CGFloat = maxLeadingWidth > 0 ? ceil(maxLeadingWidth) + contentStack.spacing : 0
        let trailingPart: CGFloat = maxTrailingWidth > 0 ? ceil(maxTrailingWidth) + contentStack.spacing : 0
        let target = max(minWidth, maxTextWidth + leadingPart + trailingPart + hPad * 2 + 2)
        if let minWidthConstraint {
            minWidthConstraint.constant = target
        } else {
            let c = widthAnchor.constraint(greaterThanOrEqualToConstant: target)
            c.isActive = true
            minWidthConstraint = c
        }
        return target
    }

    func configure(
        title: String,
        leadingSymbol: String? = nil,
        trailingSymbol: String? = nil
    ) {
        titleLabel.stringValue = title
        titleLabel.isHidden = title.isEmpty

        if let leadingSymbol {
            leadingIconView.image = HubTheme.symbolImage(leadingSymbol, size: compact ? 12.5 : 13, weight: .semibold)
            leadingIconView.isHidden = false
        } else {
            leadingIconView.isHidden = true
        }

        if let trailingSymbol {
            trailingIconView.image = HubTheme.symbolImage(trailingSymbol, size: 10, weight: .bold)
            trailingIconView.isHidden = false
        } else {
            trailingIconView.isHidden = true
        }
        updateVisuals()
    }

    override func layout() {
        super.layout()
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        gradientLayer.frame = bounds
        CATransaction.commit()
    }

    override func accessibilityLabel() -> String? {
        if let customAccessibilityLabel, !customAccessibilityLabel.isEmpty {
            return customAccessibilityLabel
        }
        if !titleLabel.stringValue.isEmpty {
            return titleLabel.stringValue
        }
        return super.accessibilityLabel()
    }

    override func mouseDown(with event: NSEvent) {
        guard isEnabled else { return }
        pressed = true
        guard let window else { return }
        while let next = window.nextEvent(matching: [.leftMouseDragged, .leftMouseUp]) {
            let inside = bounds.contains(convert(next.locationInWindow, from: nil))
            if next.type == .leftMouseUp {
                pressed = false
                if inside && isEnabled { performPrimaryAction() }
                break
            } else {
                pressed = inside
            }
        }
    }

    override func refreshAppearance() {
        if !isHovering { pressed = false }
        updateVisuals()
    }

    private func updateLoadingState() {
        contentStack.isHidden = isLoading
        spinner.isHidden = !isLoading
        if isLoading { spinner.startAnimation(nil) } else { spinner.stopAnimation(nil) }
        updateVisuals()
    }

    private func updateVisuals() {
        let dark = HubTheme.isDark(effectiveAppearance)
        let tinted = variant == .primary || variant == .success
        let hovering = isHovering
        effectiveAppearance.performAsCurrentDrawingAppearance {
            guard let layer else { return }
            CATransaction.begin()
            CATransaction.setDisableActions(true)

            let fgColor: NSColor = tinted ? .white : .labelColor
            titleLabel.textColor = fgColor
            leadingIconView.contentTintColor = fgColor
            trailingIconView.contentTintColor = fgColor

            if !isEnabled && tinted {
                let muted = dark
                    ? NSColor.white.withAlphaComponent(0.28)
                    : NSColor.labelColor.withAlphaComponent(0.22)
                gradientLayer.isHidden = true
                layer.backgroundColor = muted.cgColor
                layer.borderColor = NSColor.white.withAlphaComponent(0.14).cgColor
                layer.shadowOpacity = 0
                alphaValue = 1.0
            } else if tinted {
                gradientLayer.isHidden = false
                if variant == .success {
                    let tint = HubTheme.successGreen
                    let topAlpha: CGFloat = pressed ? 0.85 : (hovering ? 0.96 : 1.0)
                    let botAlpha: CGFloat = pressed ? 0.78 : (hovering ? 0.86 : 0.90)
                    gradientLayer.startPoint = CGPoint(x: 0.5, y: 1.0)
                    gradientLayer.endPoint = CGPoint(x: 0.5, y: 0.0)
                    gradientLayer.colors = [
                        tint.withAlphaComponent(topAlpha).cgColor,
                        tint.withAlphaComponent(botAlpha).cgColor
                    ]
                    layer.borderColor = NSColor.white.withAlphaComponent(0.20).cgColor
                    layer.shadowColor = tint.withAlphaComponent(hovering ? 0.30 : 0.18).cgColor
                } else {
                    let startCol = hovering ? HubTheme.portalCyanBright : HubTheme.portalCyan
                    let endCol = hovering ? HubTheme.portalVioletBright : HubTheme.portalViolet
                    let alpha: CGFloat = pressed ? 0.84 : 1.0
                    gradientLayer.startPoint = CGPoint(x: 0.0, y: 1.0)
                    gradientLayer.endPoint = CGPoint(x: 1.0, y: 0.0)
                    gradientLayer.colors = [
                        startCol.withAlphaComponent(alpha).cgColor,
                        endCol.withAlphaComponent(alpha).cgColor
                    ]
                    layer.borderColor = NSColor(srgbRed: 0.55, green: 0.95, blue: 1.0, alpha: hovering ? 0.42 : 0.28).cgColor
                    layer.shadowColor = HubTheme.portalCyan.withAlphaComponent(hovering ? 0.34 : 0.22).cgColor
                }
                layer.backgroundColor = NSColor.clear.cgColor
                layer.shadowRadius = compact ? 5 : 7
                layer.shadowOffset = CGSize(width: 0, height: -1)
                layer.shadowOpacity = 1
                alphaValue = 1.0
            } else {
                gradientLayer.isHidden = true
                if dark {
                    let a: CGFloat = pressed ? 0.16 : (hovering ? 0.13 : 0.085)
                    layer.backgroundColor = HubTheme.darkControlBg.withAlphaComponent(a).cgColor
                    layer.borderColor = HubTheme.darkControlBg.withAlphaComponent(hovering ? 0.28 : 0.17).cgColor
                } else {
                    let base = NSColor.controlBackgroundColor
                    let overlayAlpha: CGFloat = pressed ? 0.09 : (hovering ? 0.05 : 0)
                    let blended = overlayAlpha > 0
                        ? (base.blended(withFraction: overlayAlpha, of: .labelColor) ?? base)
                        : base
                    layer.backgroundColor = blended.cgColor
                    layer.borderColor = HubTheme.lightCardBorder.withAlphaComponent(hovering ? 0.18 : 0.11).cgColor
                }
                layer.shadowColor = NSColor.black.withAlphaComponent(dark ? 0.22 : 0.04).cgColor
                layer.shadowRadius = 2
                layer.shadowOffset = CGSize(width: 0, height: -1)
                layer.shadowOpacity = 1
                alphaValue = isEnabled ? 1.0 : 0.45
            }

            CATransaction.commit()
        }
    }
}
