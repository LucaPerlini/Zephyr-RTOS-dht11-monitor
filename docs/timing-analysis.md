# Timing analysis

Deadlines for the three threads, derived from the application's
requirements, and the analysis that shows they are met. The numbers come
from [test-results/timing-analysis.txt](test-results/timing-analysis.txt),
produced by `scripts/rta.py`, which reads its constants from the source.
The firmware also checks every deadline at run time (section 9).

## 1. How the threads are scheduled

Zephyr uses fixed-priority preemptive scheduling: the highest-priority
ready thread runs. The image has five threads: `main` (priority 0, exits
after the start-up), `idle`, and the three application threads, all at
priority 5. There is no work-queue or logging thread.

Time slicing is off (`CONFIG_TIMESLICE_SIZE=0` in `prj.conf`), so threads
of equal priority never preempt each other: a job runs until it blocks
(sleep, semaphore, mutex), then the next ready thread runs, in arrival
order. Only interrupts preempt a job. Zephyr 4.2 changed the default slice
from 0 to 20 ms, so the value is set explicitly; `scripts/rta.py` refuses
to run if it is not 0.

Why this policy: the DHT11 read samples each bit about 45 µs after its
rising edge, so the polling loop must not be suspended for tens of
microseconds. With equal priorities and no slicing, no other thread can
interrupt it. The cost is blocking: a long job delays the other two. The
analysis below bounds that delay.

**Rate monotonic / deadline monotonic.** Both producers have T = 2 s and
all three deadlines are 200 ms, so rate monotonic and deadline monotonic
both give equal priorities: the current assignment is the deadline
monotonic one, with ties. Section 10 looks at giving the LED thread a
higher priority.

## 2. Requirements and deadlines

The requirements are chosen for this application; the deadlines follow
from them.

| Requirement | Why | Derived constraint |
|---|---|---|
| R1. An out-of-range value is shown on the LED within 3 s (reads succeeding) | slow environmental changes, 2 s sampling | T + 2 D_producer + D_led ≤ 3 s |
| R2. The watchdog is fed before its shortest timeout | no reset in normal operation | feed interval < 8 s (the 10 s timeout is 8 s if the LSI runs at 50 kHz) |
| R3. No false watchdog trip, sensors faulty or not | the heartbeat must stay fresh | heartbeat age < 6 s |
| R4. A stuck producer thread leads to a reset within 25 s | fault reaction | 6 s + 13.3 s (10 s timeout with the LSI at 30 kHz) ≤ 25 s |
| R5. DHT11 protocol | datasheet | start signal ≥ 18 ms; sample inside the '1' pulse |

R1 in detail: a change that happens just after a sample waits for the next
one. With relative sleeps, the next release is 2 s after the end of the
current job, so the next publish comes at most T + 2R after the change,
and the LED follows within D_led. With D_producer = D_led = 200 ms:
2 s + 0.4 s + 0.2 s = 2.6 s ≤ 3 s. So if every job meets its deadline, R1
holds; with the computed response times the bound is 2.35 s. This assumes
that the read succeeds. A failed read publishes nothing, so each one adds
another period (about 2.1 s) before the LED can follow.

**Deadlines** (`src/monitor_logic.h`):

| Thread | Release | Deadline | Measured from → to |
|---|---|---|---|
| dht | sleep of 2 s ends | 200 ms | release → reading published and heartbeat stamped |
| ldr | sleep of 2 s ends | 200 ms | release → reading published and heartbeat stamped |
| led | a producer publishes (semaphore), or 1 s timeout | 200 ms | oldest unhandled publish → LED and watchdog updated |

The producers sleep a fixed 2 s after each job, so they are sporadic tasks
with a minimum inter-arrival time of 2 s (the real period is 2 s + R). The
response-time analysis for sporadic tasks uses that minimum, so T = 2 s.

## 3. Task model

| Thread | T | D | C, sensor in spec | C, bound | Self-suspension |
|---|---|---|---|---|---|
| dht | 2000 ms | 200 ms | 8.93 ms | 100.07 ms | 20.1 ms start signal |
| ldr | 2000 ms | 200 ms | 3.62 ms | 3.62 ms | ADC conversion, 0.02 ms |
| led | on publish, ≥ 1 per s | 200 ms | 0.20 ms | 0.20 ms | none |

"Bound" is the worst case for any behaviour of the DHT11 line, including a
broken sensor whose edges arrive just before every timeout. Both
producers suspend themselves once inside a job (the DHT11 start signal is
a sleep; the ADC read waits on a semaphore for the end-of-conversion
interrupt), which matters for blocking (section 6).

