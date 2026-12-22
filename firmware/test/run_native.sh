#!/bin/sh
set -eu

script_dir=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
project_dir=$(CDPATH='' cd -- "$script_dir/../.." && pwd)
json_include="$project_dir/.pio/libdeps/nodemcuv2/ArduinoJson/src"

if [ ! -f "$json_include/ArduinoJson.h" ]; then
  printf '%s\n' 'ArduinoJson headers are missing; run `pio run` first to install dependencies.' >&2
  exit 1
fi

build_dir=$(mktemp -d "${TMPDIR:-/tmp}/magpie-firmware-test.XXXXXX")
cleanup() {
  for binary in "$build_dir"/*; do
    [ ! -f "$binary" ] || rm -f "$binary"
  done
  rmdir "$build_dir"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

# Linux PIE randomization can overlap GCC ASan shadow memory with 32-bit mmap
# entropy. Keep sanitizers enabled and fix only the test executable address;
# shared libraries and the rest of the host retain ASLR.
set --
if [ "$(uname -s)" = Linux ]; then
  set -- -fno-pie -no-pie
fi

for source in "$script_dir"/*_test.cpp; do
  [ -f "$source" ] || continue
  binary="$build_dir/$(basename "$source" .cpp)"
  "${CXX:-c++}" -std=c++17 -Wall -Wextra -Werror -pedantic \
    -DARDUINOJSON_USE_LONG_LONG=1 \
    -fsanitize=address,undefined -fno-omit-frame-pointer "$@" \
    -I "$project_dir/firmware/include" \
    -I "$json_include" \
    -I "$script_dir" \
    "$source" -o "$binary"
  "$binary"
done
