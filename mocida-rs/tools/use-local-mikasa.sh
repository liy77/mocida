#!/usr/bin/env bash
# Builds against the Mikasa checkout named by MIKASA_SOURCE instead of GitHub.
# Writes .cargo/config.toml here, which Git ignores; cargo reads it when it runs inside mocida-rs.
set -eu
: "${MIKASA_SOURCE:?Set MIKASA_SOURCE to your Mikasa checkout.}"
root=$(cd "$MIKASA_SOURCE" && pwd)
here=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$here/.cargo"
{
  echo '[patch."https://github.com/liy77/mikasa"]'
  for crate in mikasa-syntax mui-syntax mikasa-managed; do
    echo "$crate = { path = \"$root/crates/$crate\" }"
  done
} >"$here/.cargo/config.toml"
echo "Mikasa: $root"
