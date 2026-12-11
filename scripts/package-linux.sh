#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$root"

echo "Bacons Helper OBS Companion root: $root"
cmake --version
ninja --version
pkg-config --version

# Use the SDK installed on this system or passed in via CMAKE_PREFIX_PATH.
cmake --preset ubuntu-x86_64 --fresh "$@" -DBH_OBS_INSTALL_LAYOUT=BUNDLE

cmake --build --preset ubuntu-x86_64 --parallel
rm -rf dist/linux-x86_64
mkdir -p dist
cmake --install build_x86_64 --prefix "$root/dist/linux-x86_64"

plugin="$root/dist/linux-x86_64/bacons-helper/bacons-helper.so"
locale="$root/dist/linux-x86_64/bacons-helper/data/locale/en-US.ini"
manifest="$root/dist/linux-x86_64/bacons-helper/data/manifest.json"

for required_file in "$plugin" "$locale" "$manifest"; do
  if [[ ! -f "$required_file" ]]; then
    find "$root/dist/linux-x86_64" -type f -print
    printf 'Expected bundle file was not staged: %s\n' "$required_file" >&2
    exit 1
  fi
done

# Show dynamic dependencies in CI so a bad link is obvious before packaging.
linked_libraries="$(ldd "$plugin")"
printf '%s\n' "$linked_libraries"
if [[ "$linked_libraries" == *"not found"* ]]; then
  echo 'The staged plugin has missing shared libraries.' >&2
  exit 1
fi

tar -C "$root/dist/linux-x86_64" -czf "$root/dist/bacons-helper-linux-x86_64.tar.gz" .
printf 'Created %s\n' "$root/dist/bacons-helper-linux-x86_64.tar.gz"
