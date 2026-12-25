# Verification

What was tested, how, what it found, and what it does not cover. Every
number here comes from the files in [test-results/](test-results/), which
`scripts/run_all.sh` regenerates, except the Zephyr 4.1.0 row in section 7
(a separate run).

The board is no longer available, so nothing here is a hardware
measurement: the evidence comes from simulation and emulation, and section
8 lists what that leaves out.

## 1. Method

**DHT11 bus simulator** (`sim/dht11_sim.c`). The single-wire protocol is
simulated at the level the driver sees it: the line level as a function of
time. The sensor timeline starts at the rising edge of the host's start
signal (response 80 µs low / 80 µs high, then 40 bits of 50 µs low plus
27 µs or 70 µs high). Time is virtual: it moves only when the driver reads
the line or waits, so results are exact and repeatable. Faults: sensor
absent, line stuck low or high from any instant, any timing changed,
extra cost per line read. A hang limit catches a read that never returns.

**Port layer.** `src/dht11.c` reaches the hardware only through
`dht11_port.h`: Zephyr GPIO on the board (`src/port/zephyr`), the simulator
in the tests (`tests/dht11/port`) and in native_sim (`sim/`). The driver
code is the same in all three builds.

**Platforms.** Unit tests run with Zephyr's Ztest under twister on
`native_sim/native/64` and on `qemu_cortex_m0` (a Cortex-M0 like the
STM32F030, emulated). The whole application runs on `native_sim` with a
scripted bench (`sim/bench.c`): DHT11 values and faults, LDR level on the
emulated ADC, LED read back from the emulated GPIO, and a counter-based
watchdog that restarts the simulated SoC on expiry.

## 2. Problems found in the first version

| # | Problem | Effect | Evidence |
|---|---|---|---|
| 1 | Return code -2 unreachable | Missing sensor reported as -4; late response decoded one phase early | [pre-fix-driver-check.txt](test-results/pre-fix-driver-check.txt) |
| 2 | Checksum compared the full byte sum | Valid frames with sum > 255 rejected; never happens with DHT11 ranges | same file, and `test_regression_checksum_low_byte` |
| 3 | `WDT_OPT_PAUSE_HALT_DEBUG` does not exist | The watchdog version did not compile | build with Zephyr 4.1.0 and 4.2.0 |
| 4 | Overlay never applied, and did not parse | None in practice: the board devicetree already had what was needed | build log |
| 5 | Watchdog started at boot by Zephyr's driver, with a 100 ms timeout | The board would reset about every 100 ms | driver source and disassembly, see below |

**1. Return code -2.** The start window was counted in the loop condition:

```c
uint32_t timeout = 100;
while (gpio_pin_get(dht_gpio_dev, DHT_PIN) == 1 && timeout--) k_busy_wait(1);
if (!timeout) return -2;
```

When the line stays high, the last evaluation of `timeout--` sees 0, ends
the loop, and still decrements: `timeout` wraps to `UINT32_MAX` and the
check is false. The read goes on, finds the line already high, and fails
later with -4. With the sensor answering late (131 µs to 330 µs after the
start edge, out of spec), the driver started decoding one phase early and
read a bit-shifted frame. Checked on every value pair (H 0..99, T 0..50),
the checksum rejected all 5100 shifted frames, so no wrong value got
through, but the error was -3 instead of -2.

Result on the first version: 7 of the 8 documented return-code cases
behave as documented. The fix uses the bounded `wait_level()` that every
other wait already used; `test_code_2_no_response` and
`test_regression_late_response_is_no_response` cover it.

**5. Watchdog started at boot.** Found by reading the driver, on
2026-12-25; it was present in every version with a watchdog. Unless
`CONFIG_WDT_DISABLE_AT_BOOT` is set, `wdt_iwdg_stm32.c` starts the IWDG
during the boot with `CONFIG_IWDG_STM32_INITIAL_TIMEOUT` (100 ms). The
chain that follows:

1. the driver already holds a timeout, so `wdt_install_timeout()` in
   `watchdog_init()` returns `-ENOMEM`;
2. the application prints a warning, leaves `wdt_channel_id` negative and
   never feeds;
3. the IWDG cannot be stopped once started, so it resets the board about
   100 ms after the boot, again and again.

No test here could show it: the simulation uses another watchdog driver,
and QEMU has no STM32 watchdog. The fix is one line in
`boards/nucleo_f030r8.conf`, and a `BUILD_ASSERT` in `src/main.c` stops
the build if the option is ever lost. It is checked on the driver source of
Zephyr 4.1.0 and 4.2.0 and on the disassembly of the firmware, not on a
board.

## 3. DHT11 driver: unit tests

