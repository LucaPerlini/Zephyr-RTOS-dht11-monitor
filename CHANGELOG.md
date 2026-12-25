# Changelog

## 2026-12-25: full review

### Fixed

- **The watchdog would have reset the board in a loop.** Zephyr's IWDG
  driver starts the watchdog at boot with a 100 ms timeout and then rejects
  the application's 10 s one, so nothing fed it. Fixed with
  `CONFIG_WDT_DISABLE_AT_BOOT=y` for the Nucleo, and a build-time check in
  `src/main.c`. Found by reading the driver; details in
  [docs/verification.md](docs/verification.md), section 2.
- Response-time analysis: the console timestamp grows with the uptime (up
  to 3 more characters per line), and the SysTick reload interrupt was not
  counted. The bounds grow by about 0.6 ms; every deadline still holds. The
  bound for the reset after a hang also added a feed interval, although the
  last feed comes before the heartbeat is stale: it is 19.3 s, not 20.4 s.
- The stack placement report left out the idle stack, and named the wrong
  neighbour for the main stack.
- `check_sim_logs.py` stopped with an exception on an empty log.
- Commands in the docs use `bash scripts/run_all.sh`: the scripts are not
  marked executable in the repository.

### Changed

- `run_all.sh` also regenerates `pre-fix-driver-check.txt`, from the first
  commit. CI also runs on pull requests.
- `CONFIG_UART_INTERRUPT_DRIVEN` removed: the console only uses polled
  output.
- Comments and docs: timeouts described as polling steps, limits that were
  missing (alarm on old values after a sensor failure, floating data pin,
  ADC sampling time), and a reading order in the README.

## 2026-12-04: deadlines and timing analysis

### Added

- Deadlines for the three threads (200 ms each, in `src/monitor_logic.h`),
  derived from the requirements in
  [docs/timing-analysis.md](docs/timing-analysis.md), with a response-time
  analysis (`scripts/rta.py`, constants read from the source).
- Run-time deadline monitor: every job is measured from its release, and
  a miss is reported on the console. `conf/timing_report.conf` prints the
  worst response times every 60 s, for measurement runs on the board.
- Fault injection `conf/fault_overrun.conf`: one LDR job overruns by
  500 ms, to show the monitor reporting it.

### Changed

- `CONFIG_TIMESLICE_SIZE=0` set explicitly. Zephyr 4.2 changed the default
  from 0 to 20 ms, which made equal-priority threads time-slice and let
  another thread interrupt the DHT11 bit-timing loop.
- Sleep periods in milliseconds (`DHT_PERIOD_MS`, `LDR_PERIOD_MS`,
  `LED_EVAL_TIMEOUT_MS`), so the analysis can read them.

## 2026-12-01: verification and fixes

Host-side tests and simulation of the first version found the problems
below. The evidence is in [docs/verification.md](docs/verification.md).

### Fixed

- **DHT11 return code -2 (no response) was never returned.** The start
  window was counted with `while (gpio_pin_get(...) == 1 && timeout--)`.
  When the count ran out, the post-decrement still ran and wrapped
  `timeout` to `UINT32_MAX`, so `if (!timeout) return -2;` never fired.
  A missing sensor was reported as -4. A late response (131 µs to 330 µs
  after the start edge, out of spec) was decoded one phase early, as a
  bit-shifted frame that the checksum then rejected (-3). The wait now
  uses the same bounded `wait_level()` as every other wait.
- **Checksum rule.** The datasheet defines byte 4 as the low 8 bits of the
  sum of bytes 0..3; the code compared the full sum. No effect with DHT11
  value ranges, where the sum stays below 256.
- **Build error.** `WDT_OPT_PAUSE_HALT_DEBUG` is not a Zephyr symbol; the
  option is `WDT_OPT_PAUSE_HALTED_BY_DBG`. The watchdog version did not
  compile. Also `void main` became `int main`, as Zephyr expects.
- **Devicetree overlay never applied.** `DoppioThread1.overlay` is not a
  name Zephyr picks up on its own, and it did not parse (`STM32_PIN` is not
  defined in an overlay). The application worked because the board's own
  devicetree already enables USART2, ADC1 on PA0 and the IWDG. Replaced by
  `boards/nucleo_f030r8.overlay`, which Zephyr applies automatically.

### Changed

- DHT11 driver moved from `main.c` to `src/dht11.c` / `src/dht11.h`, with
  named return codes (same values) and the timing limits in one place.
  Hardware access goes through `dht11_port.h`: Zephyr GPIO on the board, a
  simulated sensor in the tests and in native_sim.
- Alarm rule and heartbeat check moved to `src/monitor_logic.c`, so they
  can be unit tested.
- Devices come from the devicetree: `led0`, `watchdog0`, and `zephyr,user`
  (`dht11-gpios`, `io-channels` for the LDR). Pins are unchanged.
- `watchdog_init()` falls back to a plain setup when a watchdog does not
  support pausing under the debugger (the simulated one does not).
- Log lines carry the uptime, threads are named (`dht`, `ldr`, `led`).
- `CONFIG_UART_INTERRUPT_DRIVEN` moved to `boards/nucleo_f030r8.conf`;
  `CONFIG_ADC_STM32` dropped (enabled from the devicetree).

### Added

- `CONFIG_STACK_SENTINEL` and a fatal error hook (`src/fatal.c`) that
  prints the reason and the thread, then halts, so the watchdog resets.
- Fault injection for test builds: `conf/fault_hang.conf` makes the DHT
  thread hang, to exercise the heartbeat and watchdog path.
- native_sim build with a simulated bench (`sim/`): the whole application
  runs without the board, with scripted sensor values and faults.
- Unit tests (`tests/`), simulation log checks, `scripts/run_all.sh`, CI
  workflow, and `tools/legacy-check` to rerun the checks on the first
  version.