## 4. Execution times

There was no board to measure on, so C comes from the code and from the
UART speed. Each term:

**Console output** dominates. `printk` writes to the UART by polling, so
the CPU waits for every character: 10 bits at 115200 baud = 86.8 µs, and
each `\n` is sent as `\r\n`. The timestamp grows with the uptime, up to 14
characters. The longest lines are then 44 characters for the DHT thread
(3.82 ms) and 40 for the LDR thread (3.47 ms). Not included: the
`DEADLINE MISS` line, printed only after a deadline is already missed, and
the periodic report of `conf/timing_report.conf` (up to about 9 ms in the
LED thread, measurement builds only).

**DHT11 frame, sensor in spec.** The read busy-waits for the whole
waveform: 30 µs host high, response within 40 µs, 80 + 80 µs, 40 bits of
50 µs low plus up to 70 µs high. At most 5.01 ms.

**DHT11 frame, bound.** The timeouts in `src/dht11.h` count polling
iterations, not microseconds. Each wait does one GPIO read and one
`k_busy_wait(1)` per iteration, so a "200 µs" timeout lasts 200 × t_iter.
Cost of one iteration, counted on the disassembly of the firmware
(Cortex-M0 instruction timings, 1 flash wait state at 48 MHz):

| Part | Cycles |
|---|---|
| loop bookkeeping in `wait_level()` | ~20 |
| `gpio_pin_get()` down to the IDR read in `gpio_stm32_port_get_raw()` | ~54 |
| `k_busy_wait(1)`: two `sys_clock_cycle_get_32()` calls of ~77 cycles (SysTick reads under an interrupt lock); after the second, more than 48 cycles have passed | ~182 |
| flash wait state on ~15 taken branches and calls | ~15 |
| **total** | **~275, t_iter ≈ 5.7 µs** |

So "200 µs" is about 1.1 ms in real time. The frame bound is 16500
iterations (100 + 2 × 200 + 40 × 2 × 200) × 5.7 µs, plus 40 sample delays
of about 49 µs: 96.15 ms.

**Smaller terms.** LDR ADC read 0.05 ms; per-job overhead (mutex,
semaphore, uptime reads, deadline check, context switch) 0.1 ms; whole LED
job 0.2 ms. Interrupts: the kernel is tickless, so the timer interrupt
fires only when a timeout expires or when the 24-bit SysTick has to be
reloaded, every 349 ms at 48 MHz. With the ADC interrupt that is at most 8
interrupts while one job is pending, about 10 µs each.

## 5. Utilization and the Liu & Layland bound

U = Σ C/T, counting the LED thread at up to 4 releases per 2 s:

| Case | U | Liu & Layland, n = 3 |
|---|---|---|
| sensor in spec | 0.67 % | 78.0 % |
| bound | 5.22 % | 78.0 % |

U is far below the bound, but the bound assumes preemptive rate-monotonic
scheduling with D = T, no blocking and no self-suspension, and none of
that holds here. The response-time analysis decides instead.

## 6. Response-time analysis

With no preemption between the threads, a job waits for the jobs that
are ahead of it in the ready queue instead of being preempted by
higher-priority work. At most one job of each thread is ever pending (2 s
periods; the LED semaphore has a maximum count of 1), so:

    R_i = S_i + C_i + Σ_j n_ij · C_j + n_isr · C_isr

- S_i: time the job spends suspended (DHT11 start signal, ADC conversion)
- n_ij: jobs of thread j that can run before job i finishes. One can be
  ahead at the release and one more after each self-suspension, so
  n = 1 + (number of suspensions). For the producers, a second job cannot
  appear within 2 s, so n = 1 for them.
- the last term is the interrupts, the only real preemption:
  8 × 10 µs = 0.08 ms

Iterate until R stops changing; the deadline is met if R ≤ D.

**Worked example (whiteboard):** the LED thread in the bound case. It
never suspends, so each producer can be ahead of it once:
R = 0.20 → 0.20 + 100.07 + 3.62 + 0.08 = 103.97 ms → unchanged.
103.97 ms ≤ 200 ms.

| Thread | Sensor in spec | Bound | D | Bound / D |
|---|---|---|---|---|
| dht | 33.13 ms | 124.27 ms | 200 ms | 62 % |
| ldr | 13.05 ms | 104.19 ms | 200 ms | 52 % |
| led | 12.83 ms | 103.97 ms | 200 ms | 52 % |

`R_dht` in the bound case: 20.10 (start signal) + 100.07 + 3.62 (ldr) +
2 × 0.20 (led, before and after the suspension) + 0.08 = 124.27 ms.