17 test cases, passing on both platforms
([unit-tests-native_sim.log](test-results/unit-tests-native_sim.log),
[unit-tests-qemu_cortex_m0.log](test-results/unit-tests-qemu_cortex_m0.log)).

**Return codes.** One test per code, plus regression tests for problems 1
and 2.

| Code | Meaning | Injected condition |
|---|---|---|
| 0 | OK | valid frame, values checked |
| -1 | GPIO not ready | device not ready |
| -2 | no response | sensor absent; response 150 µs after the start edge |
| -3 | checksum mismatch | checksum byte corrupted |
| -4 | response edge timeout | line stuck low in the 80 µs low; stuck high in the 80 µs high |
| -5 | bit edge timeout | line stuck low in bit 17; stuck high in a '1' bit |

**All value pairs.** 6161 frames (H 0..100 %, T 0..60 °C, decimal bytes
non-zero) decode exactly.

**Stuck-line faults at every microsecond.** The line is forced low (or
high) from each instant between the start edge and 100 µs after the frame
ends: 3937 positions each.

| Fault | 0, data correct | -2 | -3 | -4 | -5 | Hangs | Wrong data |
|---|---|---|---|---|---|---|---|
| stuck low | 175 | 0 | 45 | 111 | 3606 | 0 | 0 |
| stuck high | 150 | 31 | 0 | 160 | 3596 | 0 | 0 |

0 means the fault came after the last sample: the frame was already
complete and correct. -3 with the line stuck low means the last bit was
corrupted and the checksum caught it.

**Bounded read time.** Every wait is capped, so one read is bounded by
20 ms (start signal) + 30 µs + 100 µs + 2 × 200 µs + 40 × (2 × 200 µs +
45 µs) = 38.33 ms at 1 µs per polling iteration, which is the simulator's
virtual time. Counted in iterations, which does not depend on the MCU
speed: at most 16623 line reads. The longest read in the fault sweeps took
23.96 ms and 2226 reads. On the board an iteration takes about 5.7 µs, so
the bound there is longer: 20 ms plus 96 ms
([timing-analysis.md](timing-analysis.md), section 4).

**Response delay.** The host listens from 30 µs to 130 µs after the start
edge. A response at 0 µs to 130 µs decodes; a later one is reported as -2.
2096 decoded, 4320 reported as -2, none decoded wrongly (16 frames, delays
0 µs to 400 µs).

**Bit timing margins.** Every frame still decodes with a '0' high pulse
up to 45 µs (datasheet 26 µs to 28 µs), a '1' high pulse from 46 µs to
245 µs (datasheet 70 µs), and a bit low phase up to 200 µs (datasheet
50 µs). The sample point at 45 µs after the rising edge splits '0' and '1'.

**Polling overhead.** On the MCU each polling iteration costs more than the
1 µs busy wait (GPIO read and call overhead), which delays edge detection
and the sample point. Decoding stays correct with up to 12 µs of extra
time per iteration. The cost on the STM32F030 is estimated at 5.7 µs in
total, not measured.

## 4. Decision logic: unit tests

10 test cases on both platforms. The alarm rule (LED on above 28 °C, above
90 %RH or above 3000 raw) is checked at each boundary and exhaustively on
262144 combinations. The heartbeat check (stale at 6000 ms) is checked at
its boundary, and one stale producer alone must stop the watchdog feed.
The deadline check is tested at its boundary (a response equal to the
deadline meets it) and with uptimes of 40 days.

## 5. Whole application in simulation

[sim-normal-run.log](test-results/sim-normal-run.log) and
[sim-watchdog-reset-run.log](test-results/sim-watchdog-reset-run.log) are
the console output of the application, unchanged except for the DHT11
port, running on native_sim. `scripts/check_sim_logs.py` checks them:
24 of 24 checks pass for these two runs, with no deadline miss reported
([sim-checks.txt](test-results/sim-checks.txt); the 10 further checks
there belong to the overrun test in
[timing-analysis.md](timing-analysis.md)).

**Normal run (42 s).** The LED follows each alarm step (LDR covered,
sensor warmed to 30 °C, breath to 93 %RH) within one 2 s sampling period
and makes no other change. With the DHT11 data wire disconnected for 6 s,
each read returns -2, the LDR thread keeps its 2 s period, nothing resets,
and readings come back on reconnection.

**Hang run.** `conf/fault_hang.conf` makes the DHT thread block forever at
36 s. Timeline from the log:

| Time | Event |
|---|---|
| 34.710 s | last DHT reading; its heartbeat is stamped right after |
| 36.720 s | DHT thread hangs |
| about 40.2 s | last feed (the LED thread wakes at least once per second) |
| 40.710 s | heartbeat 6 s old: from here the LED thread no longer feeds |
| 50.200 s | watchdog expires, 10 s after the last feed: SoC reset |
| boot 2 | normal readings again |

