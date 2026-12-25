# Environmental monitor on Zephyr RTOS (STM32 Nucleo-F030R8)

Real-time environmental monitor in C on Zephyr RTOS for an STM32F030R8
(ARM Cortex-M0, 64 KB flash, 8 KB RAM). Three threads read temperature,
humidity and light, share the data through a mutex and a semaphore, and
drive an alarm LED. A heartbeat-gated hardware watchdog, a DHT11 driver
with bounded waits and a stack sentinel cover the failure paths.

The repository includes unit tests, a simulation of the whole application,
and the logs they produce: see [Verification](#verification).

## Hardware

| Item | Detail |
|---|---|
| Board | STM32 Nucleo-F030R8 (STM32F030R8T6, Cortex-M0 up to 48 MHz) |
| Temperature / humidity | DHT11, single-wire, on PA1 (needs a pull-up; most modules have one) |
| Light | LDR in a voltage divider, ADC1 channel 0 on PA0 |
| Alarm output | on-board LED LD2, PA5 |
| Console | USART2 at 115200 baud (ST-LINK virtual COM port) |

## How it works

```mermaid
flowchart LR
    DHT["DHT thread<br/>every 2 s"] -- "temp, hum, heartbeat" --> S[("shared struct<br/>+ timestamps<br/>(mutex)")]
    LDR["LDR thread<br/>every 2 s"] -- "light, heartbeat" --> S
    DHT -. give .-> SEM(("data_ready<br/>semaphore"))
    LDR -. give .-> SEM
    SEM -. "take, 1 s timeout" .-> LED["LED thread"]
    S -- "coherent snapshot" --> LED
    LED -- "alarm rule" --> L["LED PA5"]
    LED -- "feed only if both<br/>heartbeats are under 6 s old" --> W["IWDG<br/>10 s timeout"]
```

- **Shared state.** The three values and the two heartbeat timestamps sit
  in one struct under one mutex, so the LED thread always takes a coherent
  snapshot. The 64-bit timestamps need the lock too: their writes are not
  atomic on a Cortex-M0.
- **Event-driven LED thread.** A binary semaphore (maximum count 1) wakes
  it when new data arrives; a 1 s timeout keeps it running if a producer
  stops. LED on above 28 °C, above 90 %RH, or above 3000 raw on the LDR.
- **Bounded DHT11 driver** ([src/dht11.c](src/dht11.c)). Every wait on the
  line is capped, so a read always returns within a known time, also with
  the sensor missing or the line stuck. Each failure has its own code.
- **Heartbeat-gated watchdog.** Each producer stamps a heartbeat at the end
  of every loop, on errors too: a flaky sensor must not reset the board,
  only a thread that stops running. The LED thread feeds the watchdog only
  while both heartbeats are recent, and otherwise lets it reset the board.
- **Stack sentinel.** The Cortex-M0 has no MPU, so `CONFIG_STACK_SENTINEL`
  checks a guard word at each context switch, and a fatal error hook
  ([src/fatal.c](src/fatal.c)) prints the cause before the watchdog resets.
- **Deadlines.** Each thread has a 200 ms deadline derived from the
  requirements (alarm within 3 s, watchdog served in time). A
  response-time analysis shows they hold
  ([docs/timing-analysis.md](docs/timing-analysis.md)), and the firmware
  checks every job against its deadline at run time.

## Verification

The board is no longer available, so everything below runs in simulation
or emulation. [docs/verification.md](docs/verification.md) has the method,
the details and the limits; [docs/test-results/](docs/test-results/) has
the raw logs.

| Test | Where | Result |
|---|---|---|
| DHT11 driver, 17 tests | native_sim and QEMU Cortex-M0 | all pass |
| Alarm, heartbeat and deadline logic, 10 tests | native_sim and QEMU Cortex-M0 | all pass |
| Stack sentinel on a Cortex-M0 | QEMU Cortex-M0 | overflow caught and reported |
| Whole application, 3 scenarios | native_sim | 34 of 34 log checks pass |
| Response-time analysis | `scripts/rta.py` | all deadlines met, worst R/D 62 % |
| Firmware build | nucleo_f030r8 | flash 32 %, RAM 83 % |

Highlights:

- **Every return code of the DHT11 driver** is triggered and checked. This
  found a bug in the first version: "no response" (-2) could never be
  returned, because of a post-decrement wrap in the timeout loop
  ([CHANGELOG](CHANGELOG.md)).
- **7874 stuck-line faults**, one per microsecond of the frame, low and
  high: no hang, no wrong value ever returned as valid, longest read
  23.96 ms against a bound of 38.33 ms, both in simulated time (on the
  board the bound is about 116 ms, see the timing analysis).
- **A watchdog bug the simulation could not show**, found by reading the
  driver: Zephyr started the STM32 watchdog at boot with a 100 ms timeout,
  so the board would have reset in a loop
  ([details](docs/verification.md#2-problems-found-in-the-first-version)).
- **Hang to watchdog reset, end to end.** With the DHT thread hung on
  purpose, the LED thread stops feeding and the watchdog resets the system
  15.49 s after the last heartbeat (expected: 15 s to 16 s); the next boot
  runs normally ([log](docs/test-results/sim-watchdog-reset-run.log)).
- **Sentinel limits, measured.** An overflow is caught as such when the
  stack is exceeded in small steps; inside a long call it overwrites the
  memory below the stack first and shows up as a CPU exception. Both end
  in the fatal hook and a watchdog reset.
- **Deadlines, analysed and monitored.** In the worst case for any
  behaviour of the DHT11 line, the response times are 124, 104 and 104 ms
  against 200 ms deadlines. An injected 500 ms overrun is reported by the
  deadline monitor, together with the job that had to wait behind it
  ([analysis](docs/timing-analysis.md)).

## Build and run

Needs a Zephyr workspace and the Zephyr SDK version that Zephyr release
names in `zephyr/SDK_VERSION`. Tested with Zephyr 4.2.0 (SDK 0.17.2) and
4.1.0 (SDK 0.17.0).

```sh
# Firmware for the board (the overlay in boards/ is applied automatically)
west build -b nucleo_f030r8 . && west flash

# The whole application in simulation, about 40 s of simulated time
west build -b native_sim/native/64 . -d build-sim
build-sim/zephyr/zephyr.exe --no-rt

# Same, with the DHT thread hanging at 36 s: watchdog reset, then reboot
west build -b native_sim/native/64 . -d build-hang -- -DEXTRA_CONF_FILE=conf/fault_hang.conf
build-hang/zephyr/zephyr.exe --no-rt

# Same, with one LDR job overrunning by 500 ms: deadline misses reported
west build -b native_sim/native/64 . -d build-overrun -- -DEXTRA_CONF_FILE=conf/fault_overrun.conf
build-overrun/zephyr/zephyr.exe --no-rt

# Unit tests
west twister -T tests -p native_sim/native/64 -p qemu_cortex_m0

# Response-time analysis (plain Python, no Zephyr needed)
python3 scripts/rta.py

# Everything above, with the results written to docs/test-results/
bash scripts/run_all.sh
```

## Repository layout

```
src/                 application
  main.c             threads, shared state, watchdog
  dht11.c, dht11.h   DHT11 driver (bounded waits, return codes)
  monitor_logic.c/h  alarm rule, heartbeat and deadline checks
  fatal.c            fatal error hook
  port/zephyr/       DHT11 hardware access on the board (GPIO)
boards/              devicetree overlays and board configs (Nucleo, native_sim)
conf/                fault-injection and timing-report build configs
sim/                 DHT11 bus simulator and the native_sim bench
tests/               unit tests (Ztest) and the stack sentinel test
scripts/             run_all.sh, simulation log checks, report helpers, rta.py
tools/legacy-check/  reruns the DHT11 checks on the first version's code
docs/                verification report, timing analysis, test results
.github/workflows/   CI: static analysis, first-version check, rta.py
```

### Reading order

1. `src/main.c`: start from `main()` at the end, then the three threads.
2. `src/monitor_logic.h` and `.c`: the decisions, a few lines each.
3. `src/dht11.h`, then `src/dht11.c`: the sensor protocol and the bounded
   waits. `src/port/zephyr/dht11_port.h` connects it to the GPIO.
4. `prj.conf` and `boards/nucleo_f030r8.*`: configuration and pins.
5. `docs/timing-analysis.md`, with `scripts/rta.py` next to it.
6. `docs/verification.md`, then `sim/` and `tests/`.

## Background

Course project for Dedicated Operating Systems (MSc in Electronic
Engineering), originally developed in a team of two: setting up Zephyr for
the board on Linux (West, CMake, Ninja, OpenOCD, GDB) and the application.
The application went from three `volatile` globals polled every 500 ms, to
the mutex and semaphore design, to the hardening described above.
