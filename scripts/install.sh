#!/bin/sh
# POSIX /bin/sh installer for magpie-adapter (Debian/Ubuntu, Alpine, OpenWrt ash, macOS).
#
# Usage:
#   curl -fsSL https://raw.githubusercontent.com/cdryzun/magpie-display/main/scripts/install.sh | sh
#   VERSION=v0.1.0 sh scripts/install.sh --dir /usr/local/bin
#   GITHUB_MIRROR=https://ghfast.top sh scripts/install.sh
#   sh scripts/install.sh --uninstall

set -eu

REPO=${REPO:-cdryzun/magpie-display}
VERSION=${VERSION:-latest}
INSTALL_DIR=${INSTALL_DIR:-}
GITHUB_MIRROR=${GITHUB_MIRROR:-}
UNINSTALL=0
BIN_NAME=magpie-adapter

usage() {
  cat <<'EOF'
Usage: install.sh [options]

Options:
  --dir <path>       Target installation directory (default: /usr/local/bin if writable/root, else ~/.local/bin)
  --version <tag>    Release tag to install, e.g. v0.1.0 (default: latest)
  --repo <owner/id>  GitHub repository (default: cdryzun/magpie-display)
  --mirror <url>     Optional GitHub release mirror prefix
  --uninstall        Remove installed magpie-adapter binary
  -h, --help         Show this help text

Environment overrides:
  REPO, VERSION, INSTALL_DIR, GITHUB_MIRROR
EOF
}

fail() {
  printf 'install.sh: error: %s\n' "$1" >&2
  exit 1
}

while [ $# -gt 0 ]; do
  case "$1" in
    --dir)
      [ $# -ge 2 ] || fail "--dir requires a directory argument"
      INSTALL_DIR=$2
      shift 2
      ;;
    --dir=*)
      INSTALL_DIR=${1#--dir=}
      shift
      ;;
    --version)
      [ $# -ge 2 ] || fail "--version requires a tag argument"
      VERSION=$2
      shift 2
      ;;
    --version=*)
      VERSION=${1#--version=}
      shift
      ;;
    --repo)
      [ $# -ge 2 ] || fail "--repo requires an owner/name argument"
      REPO=$2
      shift 2
      ;;
    --repo=*)
      REPO=${1#--repo=}
      shift
      ;;
    --mirror)
      [ $# -ge 2 ] || fail "--mirror requires a URL argument"
      GITHUB_MIRROR=$2
      shift 2
      ;;
    --mirror=*)
      GITHUB_MIRROR=${1#--mirror=}
      shift
      ;;
    --uninstall)
      UNINSTALL=1
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      fail "unknown argument: $1"
      ;;
  esac
done

path_has_dir() {
  case ":${PATH:-}:" in
    *":$1:"*) return 0 ;;
    *) return 1 ;;
  esac
}

resolve_install_dir() {
  if [ -n "$INSTALL_DIR" ]; then
    printf '%s\n' "${INSTALL_DIR%/}"
    return 0
  fi

  if [ -d /usr/local/bin ] && [ -w /usr/local/bin ] && path_has_dir /usr/local/bin; then
    printf '%s\n' "/usr/local/bin"
    return 0
  fi

  uid=$(id -u 2>/dev/null || printf '1000')
  if [ "$uid" = "0" ]; then
    if path_has_dir /usr/local/bin && mkdir -p /usr/local/bin 2>/dev/null && [ -w /usr/local/bin ]; then
      printf '%s\n' "/usr/local/bin"
      return 0
    fi
    if [ -d /usr/bin ] && [ -w /usr/bin ] && path_has_dir /usr/bin; then
      printf '%s\n' "/usr/bin"
      return 0
    fi
    if mkdir -p /usr/local/bin 2>/dev/null && [ -w /usr/local/bin ]; then
      printf '%s\n' "/usr/local/bin"
      return 0
    fi
  fi

  [ -n "${HOME:-}" ] || fail "HOME is unset; specify --dir <path>"
  printf '%s\n' "${HOME%/}/.local/bin"
}

detect_os() {
  raw_os=$(uname -s 2>/dev/null || printf 'unknown')
  case "$raw_os" in
    Linux|linux)
      printf 'linux\n'
      ;;
    Darwin|darwin)
      printf 'darwin\n'
      ;;
    *)
      fail "unsupported operating system: $raw_os (supported: Linux, macOS)"
      ;;
  esac
}

detect_arch() {
  raw_arch=$(uname -m 2>/dev/null || printf 'unknown')
  case "$raw_arch" in
    x86_64|amd64)
      printf 'amd64\n'
      ;;
    aarch64|arm64)
      printf 'arm64\n'
      ;;
    mipsel|mipsle)
      printf 'mipsle\n'
      ;;
    mips)
      if [ -f /etc/openwrt_release ] && grep -Fq 'mipsel' /etc/openwrt_release 2>/dev/null; then
        printf 'mipsle\n'
        return 0
      fi
      if command -v od >/dev/null 2>&1 && [ -r /bin/sh ]; then
        endian=$(od -An -tx1 -j5 -N1 /bin/sh 2>/dev/null | tr -d ' \t\r\n')
        if [ "$endian" = "01" ]; then
          printf 'mipsle\n'
          return 0
        fi
      fi
      fail "unsupported big-endian mips architecture (only mipsle is published)"
      ;;
    *)
      fail "unsupported CPU architecture: $raw_arch (supported: amd64, arm64, mipsle)"
      ;;
  esac
}

