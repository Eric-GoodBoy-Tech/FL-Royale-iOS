#!/usr/bin/env bash
# Run the host tests with the same card data used by the iOS build.
set -euo pipefail
cd "$(dirname "$0")/.."
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
data="${CR_DATA_ROOT:-$HOME/fl-royale-ios-data}/product-data/native_runner/competitive"
manifest="$PWD/config/product-competitive-data.sha256"
(cd "$data" && shasum -a 256 -c "$manifest")
clang++ -std=c++17 tests/test_replay_navigation.cpp -o "$work/navigation"
"$work/navigation"
mkdir -p "$work/src/runtime"
cp -R src/runtime/python "$work/src/runtime/"
cp -R src/runtime/abi "$work/src/runtime/"
cp -R "$data" "$work/src/runtime/python/native_runner/data/"
ln -s "$PWD/src/probe" "$work/src/probe"
cp -R tests "$work/"
cd "$work"
python3 -m unittest discover -s tests -v
