# HyperDesk

**Ultra-low-latency native remote desktop for macOS and Omarchy (Arch Linux · Hyprland) over LAN & home VPN — zero Tailscale, zero cloud relays, zero Electron.**

HyperDesk streams up to 120fps hardware-encoded HEVC/H.264/AV1 over direct peer-to-peer WebRTC (`tailrtc`) straight to any modern browser on your LAN or home VPN.

> **Upstream Credit:** HyperDesk is an independent, AGPL-3.0 modified fork of [**TailRemote**](https://github.com/LewisOrton/tailremote) by [Lewis Orton](https://lewiso.com/about) (forked on 2026-12-15 from commit `4c511b3`). See [Attribution & License](#attribution--license) and [NOTICE](NOTICE) for details.

---

## Highlights

- **Bidirectional macOS ↔ Omarchy**: Native Swift/AppKit host on Apple Silicon macOS (ScreenCaptureKit + VideoToolbox) and native C/Wayland host on Omarchy / Arch Linux Hyprland (wlr-screencopy/DMA-BUF + VA-API/NVENC + PipeWire audio).
- **Zero Tailscale & Zero Cloud**: No Tailscale CLI, no tailnet accounts, no DERP relays, and no third-party updater servers. Works directly over your local LAN and any routed home VPN (WireGuard, OpenVPN, IPsec).
- **Optional TLS / Custom Wildcard Certificates**: Runs plain HTTP out of the box (`http://<host>:7444`), or drop in your own PEM cert/key + hostname (`hyperdesk tls set --cert ... --key ... --host ...`) for native HTTPS (`https://<host>:7444`) with `; Secure` cookies.
- **Zero-Config LAN Discovery + Saved VPN Peers**: Automatic mDNS / Bonjour discovery (`_hyperdesk._tcp`) on your LAN, plus persistent saved/pinned peers (`hyperdesk peer add`) for routed VPN subnets and local LAN Wake-on-LAN (`hyperdesk wake`).
- **Token-Authenticated Access**: Every LAN/VPN listener enforces a 128-bit random access token, constant-time comparison, per-IP brute-force rate limiting, `HttpOnly; SameSite=Strict` cookies (`hd_auth`), and strict `Origin` checks.

---

## Quick Start

### Omarchy / Arch Linux (Hyprland)

#### Install via Omarchy / Arch `pacman-repo` (Recommended)

One-time setup to import the GPG signing key and register the `[hyperdesk]` repository:

```sh
curl -fsSL https://github.com/nepenth/hyperdesk/releases/download/pacman-repo/hyperdesk-repo.asc -o /tmp/hyperdesk-repo.asc
sudo pacman-key --add /tmp/hyperdesk-repo.asc
KEY_FPR="$(gpg --show-keys --with-colons /tmp/hyperdesk-repo.asc | awk -F: '$1=="fpr"{print $10; exit}')"
sudo pacman-key --lsign-key "$KEY_FPR"
rm -f /tmp/hyperdesk-repo.asc

sudo tee -a /etc/pacman.conf >/dev/null <<'EOF'

[hyperdesk]
SigLevel = Required
Server = https://github.com/nepenth/hyperdesk/releases/download/pacman-repo
EOF

sudo pacman -Sy
sudo pacman -S hyperdesk
systemctl --user enable --now hyperdesk-host.service
```

Future upgrades happen automatically via **`omarchy update`** on Omarchy (or `sudo pacman -Syu` on vanilla Arch Linux).

#### Build from Source

```sh
cmake -S linux -B build-linux -DCMAKE_BUILD_TYPE=Release
cmake --build build-linux --parallel
ctest --test-dir build-linux --output-on-failure
```

Or build the Arch package locally:

```sh
./scripts/build-arch-package.sh
sudo pacman -U linux/packaging/arch/hyperdesk-*.pkg.tar.zst
systemctl --user enable --now hyperdesk-host.service
```

Useful commands:

```sh
hyperdesk up                          # start host in foreground
hyperdesk panel                       # open native Wayland Hub UI
hyperdesk status                      # inspect listener, TLS, displays, sessions
hyperdesk url                         # print shareable URL with token
hyperdesk token show                  # print the raw access token
hyperdesk token rotate                # rotate access token & revoke sessions
hyperdesk password set                # set optional host login password (Argon2id)
hyperdesk password clear              # remove host login password (token-only)
hyperdesk tls set --cert /path/fullchain.pem --key /path/privkey.pem --host desk.lan.example
hyperdesk tls off                     # switch back to plain HTTP
hyperdesk peer add "Mac Studio" mac.lan.example --port 7444 --tls
hyperdesk peer list                   # list saved peers
hyperdesk wake <peer|mac>             # send local LAN Wake-on-LAN magic packet
```

### macOS (Apple Silicon, macOS 13.0+)

Requires Xcode Command Line Tools (Swift 5.10+):

```sh
./macos/install.sh
open ~/Applications/HyperDesk.app
```

Grant **Screen Recording** and **Accessibility** when prompted. The CLI is symlinked to `/opt/homebrew/bin/hyperdesk` (or `/usr/local/bin/hyperdesk`):

```sh
hyperdesk status
hyperdesk url
hyperdesk token show
hyperdesk token rotate
hyperdesk password set
hyperdesk password clear
hyperdesk update check
hyperdesk update install
hyperdesk tls set --cert /path/fullchain.pem --key /path/privkey.pem --host mac.lan.example
hyperdesk peer add "Omarchy" 192.168.1.42 --port 7444
```

---

## Architecture & Ports

| Listener | Default Bind | Purpose |
| :--- | :--- | :--- |
| **Loopback Admin** | `127.0.0.1:7442` | Local CLI & desktop Hub panel control API (`Host` restricted to loopback) |
| **LAN / VPN Viewer** | `0.0.0.0:7444` | Browser viewer, WebRTC signaling (`/api/offer`), file transfer & clipboard (HTTP or optional HTTPS) |
| **mDNS / Bonjour** | `224.0.0.251:5353` | Local LAN peer discovery (`_hyperdesk._tcp`) |
| **WebRTC Media** | Ephemeral UDP | Direct peer-to-peer DTLS/SRTP video, audio, and DataChannel input |

### Settings File

Both platforms share the same JSON schema (`0600` permissions):
- **Linux**: `~/.config/hyperdesk/settings.json` (override with `HYPERDESK_SETTINGS_PATH`)
- **macOS**: `~/Library/Application Support/HyperDesk/settings.json` (override with `HYPERDESK_SETTINGS_PATH`)

```json
{
  "network": {
    "enabled": true,
    "port": 7444,
    "bind": "0.0.0.0",
    "token": "<32-hex-token>",
    "tlsCert": "/path/to/fullchain.pem",
    "tlsKey": "/path/to/privkey.pem",
    "publicHost": "desk.lan.example"
  },
  "peers": [
    {
      "id": "mac-studio",
      "name": "Mac Studio",
      "host": "mac.lan.example",
      "port": 7444,
      "tls": true,
      "token": "",
      "mac": "AA:BB:CC:DD:EE:FF",
      "broadcast": "192.168.1.255",
      "subnet": "192.168.1.0/24",
      "deviceType": "desktop"
    }
  ]
}
```

### Firewall Notes

Allow TCP `7444` (or your configured port), UDP `5353` (mDNS, optional), and ephemeral WebRTC UDP between your LAN/VPN subnets. Do **not** expose HyperDesk directly to the public internet; connect through your home VPN for remote access.

---

## Development

See [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md) for build instructions, tests, and packaging details.

## Attribution & License

HyperDesk is an independent modified derivative work of [**TailRemote**](https://github.com/LewisOrton/tailremote) ([tailremote.com](https://tailremote.com)), originally created by **[Lewis Orton](https://lewiso.com/about)**, including its pure-C11 `TailRTC` WebRTC host engine, `TailHTTP`, native macOS/Linux hosts, and web viewer.

In accordance with **GNU AGPL-3.0 Section 5(a)**, this repository was forked and modified on **2026-12-15** (from upstream commit `4c511b3`) to remove Tailscale/DERP/Windows/auto-updater integrations and add LAN/VPN optional TLS, mDNS/Bonjour discovery, saved peers, and GPG-signed Omarchy `pacman-repo` packaging. HyperDesk is **not affiliated with or endorsed by** TailRemote or Lewis Orton — please open any HyperDesk issues at https://github.com/nepenth/hyperdesk/issues.

Licensed under **GNU AGPL-3.0-only** — see [LICENSE](LICENSE), [NOTICE](NOTICE), and [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md). Corresponding Source is available at https://github.com/nepenth/hyperdesk.