download_file() {
  url=$1
  dest=$2
  if command -v curl >/dev/null 2>&1; then
    curl -fsSL --connect-timeout 15 -o "$dest" "$url" ||
      fail "download failed via curl: $url"
  elif command -v wget >/dev/null 2>&1; then
    wget -q -O "$dest" "$url" ||
      fail "download failed via wget: $url"
  else
    fail "neither curl nor wget is installed"
  fi
}

compute_sha256() {
  target_file=$1
  if command -v sha256sum >/dev/null 2>&1; then
    sha256sum "$target_file" | awk '{print $1}' | tr 'A-F' 'a-f'
  elif command -v shasum >/dev/null 2>&1; then
    shasum -a 256 "$target_file" | awk '{print $1}' | tr 'A-F' 'a-f'
  elif command -v openssl >/dev/null 2>&1; then
    openssl dgst -sha256 "$target_file" | awk '{print $NF}' | tr 'A-F' 'a-f'
  else
    fail "sha256sum or shasum is required to verify SHA256SUMS.txt"
  fi
}

build_download_base() {
  case "$VERSION" in
    latest)
      gh_base="https://github.com/${REPO}/releases/latest/download"
      ;;
    v*)
      gh_base="https://github.com/${REPO}/releases/download/${VERSION}"
      ;;
    [0-9]*)
      VERSION="v${VERSION}"
      gh_base="https://github.com/${REPO}/releases/download/${VERSION}"
      ;;
    *)
      gh_base="https://github.com/${REPO}/releases/download/${VERSION}"
      ;;
  esac

  if [ -n "$GITHUB_MIRROR" ]; then
    mirror_clean=${GITHUB_MIRROR%/}
    printf '%s/%s\n' "$mirror_clean" "$gh_base"
  else
    printf '%s\n' "$gh_base"
  fi
}

target_dir=$(resolve_install_dir)
target_bin="${target_dir}/${BIN_NAME}"

if [ "$UNINSTALL" -eq 1 ]; then
  if [ -f "$target_bin" ]; then
    rm -f "$target_bin"
    printf 'Removed %s\n' "$target_bin"
    printf 'Note: service units and secret files (if installed) were not deleted.\n'
  else
    printf '%s is not present; nothing to remove.\n' "$target_bin"
  fi
  exit 0
fi

os=$(detect_os)
arch=$(detect_arch)

if [ "$os" = "darwin" ] && [ "$arch" = "mipsle" ]; then
  fail "darwin/mipsle is not a valid target"
fi

artifact="${BIN_NAME}-${os}-${arch}"
base_url=$(build_download_base)
bin_url="${base_url}/${artifact}"
sums_url="${base_url}/SHA256SUMS.txt"

tmp_root=${TMPDIR:-/tmp}
work_dir=$(mktemp -d "${tmp_root%/}/magpie-install.XXXXXX")
stage_bin=""
cleanup() {
  rm -rf "$work_dir"
  if [ -n "$stage_bin" ] && [ -f "$stage_bin" ]; then
    rm -f "$stage_bin"
  fi
}
trap cleanup EXIT INT TERM

printf 'Downloading %s (%s)...\n' "$artifact" "$VERSION"
download_file "$bin_url" "${work_dir}/${artifact}"
download_file "$sums_url" "${work_dir}/SHA256SUMS.txt"

[ -s "${work_dir}/${artifact}" ] || fail "downloaded binary is empty"
[ -s "${work_dir}/SHA256SUMS.txt" ] || fail "downloaded SHA256SUMS.txt is empty"

expected_sha=$(
  awk -v name="$artifact" '
    {
      file = $2
      sub(/^\*/, "", file)
      if (file == name) {
        print $1
        exit
      }
    }
  ' "${work_dir}/SHA256SUMS.txt" | tr 'A-F' 'a-f'
)

[ -n "$expected_sha" ] || fail "checksum entry for ${artifact} not found in SHA256SUMS.txt"
case "$expected_sha" in
  *[!0-9a-f]*)
    fail "malformed SHA-256 digest in SHA256SUMS.txt for ${artifact}"
    ;;
esac
[ "${#expected_sha}" -eq 64 ] || fail "invalid SHA-256 digest length in SHA256SUMS.txt"

actual_sha=$(compute_sha256 "${work_dir}/${artifact}")
if [ "$actual_sha" != "$expected_sha" ]; then
  fail "SHA-256 mismatch for ${artifact} (expected ${expected_sha}, got ${actual_sha})"
fi

mkdir -p "$target_dir" || fail "cannot create directory ${target_dir}"
stage_bin="${target_dir}/.${BIN_NAME}.tmp.$$"
cp "${work_dir}/${artifact}" "$stage_bin" || fail "cannot write to ${target_dir} (try sudo or --dir ~/.local/bin)"
chmod 0755 "$stage_bin"
mv -f "$stage_bin" "$target_bin"
stage_bin=""

printf 'Installed %s (%s, SHA-256 verified) to %s\n' "$BIN_NAME" "$VERSION" "$target_bin"

case ":${PATH:-}:" in
  *":${target_dir}:"*)
    ;;
  *)
    printf 'PATH hint: export PATH="%s:$PATH"\n' "$target_dir"
    ;;
esac

printf 'Next step: magpie-adapter server install && magpie-adapter server status\n'
