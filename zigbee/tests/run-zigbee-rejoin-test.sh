#!/bin/sh
# Host test for the Zigbee commissioning/leave logic.
# Usage: run-zigbee-rejoin-test.sh <component dir that holds zigbee_esp32.cpp>
# The functions under test are cut out of the real firmware source, so the test cannot drift from what is flashed.
set -eu
src_dir=${1:?usage: $0 <components/zigbee dir>}
here=$(cd "$(dirname "$0")" && pwd)
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
awk '/^void ZigbeeComponent::schedule_commissioning_/{p=1} /^void load_zb_event/{p=0} p' \
  "$src_dir/zigbee_esp32.cpp" >"$out/zigbee_handler.inc"
test -s "$out/zigbee_handler.inc"
c++ -std=c++17 -Wall -Wno-unused-function -I"$out" -I"$src_dir" "$here/test-zigbee-rejoin.cpp" -o "$out/test-zigbee-rejoin"
"$out/test-zigbee-rejoin"
