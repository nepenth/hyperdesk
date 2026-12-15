#!/usr/bin/env bash
# Build the hyperdesk Arch package via makepkg.
# Works both locally as a normal user and inside an Arch CI container running as root.
set -euo pipefail

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
pkg_dir="${repo_root}/linux/packaging/arch"

version_override=""
while [[ $# -gt 0 ]]; do
  case "$1" in
    --version)
      [[ $# -ge 2 ]] || { printf 'error: --version requires a value\n' >&2; exit 2; }
      version_override="$2"
      shift 2
      ;;
    -h|--help)
      printf 'Usage: %s [--version <ver>]\n' "$0"
      exit 0
      ;;
    *)
      printf 'error: unknown argument: %s\n' "$1" >&2
      exit 2
      ;;
  esac
done

if [[ -n "${version_override}" ]]; then
  pkgver_clean="${version_override#v}"
  pkgver_clean="${pkgver_clean//-/_}"
  sed -i "s/^pkgver=.*/pkgver=${pkgver_clean}/" "${pkg_dir}/PKGBUILD"
fi

if [[ "${EUID}" -eq 0 ]]; then
  if ! id -u builder >/dev/null 2>&1; then
    useradd --system --create-home --home-dir /var/lib/builder --shell /usr/bin/nologin builder
  fi
  builder_home="$(getent passwd builder | cut -d: -f6)"
  # Grant builder write access ONLY to linux/packaging/arch, and run makepkg
  # with a scrubbed environment so CI secrets like GITHUB_TOKEN are never exposed.
  chown -R builder:builder "${pkg_dir}"
  chmod a+rX "${repo_root}" "${repo_root}/linux" "${repo_root}/linux/packaging"
  env -i \
    PATH="/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin" \
    HOME="${builder_home}" \
    LANG="C.UTF-8" \
    HYPERDESK_SRC_DIR="${repo_root}" \
    runuser -u builder -- bash -c 'cd "$1" && exec makepkg -f --noconfirm' _ "${pkg_dir}"
else
  (
    cd "${pkg_dir}"
    HYPERDESK_SRC_DIR="${repo_root}" makepkg -f --noconfirm
  )
fi
