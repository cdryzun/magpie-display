#!/bin/sh
# Structural repository hygiene guard (pstack: Encode Lessons in Structure).
#
# Verifies:
#   1. LICENSE declares MITNC-1.0 and LicenseRef-MITNC-1.0.
#   2. Tracked files (excluding this script) contain zero forbidden legacy,
#      credential, private-network, or proprietary-font strings.
#   3. Every tracked .sh file passes `sh -n`.
#   4. Every tracked .py file passes `python3 -m py_compile`.

set -eu

repo=$(CDPATH='' cd -- "$(dirname -- "$0")/../.." && pwd)
cd "$repo"

failures=0

fail() {
  printf 'CHECK FAIL: %s\n' "$1" >&2
  failures=$((failures + 1))
}

# 1. License structural check
if [ ! -f LICENSE ]; then
  fail "LICENSE file is missing"
else
  if ! grep -Fq 'MITNC-1.0' LICENSE; then
    fail "LICENSE is missing 'MITNC-1.0'"
  fi
  if ! grep -Fq 'LicenseRef-MITNC-1.0' LICENSE; then
    fail "LICENSE is missing 'LicenseRef-MITNC-1.0'"
  fi
fi

# 2. Forbidden string scan across all tracked files (excluding this guard script)
set -- \
  'treesir.pub' \
  'cpinnov' \
  '10.192.' \
  '10.16.' \
  'CP123456CP' \
  'STHeiti' \
  'usbserial-3110' \
  'lv_arduino' \
  'NetData' \
  'Nezha'

for pattern in "$@"; do
  if git grep -I -n -F -e "$pattern" -- . ':!tools/scripts/check_repo.sh' >/dev/null 2>&1; then
    printf 'CHECK FAIL: forbidden string "%s" found in tracked files:\n' "$pattern" >&2
    git grep -I -n -F -e "$pattern" -- . ':!tools/scripts/check_repo.sh' >&2 || true
    failures=$((failures + 1))
  fi
done

# 3. Shell syntax check on all tracked .sh scripts
sh_list=$(mktemp "${TMPDIR:-/tmp}/magpie-check-sh.XXXXXX")
py_list=$(mktemp "${TMPDIR:-/tmp}/magpie-check-py.XXXXXX")
pycache_dir=$(mktemp -d "${TMPDIR:-/tmp}/magpie-pycache.XXXXXX")
cleanup() {
  rm -f "$sh_list" "$py_list"
  rm -rf "$pycache_dir"
}
trap cleanup EXIT INT TERM

{
  git ls-files | grep '\.sh$' || true
  for extra_sh in scripts/*.sh tools/scripts/*.sh tools/preview/*.sh; do
    [ -f "$extra_sh" ] && printf '%s\n' "$extra_sh"
  done
} | sort -u >"$sh_list"
sh_checked=0
while IFS= read -r script_path; do
  [ -n "$script_path" ] || continue
  [ -f "$script_path" ] || continue
  if ! sh -n "$script_path"; then
    fail "sh -n failed for $script_path"
  fi
  sh_checked=$((sh_checked + 1))
done <"$sh_list"

# 4. Python syntax compilation check on all tracked .py scripts
git ls-files | grep '\.py$' >"$py_list" || true
py_checked=0
while IFS= read -r py_path; do
  [ -n "$py_path" ] || continue
  [ -f "$py_path" ] || continue
  if ! PYTHONPYCACHEPREFIX="$pycache_dir" python3 -m py_compile "$py_path"; then
    fail "python3 -m py_compile failed for $py_path"
  fi
  py_checked=$((py_checked + 1))
done <"$py_list"

if [ "$failures" -ne 0 ]; then
  printf 'check_repo: %d check(s) failed.\n' "$failures" >&2
  exit 1
fi

# 4. Ensure platformio.ini passes -Ifirmware/include globally so TFT_eSPI.cpp consumes tft_setup.h.
if ! grep -Eq '^[[:space:]]*-Ifirmware/include([[:space:]]|$)' platformio.ini; then
  printf 'check_repo: FAIL platformio.ini must pass -Ifirmware/include in build_flags for TFT_eSPI.cpp\n' >&2
  exit 1
fi

printf 'check_repo: OK (LICENSE MITNC-1.0, 0 forbidden strings, %d .sh, %d .py verified)\n' \
  "$sh_checked" "$py_checked"
