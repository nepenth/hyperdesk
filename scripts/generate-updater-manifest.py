#!/usr/bin/env python3
"""Generate and Ed25519-sign latest.json for the HyperDesk macOS auto-updater.

Usage:
  python3 scripts/generate-updater-manifest.py \
    --archive release-upload/HyperDesk-0.3.0-arm64.tar.xz \
    --version 0.3.0 \
    --tag v0.3.0 \
    --repo nepenth/hyperdesk \
    --out release-upload/latest.json
"""
import argparse
import base64
import datetime
import hashlib
import json
import os
import pathlib
import subprocess
import sys
import tempfile
import urllib.parse

PLATFORM = "darwin-aarch64"
CANONICAL_PREFIX = "hyperdesk-update-v1"
EXPECTED_PUBKEY_B64 = "eZ9ATC2cSVCjfV0oZt/SyUIfsWCF3CpoD/wiGWp4Q3g="


def canonical_payload(version: str, platform: str, sha256_hex: str, size: int) -> bytes:
    return f"{CANONICAL_PREFIX}\n{version}\n{platform}\n{sha256_hex}\n{size}\n".encode("utf-8")


def sha256_and_size(path: pathlib.Path) -> tuple[str, int]:
    h = hashlib.sha256()
    total = 0
    with path.open("rb") as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            h.update(chunk)
            total += len(chunk)
    return h.hexdigest(), total


def sign_and_verify(payload: bytes, private_key_pem: str, check_expected_pub: bool) -> str:
    with tempfile.TemporaryDirectory() as td:
        td_path = pathlib.Path(td)
        key_path = td_path / "key.pem"
        pub_path = td_path / "pub.pem"
        msg_path = td_path / "msg.bin"
        sig_path = td_path / "sig.bin"

        key_path.write_text(private_key_pem, encoding="utf-8")
        os.chmod(key_path, 0o600)
        msg_path.write_bytes(payload)

        subprocess.check_call(
            ["openssl", "pkey", "-in", str(key_path), "-pubout", "-out", str(pub_path)],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
        )
        pub_der = subprocess.check_output(
            ["openssl", "pkey", "-in", str(key_path), "-pubout", "-outform", "DER"],
            stderr=subprocess.PIPE,
        )
        if len(pub_der) != 44:
            raise RuntimeError(f"Expected 44-byte Ed25519 SPKI DER public key, got {len(pub_der)}")
        actual_b64 = base64.b64encode(pub_der[-32:]).decode("ascii")
        if check_expected_pub and actual_b64 != EXPECTED_PUBKEY_B64:
            raise RuntimeError(
                f"Signing key mismatch: key public={actual_b64} != app embedded={EXPECTED_PUBKEY_B64}"
            )

        subprocess.check_call(
            [
                "openssl", "pkeyutl", "-sign",
                "-inkey", str(key_path),
                "-rawin",
                "-in", str(msg_path),
                "-out", str(sig_path),
            ],
            stderr=subprocess.PIPE,
        )
        subprocess.check_call(
            [
                "openssl", "pkeyutl", "-verify",
                "-pubin", "-inkey", str(pub_path),
                "-rawin",
                "-in", str(msg_path),
                "-sigfile", str(sig_path),
            ],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
        )
        sig_bytes = sig_path.read_bytes()
        if len(sig_bytes) != 64:
            raise RuntimeError(f"Expected 64-byte Ed25519 signature, got {len(sig_bytes)}")
        return base64.b64encode(sig_bytes).decode("ascii")


def extract_notes(changelog_path: pathlib.Path, version: str) -> str:
    if not changelog_path.is_file():
        return f"HyperDesk v{version}"
    script_dir = pathlib.Path(__file__).resolve().parent
    sys.path.insert(0, str(script_dir))
    try:
        import importlib.util
        spec = importlib.util.spec_from_file_location("extract_changelog", script_dir / "extract-changelog.py")
        if spec and spec.loader:
            mod = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(mod)
            notes = mod.extract(changelog_path.read_text(encoding="utf-8"), version)
            return notes.strip()
    except Exception:
        pass
    return f"HyperDesk v{version}"


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--archive", required=True, help="Path to HyperDesk-<ver>-arm64.tar.xz")
    parser.add_argument("--version", required=True, help="Semver version (e.g. 0.3.0)")
    parser.add_argument("--tag", required=True, help="Git release tag (e.g. v0.3.0)")
    parser.add_argument("--repo", default="nepenth/hyperdesk", help="GitHub owner/repo")
    parser.add_argument("--changelog", default="CHANGELOG.md", help="Changelog path")
    parser.add_argument("--notes", default="", help="Explicit release notes override")
    parser.add_argument("--private-key", default="", help="Path to Ed25519 private PEM (default: env MACOS_UPDATER_PRIVATE_KEY)")
    parser.add_argument("--skip-pubkey-check", action="store_true", help="Skip embedded pubkey match check (tests only)")
    parser.add_argument("--sig-out", default="", help="Optional path to write .sig sidecar")
    parser.add_argument("--out", required=True, help="Output latest.json path")
    args = parser.parse_args()

    archive = pathlib.Path(args.archive)
    if not archive.is_file():
        print(f"error: archive not found: {archive}", file=sys.stderr)
        return 1

    if args.private_key:
        private_key_pem = pathlib.Path(args.private_key).read_text(encoding="utf-8")
    else:
        private_key_pem = os.environ.get("MACOS_UPDATER_PRIVATE_KEY", "")
    if not private_key_pem.strip():
        print("error: MACOS_UPDATER_PRIVATE_KEY is not set", file=sys.stderr)
        return 1

    version = args.version.lstrip("v")
    sha256_hex, size = sha256_and_size(archive)
    payload = canonical_payload(version, PLATFORM, sha256_hex, size)
    signature = sign_and_verify(payload, private_key_pem, check_expected_pub=not args.skip_pubkey_check)

    asset_name = archive.name
    url = (
        f"https://github.com/{args.repo}/releases/download/"
        f"{urllib.parse.quote(args.tag, safe='')}/{urllib.parse.quote(asset_name, safe='')}"
    )
    notes = args.notes.strip() if args.notes.strip() else extract_notes(pathlib.Path(args.changelog), version)
    pub_date = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")

    manifest = {
        "schema": 1,
        "version": version,
        "notes": notes,
        "pub_date": pub_date,
        "platforms": {
            PLATFORM: {
                "url": url,
                "sha256": sha256_hex,
                "size": size,
                "signature": signature,
            }
        },
    }

    out_path = pathlib.Path(args.out)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")

    sig_out = pathlib.Path(args.sig_out) if args.sig_out else archive.with_name(archive.name + ".sig")
    sig_out.write_text(signature + "\n", encoding="utf-8")

    print(f"[updater-manifest] wrote {out_path} and {sig_out} (version={version}, sha256={sha256_hex[:16]}..., size={size})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
