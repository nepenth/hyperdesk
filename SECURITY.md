# Security Policy

## Security Model

HyperDesk is designed for direct peer-to-peer remote access over trusted LANs and private home VPNs:

- **LAN / VPN Authentication**: The network listener (`0.0.0.0:7444` by default) requires a host-generated 128-bit random access token verified in constant time, with per-IP rate limiting, `HttpOnly; SameSite=Strict` session cookies (`hd_auth`), and strict `Origin` enforcement on state-changing routes.
- **Optional TLS**: Supply your own PEM certificate and private key (`hyperdesk tls set`) to run native HTTPS on both macOS and Linux. When TLS is active, session cookies automatically add the `; Secure` attribute.
- **End-to-End Media Encryption**: All WebRTC video, audio, and input DataChannel traffic is encrypted peer-to-peer with DTLS-SRTP via `tailrtc`.
- **Loopback-Only Admin API**: Management endpoints (`127.0.0.1:7442`) bind strictly to loopback and reject non-loopback `Host` headers.
- **Privileged Input (macOS Remote Unlock)**: Uses a local-only `SMAppService` LaunchDaemon that verifies peer code signature before accepting HID input events.
- **No Public Internet Exposure**: Never forward port `7444` to the public internet. Use your home VPN (e.g., WireGuard) when connecting from outside your LAN.

## Privacy

HyperDesk makes zero outbound telemetry, analytics, or update-check network requests. All discovery (`_hyperdesk._tcp` mDNS/Bonjour), signaling, media, clipboard, and file transfer stay strictly within your LAN or VPN.

## Reporting a Vulnerability

Please report security issues privately via GitHub Security Advisories on this repository rather than opening a public issue.
