---
name: hyperdesk
description: Install, configure LAN/VPN networking and optional TLS, manage saved peers, and troubleshoot HyperDesk remote desktop host via CLI.
---

# HyperDesk Agent Skill

HyperDesk is an open-source (AGPL-3.0), ultra-low-latency native remote desktop host for **macOS (Apple Silicon, 13.0+)** and **Omarchy / Arch Linux (Hyprland, x86_64)**. It streams hardware-encoded video over peer-to-peer WebRTC (`tailrtc`) directly to any modern browser over your LAN or home VPN — with zero Tailscale dependency and zero cloud relays.

## 1. Install & Service Management

- **Omarchy / Arch Linux (Hyprland)**:
  - Build/install with `makepkg -si` from `linux/packaging/arch/` (installs `/usr/bin/hyperdesk`, `hyperdesk-host.service`, `hyperdesk.desktop`, and `waybar-hyperdesk.sh`).
  - Enable the background host service: `systemctl --user enable --now hyperdesk-host.service`.
  - Open the native Wayland Hub panel: `hyperdesk panel`.
- **macOS (Apple Silicon)**:
  - Build and install via `./macos/install.sh`, then open `~/Applications/HyperDesk.app`.
  - Grant **Screen Recording** and **Accessibility** permissions in the app window.

## 2. Networking, Optional TLS & Saved Peers

- Loopback admin API listens on `127.0.0.1:7442`; LAN/VPN viewer listens on `0.0.0.0:7444` by default.
- Inspect status and URL:
  - `hyperdesk status`
  - `hyperdesk url`
  - `hyperdesk token rotate`
- Configure optional HTTPS using your own PEM certificate/key (e.g., wildcard LAN/VPN cert):
  - `hyperdesk tls set --cert /path/to/fullchain.pem --key /path/to/privkey.pem --host <host.lan.example>`
  - `hyperdesk tls off`
- Manage saved peers (for routed VPN subnets or static hosts beyond mDNS `_hyperdesk._tcp`):
  - `hyperdesk peer add "<Name>" <ip-or-host> [--port 7444] [--tls] [--token <token>] [--mac AA:BB:CC:DD:EE:FF]`
  - `hyperdesk peer list`
  - `hyperdesk peer remove <id-or-name>`
- Local LAN Wake-on-LAN:
  - `hyperdesk wake <peer|mac>`

## 3. Troubleshooting

- Run `hyperdesk status` first to verify listener port, TLS state, active displays, GPU encoder (`vaapi`/`nvenc` on Linux; VideoToolbox on macOS), and session ICE state.
- On Omarchy / Arch Linux, inspect logs with `journalctl --user -u hyperdesk-host.service -n 50 --no-pager`.
- If the web page loads over TCP `7444` but video stalls at `ICE checking`, ensure host/VPN firewalls allow ephemeral UDP between the viewer and host.
- Do not expose port `7444` to the public internet; connect over a private home VPN when away from your LAN.
