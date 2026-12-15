import AppKit
import Foundation

enum AITroubleshoot {
    static func redact(_ text: String) -> String {
        guard let regex = try? NSRegularExpression(
            pattern: #"(?i)\btoken=[^\s&'"`,;)\]]+"#
        ) else {
            return text
        }
        let range = NSRange(text.startIndex..<text.endIndex, in: text)
        return regex.stringByReplacingMatches(in: text, options: [], range: range, withTemplate: "token=<redacted>")
    }

    static var platformDescription: String {
        let v = ProcessInfo.processInfo.operatingSystemVersion
        #if arch(arm64)
        let arch = "arm64"
        #else
        let arch = "x86_64"
        #endif
        return "macOS \(v.majorVersion).\(v.minorVersion).\(v.patchVersion) (\(arch))"
    }

    static var appVersion: String {
        (Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String) ?? "0.2.1"
    }

    static func buildPrompt(
        context: String,
        error: String,
        status: String,
        langCode: String,
        platform: String = platformDescription,
        version: String = appVersion
    ) -> String {
        let isZh = langCode == "zh-Hans" || langCode == "zh-Hant"
        let cleanContext = redact(context)
        let cleanError = redact(error)
        let cleanStatus = redact(status)
        if isZh {
            return """
            请帮我排查 HyperDesk 的问题：
            平台: \(platform)
            版本: \(version)
            场景: \(cleanContext)
            错误: \(cleanError)
            状态: \(cleanStatus)
            """
        }
        return """
        Help me troubleshoot this HyperDesk issue:
        Platform: \(platform)
        Version: \(version)
        Context: \(cleanContext)
        Error: \(cleanError)
        Status: \(cleanStatus)
        """
    }

    @MainActor
    static func copyPrompt(context: String, error: String, status: String) {
        let prompt = buildPrompt(
            context: context,
            error: error,
            status: status,
            langCode: AppLanguage.shared.resolvedCode
        )
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString(prompt, forType: .string)
    }
}
