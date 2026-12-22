#!/bin/sh
# Continuous software preview driven by a live remote Magpie adapter over SSH.
#
# Required environment:
#   MAGPIE_SSH          SSH target running magpie-adapter (e.g. root@router.lan)
#
# Optional environment:
#   MAGPIE_TOKEN_FILE   Bearer token path on remote host (default: /etc/magpie/display-token)
#   MAGPIE_REMOTE_URL   Adapter base URL on remote host (default: http://127.0.0.1:3470)
#   MAGPIE_INTERVAL     Seconds between refreshes (default: 15)
#   MAGPIE_ONCE         Set to 1 to render a single cycle and exit

set -eu

usage() {
  cat >&2 <<'EOF'
usage: MAGPIE_SSH=<user@host> sh tools/preview/live.sh [output-dir]

Required environment variables:
  MAGPIE_SSH          SSH destination of the adapter host (for example: root@router.lan)

Optional environment variables:
  MAGPIE_TOKEN_FILE   Remote display token file (default: /etc/magpie/display-token)
  MAGPIE_REMOTE_URL   Remote adapter loopback URL (default: http://127.0.0.1:3470)
  MAGPIE_INTERVAL     Poll interval in seconds (default: 15)
  MAGPIE_ONCE         Set to 1 to run one refresh and exit
EOF
  exit 2
}

if [ "${1:-}" = "-h" ] || [ "${1:-}" = "--help" ]; then
  usage
fi

if [ -z "${MAGPIE_SSH:-}" ]; then
  printf 'error: MAGPIE_SSH is required and must not be empty.\n\n' >&2
  usage
fi

repo=$(CDPATH='' cd -- "$(dirname -- "$0")/../.." && pwd)
cd "$repo"

out_dir=${1:-.pio/preview/live}
ssh_host=$MAGPIE_SSH
token_file=${MAGPIE_TOKEN_FILE:-/etc/magpie/display-token}
remote_url=${MAGPIE_REMOTE_URL:-http://127.0.0.1:3470}
interval=${MAGPIE_INTERVAL:-15}
once=${MAGPIE_ONCE:-0}
render=.pio/preview/render

case "$interval" in
  ''|*[!0-9]*|0)
    printf 'error: MAGPIE_INTERVAL must be a positive integer (got: %s)\n' "$interval" >&2
    exit 2
    ;;
esac

if [ ! -x "$render" ]; then
  printf 'error: %s not found; run "task preview:build" first.\n' "$render" >&2
  exit 1
fi

if ! command -v ssh >/dev/null 2>&1; then
  printf 'error: ssh client is required.\n' >&2
  exit 1
fi

mkdir -p "$out_dir"

# Reads the Bearer token strictly on the remote host and pipes it via curl stdin
# so the secret never appears in local files, environment, or process arguments.
fetch_endpoint() {
  endpoint=$1
  ssh -o BatchMode=yes -o ConnectTimeout=5 "$ssh_host" /bin/sh -s -- "$token_file" "$remote_url/$endpoint" <<'REMOTE'
set -eu
tok_path=$1
target_url=$2
token=$(cat "$tok_path")
printf 'header = "Authorization: Bearer %s"\n' "$token" |
  curl -q --config - --fail --silent --show-error --max-time 10 "$target_url"
REMOTE
}

while :; do
  work=$(mktemp -d "${TMPDIR:-/tmp}/magpie-live.XXXXXX")
  cleanup() {
    rm -rf "$work"
  }
  trap cleanup EXIT INT TERM

  if fetch_endpoint snapshot >"$work/snapshot" &&
     fetch_endpoint details >"$work/details" &&
     "$render" "$out_dir" --snapshot "$work/snapshot" --details "$work/details" &&
     python3 tools/preview/to_png.py "$out_dir"; then
    printf '[%s] live preview updated: %s/sheet.png\n' "$(date +%H:%M:%S)" "$out_dir"
    status=0
  else
    printf '[%s] warning: refresh failed; keeping previous preview\n' "$(date +%H:%M:%S)" >&2
    status=1
  fi

  cleanup
  trap - EXIT INT TERM

  if [ "$once" = "1" ]; then
    exit "$status"
  fi
  sleep "$interval"
done