All three deadlines are met even when the DHT11 line behaves in the worst
possible way, with at least 37 % margin.

## 7. System requirements

| Requirement | Result |
|---|---|
| R1 alarm within 3 s | ≤ 2353 ms (2600 ms from the deadlines alone) |
| R2 watchdog fed in time | feed interval ≤ 1104 ms (1 s timeout + R_led), shortest IWDG timeout 8000 ms |
| R3 no false trip | heartbeat age ≤ 2124 ms (2 s + R), stale at 6000 ms |
| R4 reset after a hang | ≤ 19.3 s after the last heartbeat (6 s + 13.3 s); 15.49 s in simulation, with an exact 10 s timeout |
| R5 start signal | 20 ms to 24.1 ms (sleep, then up to one LDR and two LED jobs ahead), ≥ 18 ms |
| R5 sample point | edge detection ≤ 5.7 µs + 45 µs + 3 µs + 1.2 µs + one 10 µs interrupt = 64.9 µs, inside 28 µs to 70 µs |

On the sample point: two interrupts landing in the same bit would push the
sample past 70 µs and read a '1' as a '0'. A single wrong bit always fails
the checksum, and the read is repeated 2 s later.

## 8. Margins

Everything above depends on one estimate more than on the others, the
cost of a polling iteration:

- every deadline holds for t_iter up to 10.3 µs (estimate 5.7 µs, 1.8x)
- the sample point holds for t_iter up to 10.8 µs with one interrupt
- the simulator's decoding test tolerates up to 12 µs of extra time per
  iteration ([verification.md](verification.md), section 3)

`scripts/rta.py --t-iter 8` reruns the analysis with another value.

## 9. Checking the deadlines at run time

The firmware measures every job against its deadline (`job_done()` in
`src/main.c`). The release time is when the thread became ready, not when
it got the CPU, so waiting in the ready queue is counted. A miss prints
`DEADLINE MISS: <thread> took <n> ms (deadline 200 ms)`; the worst
response time per thread is kept. The monitor costs 436 B of flash and
56 B of RAM (Zephyr 4.2.0).

In simulation, the normal and watchdog runs report no miss. The overrun
test (`conf/fault_overrun.conf`) makes one LDR job busy-wait 500 ms
([sim-overrun-run.log](test-results/sim-overrun-run.log)):

```
[  20.100] FAULT INJECTION: LDR job overruns by 500 ms
[  20.600] DEADLINE MISS: ldr took 510 ms (deadline 200 ms)
[  20.630] DEADLINE MISS: dht took 240 ms (deadline 200 ms)
```

The DHT job did nothing wrong: it was released during the overrun and had
to wait for it, which is the blocking term of section 6 seen in a log.
No reset follows, and later jobs meet their deadlines.

Response times in simulation are not measurements of the MCU: native_sim
counts sleeps and busy waits but not CPU time. On the board,
`conf/timing_report.conf` prints the worst response time of each thread
every 60 s, to compare with section 6.

## 10. Design alternatives

| Option | Worst R_led | DHT11 bit timing |
|---|---|---|
| current: equal priority, no slicing | 104.0 ms | no thread can interrupt it |
| 20 ms time slicing (Zephyr 4.2 default) | 23.8 ms | a frame longer than 20 ms (only a faulty line) can be cut, the read fails |
| LED thread at higher priority, scheduler locked during the frame | 96.4 ms (0.2 ms + the 96.15 ms frame) | protected by the lock; the frame becomes the blocking term |
| Zephyr's own DHT driver: interrupts locked for the whole read | as current | exact, but interrupts are off for about 23 ms |

The current design meets every requirement with the simplest model to
analyse. Two changes would tighten the bound if needed: count the
timeouts with the cycle counter (`k_cycle_get_32()`) instead of
iterations, which caps the frame at 18.3 ms whatever the CPU speed and
removes t_iter from the analysis; or lock interrupts only for the 50 µs
around each sample.

## 11. Limits

- The CPU times are estimates. The UART terms, which dominate in normal
  operation, follow from the baud rate; t_iter is a static count. With
  the board, the timing report and a logic analyser on a pin toggled at
  the start and end of each job would replace them with measurements.
- The DHT11 timings are the datasheet's typical values.
- The interrupt load is bounded by counting the timeouts in the
  application; the application uses no other interrupt source (no
  console input, no GPIO interrupts).

Reproduce: `python3 scripts/rta.py` (no Zephyr needed). `--selftest` runs
the textbook check only: A (C=1, T=4), B (C=2, T=6), C (C=3, T=12) gives
R = 1, 3 and 3 → 6 → 7 → 9 → 10.
