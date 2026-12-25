#!/usr/bin/env bash
# Check the DHT11 code of the first version against the bus simulator.
# Usage: bash tools/legacy-check/run.sh path/to/old/src/main.c
# For example, with the original version committed first:
#   git show <first-commit>:src/main.c > /tmp/old_main.c
#   bash tools/legacy-check/run.sh /tmp/old_main.c
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SIM="$HERE/../../sim"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

python3 "$HERE/extract.py" "$1" "$TMP/dht_extracted.c"
gcc -std=c11 -O2 -Wall -Wextra -I"$HERE" -I"$SIM" -o "$TMP/check" \
    "$HERE/legacy_runner.c" "$TMP/dht_extracted.c" "$SIM/dht11_sim.c"
"$TMP/check"