Expected gap from last heartbeat to reset: 6 s minus up to one 1 s wake-up
period, plus 10 s, so 15 s to 16 s. Measured: 15.49 s. The LDR thread kept
running until the reset, so the reset comes from the heartbeat logic
deciding to stop feeding, not from a frozen system.

## 6. Stack sentinel on a Cortex-M0

`CONFIG_STACK_SENTINEL` writes a guard word at the end of each thread stack
and checks it at each context switch. Tested on `qemu_cortex_m0` with the
same 1024-byte stack and thread name as the LDR thread, and with the
application's fatal hook (`src/fatal.c`):

| Variant | How the stack is exceeded | Reported |
|---|---|---|
| stepwise | 80 bytes per level, a context switch after each | `FATAL: stack overflow (reason 2) in thread ldr` |
| inside a long call | the stack runs out inside `printk` | `FATAL: CPU exception (reason 0) in thread ldr` |

Both are deterministic over repeated runs. In the second case the overflow
wrote over the memory below the stack (here the kernel state in `.bss`)
before the next check, and the crash came first. The sentinel detects an
overflow after it happened; without an MPU nothing stops the write.

On the real firmware the layout is the same kind
([firmware-nucleo_f030r8.txt](test-results/firmware-nucleo_f030r8.txt)):
`led_stack` sits directly on top of `.bss`, with the kernel state 64 bytes
below; `ldr_stack` overflows into the top of `led_stack`, where the LED
thread keeps its saved context; `dht_stack` into `ldr_stack`.

What this means for the design: stack sizing with margin is the real
protection. The sentinel and the fatal hook make an overflow visible in
the common case, and a sentinel report, a CPU exception or a hang all end
with the watchdog no longer fed and a reset. An overflow that corrupts data
without a crash, before the next sentinel check, is not covered.

## 7. Firmware build

| Zephyr (SDK) | Flash | RAM | Unit tests | Simulation checks |
|---|---|---|---|---|
| 4.2.0 (0.17.2) | 20996 B of 64 KB (32.0 %) | 6792 B of 8 KB (82.9 %) | 56 of 56 | 34 of 34 |
| 4.1.0 (0.17.0) | 20616 B of 64 KB (31.5 %) | 6608 B of 8 KB (80.7 %) | 56 of 56 | 31 of 31, 1 skipped |

The files in `test-results/` come from the 4.2.0 run. On 4.1.0 the
simulated reset ends the process (native_sim can restart only from 4.2), so
the second-boot check is skipped; the reset itself and its timing are the
same. Each Zephyr release needs the SDK it names in `zephyr/SDK_VERSION`:
with a newer SDK, 4.1.0 does not build for ARM (picolibc lock types).

Timing (deadlines, response-time analysis, run-time deadline monitor) is
covered in [timing-analysis.md](timing-analysis.md).

## 8. Not covered

- Real timing on the STM32F030: cost of a polling iteration, interrupt
  latency during a read, LSI accuracy of the IWDG (the 10 s timeout varies
  with the LSI frequency).
- The STM32 watchdog (IWDG) and its Zephyr driver: checked by reading the
  code only (section 2, problem 5). The first thing to check on a board is
  that it runs for more than 10 s without a reset.
- Electrical behaviour. The host drives the line high for 30 µs at the end
  of the start signal while the sensor may already pull it low (it answers
  20 µs to 40 µs after the edge). Releasing the line instead (input, with
  the pull-up) would avoid the overlap; not changed, because it cannot be
  verified without the board.
- A disconnected sensor on the board. The firmware does not enable the
  internal pull-up. If the only pull-up is on the DHT11 module, unplugging
  the module leaves PA1 floating, and the error may be other than -2.
- The STM32 ADC and the LDR divider: in simulation the LDR value is set
  directly. The overlay uses the shortest sampling time
  (`ADC_ACQ_TIME_DEFAULT`, 1.5 ADC cycles), which suits a low-impedance
  source; a divider of several kΩ may need a longer one to read correctly.
- Old values after a sensor failure. While the DHT11 reads fail, the alarm
  rule keeps using the last good temperature and humidity; the only sign is
  the error line on the console.
- Peak stack use per thread on the board. With the hardware, build with
  `CONFIG_INIT_STACKS=y` and `CONFIG_THREAD_ANALYZER=y` to measure it.

## 9. Reproducing

```sh
export ZEPHYR_BASE=~/zephyrproject/zephyr
bash scripts/run_all.sh                        # everything, writes docs/test-results/
west twister -T tests -p native_sim/native/64  # unit tests only

# The first version's DHT11 code under the same simulator
git show $(git rev-list --max-parents=0 HEAD):src/main.c > /tmp/first_main.c
bash tools/legacy-check/run.sh /tmp/first_main.c
```
