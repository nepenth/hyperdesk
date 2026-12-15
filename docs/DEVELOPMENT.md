# Development, Packaging & Testing

This document covers building HyperDesk from source on Omarchy / Arch Linux and macOS, running tests, and packaging releases.

---

## Build from Source

### Omarchy / Arch Linux (Hyprland)

Requires CMake, GCC/Clang, `pkgconf`, `wayland`, `wayland-protocols`, `libpipewire`, `wl-clipboard`, `openssl`, and `python`:

```sh
cmake -S linux -B build-linux -DCMAKE_BUILD_TYPE=Release
cmake --build build-linux --parallel
ctest --test-dir build-linux --output-on-failure
```

To render an offscreen preview of the Wayland Hub panel:

```sh
./build-linux/hyperdesk --render-preview /tmp/hyperdesk-panel.png
```

To build and install the Arch package locally:

```sh
cd linux/packaging/arch
HYPERDESK_SRC_DIR="$PWD/../../.." makepkg -si
systemctl --user enable --now hyperdesk-host.service
```

### macOS (Apple Silicon, macOS 13.0+)

Requires Xcode Command Line Tools (Swift 5.10+):

```sh
./macos/install.sh
open ~/Applications/HyperDesk.app
```

This builds `HyperDesk.app`, installs it to `~/Applications/HyperDesk.app`, and symlinks the CLI to `/opt/homebrew/bin/hyperdesk`.

Settings are stored in `~/Library/Application Support/HyperDesk/settings.json` (or `HYPERDESK_SETTINGS_PATH`).

To run Swift unit tests on macOS:

```sh
./tailrtc/scripts/build_mbedtls_min.sh
swift test --package-path macos --filter HostHTTPServerTests
```

### `tailrtc` C Library Tests (ASan / UBSan)

```sh
cmake -S tailrtc -B build-tailrtc -DTAILRTC_CRYPTO_BACKEND=openssl -DTAILRTC_BUILD_TESTS=ON -DTAILRTC_ENABLE_SANITIZERS=ON
cmake --build build-tailrtc --parallel
ctest --test-dir build-tailrtc --output-on-failure
```

### Web Viewer Checks

```sh
python3 scripts/minify-web.py --check
node --test tests/*.test.mjs
python3 tests/web_smoke.py
```

---

## Packaging & Notarization (macOS Release)

To build a `.dmg`, `.zip`, and `.tar.xz` (optionally signed with a `Developer ID Application` certificate and notarized):

```sh
xcrun notarytool store-credentials hyperdesk \
  --apple-id <your-apple-id> \
  --team-id <YOUR_TEAM_ID> \
  --password <app-specific-password>

NOTARY_PROFILE=hyperdesk ./macos/release.sh
```

Output artifacts are written to `macos/dist/`.
