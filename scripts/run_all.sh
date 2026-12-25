#!/usr/bin/env bash
# Build the firmware, run every test and the simulated system scenarios,
# and write the results to docs/test-results/.
#
# Needs ZEPHYR_BASE, west, and the Zephyr SDK (ARM toolchain and host
# tools, for QEMU). Exits non-zero if anything fails.
#
#   bash scripts/run_all.sh                     results in docs/test-results/
#   OUT=/tmp/results bash scripts/run_all.sh    results somewhere else

set -euo pipefail

APP="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="${OUT:-$APP/docs/test-results}"
WORK="${WORK:-$APP/build-all}"
: "${ZEPHYR_BASE:?set ZEPHYR_BASE to your zephyr directory}"

mkdir -p "$OUT" "$WORK"
status=0

echo "== 1/6 Firmware build: nucleo_f030r8"
if west build -p always -b nucleo_f030r8 -d "$WORK/nucleo" "$APP" > "$WORK/nucleo.log" 2>&1; then
    python3 "$APP/scripts/report.py" firmware "$WORK/nucleo.log" \
        "$WORK/nucleo/zephyr/zephyr.elf" > "$OUT/firmware-nucleo_f030r8.txt"
    grep -E "FLASH:|RAM:" "$WORK/nucleo.log"
else
    tail -30 "$WORK/nucleo.log"
    status=1
fi
ZEPHYR_VERSION="$(sed -n 's/.*Zephyr version: \([^ ]*\).*/\1/p' "$WORK/nucleo.log" | head -1)"

echo "== 2/6 Unit tests (twister): native_sim/native/64 and qemu_cortex_m0"
rm -rf "$WORK/twister"
python3 "$ZEPHYR_BASE/scripts/twister" -T "$APP/tests" \
    -p native_sim/native/64 -p qemu_cortex_m0 -O "$WORK/twister" \
    > "$WORK/twister.log" 2>&1 || status=1
grep -E "executed test (configurations|cases)" "$WORK/twister.log" || tail -20 "$WORK/twister.log"
cp "$WORK/twister/twister_report.xml" "$OUT/twister-report.xml"
python3 "$APP/scripts/report.py" unitlog "$WORK/twister" native_sim_native_64 \
    > "$OUT/unit-tests-native_sim.log"
python3 "$APP/scripts/report.py" unitlog "$WORK/twister" qemu_cortex_m0_nrf51822 \
    > "$OUT/unit-tests-qemu_cortex_m0.log"

echo "== 3/6 System simulation: native_sim (normal run, hang -> watchdog reset, overrun)"
west build -p always -b native_sim/native/64 -d "$WORK/sim" "$APP" \
    > "$WORK/sim.log" 2>&1 || { tail -30 "$WORK/sim.log"; status=1; }
west build -p always -b native_sim/native/64 -d "$WORK/sim_hang" "$APP" \
    -- -DEXTRA_CONF_FILE="$APP/conf/fault_hang.conf" \
    > "$WORK/sim_hang.log" 2>&1 || { tail -30 "$WORK/sim_hang.log"; status=1; }
west build -p always -b native_sim/native/64 -d "$WORK/sim_overrun" "$APP" \
    -- -DEXTRA_CONF_FILE="$APP/conf/fault_overrun.conf" \
    > "$WORK/sim_overrun.log" 2>&1 || { tail -30 "$WORK/sim_overrun.log"; status=1; }
# --no-rt: run the simulated clock as fast as possible
(unset ENV_MONITOR_SIM_BOOT; timeout 300 "$WORK/sim/zephyr/zephyr.exe" --no-rt) \
    > "$OUT/sim-normal-run.log" 2>&1 || status=1
# Exit code not used here: before Zephyr 4.2 the simulated reset ends the
# process with an error. The log checks below decide.
(unset ENV_MONITOR_SIM_BOOT; timeout 300 "$WORK/sim_hang/zephyr/zephyr.exe" --no-rt) \
    > "$OUT/sim-watchdog-reset-run.log" 2>&1 || true
(unset ENV_MONITOR_SIM_BOOT; timeout 300 "$WORK/sim_overrun/zephyr/zephyr.exe" --no-rt) \
    > "$OUT/sim-overrun-run.log" 2>&1 || status=1
python3 "$APP/scripts/check_sim_logs.py" "$OUT/sim-normal-run.log" \
    "$OUT/sim-watchdog-reset-run.log" "$OUT/sim-overrun-run.log" \
    > "$OUT/sim-checks.txt" || status=1
tail -1 "$OUT/sim-checks.txt"

echo "== 4/6 Response-time analysis"
python3 "$APP/scripts/rta.py" > "$OUT/timing-analysis.txt" || status=1
tail -1 "$OUT/timing-analysis.txt"

echo "== 5/6 First version's DHT11 code under the same simulator"
# The first commit of the repository is the version with the bugs. Its check
# is expected to fail one of the 8 return codes, so the exit code is not used.
FIRST="$(git -C "$APP" rev-list --max-parents=0 HEAD 2>/dev/null | tail -1 || true)"
if [ -n "$FIRST" ] && git -C "$APP" show "$FIRST:src/main.c" 2>/dev/null \
        | grep dht_read_real > /dev/null; then
    git -C "$APP" show "$FIRST:src/main.c" > "$WORK/first_main.c"
    bash "$APP/tools/legacy-check/run.sh" "$WORK/first_main.c" \
        > "$OUT/pre-fix-driver-check.txt" || true
    tail -1 "$OUT/pre-fix-driver-check.txt"
    grep -q "RESULT: 7 of 8" "$OUT/pre-fix-driver-check.txt" || status=1
else
    echo "skipped: the first version is not in this git history"
fi

echo "== 6/6 Summary"
python3 "$APP/scripts/report.py" summary "$WORK/twister/twister.json" \
    "$OUT/sim-checks.txt" "$OUT/firmware-nucleo_f030r8.txt" "$ZEPHYR_VERSION" \
    "$OUT/timing-analysis.txt" > "$OUT/summary.md"
sed -n '/^| Test/,/^$/p' "$OUT/summary.md"

[ "$status" -eq 0 ] && echo "ALL PASSED" || echo "SOMETHING FAILED (see above)"
exit "$status"
