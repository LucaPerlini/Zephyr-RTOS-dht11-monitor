#!/usr/bin/env python3
"""Response-time analysis of the three application threads.

Reads the timing constants from the source (src/dht11.h, src/main.c,
src/monitor_logic.h, prj.conf), builds the task model and prints the
utilization with the Liu & Layland bound, the response-time iterations of
each thread, the system timing requirements and the margins. Exits 1 if a
deadline or a requirement is not met.

  scripts/rta.py               analysis with the default estimates
  scripts/rta.py --t-iter 8    with another cost per polling iteration, in us
  scripts/rta.py --selftest    only the check on the textbook example

Model (derivation in docs/timing-analysis.md):
  - the three threads share one priority and time slicing is off, so a job
    runs until it blocks; only interrupts preempt it
  - a job can wait for one job of each other thread when it is released,
    and once more after each point where it suspends itself
  - CPU times are estimates from the code and the UART speed: there was no
    board to measure on
"""

import argparse
import math
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# === Estimates (see docs/timing-analysis.md, section 4) ===
T_ITER_US = 5.7           # one polling iteration: GPIO read + k_busy_wait(1),
                          # about 275 cycles at 48 MHz, counted on the disassembly
BUSY_WAIT_EXTRA_US = 3.0  # k_busy_wait(n) lasts n us plus the call and SysTick reads
GPIO_READ_US = 1.2        # one gpio_pin_get_dt() on its own
CHAR_US = 10 / 115200 * 1e6   # one UART character at 115200 baud, 8N1: 86.8 us
JOB_OVERHEAD_US = 100     # mutex, semaphore, uptime reads, deadline check, switch
ADC_US = 50               # ADC driver and conversion
ADC_SUSPEND_MS = 0.02     # the LDR job blocks until the end-of-conversion interrupt
C_LED_MS = 0.2            # whole LED job: snapshot, LED, watchdog, deadline check
C_ISR_US = 10             # one timer or ADC interrupt, with timeout handling
ISR_PER_JOB = 8           # at most 8 interrupts while a job is pending: every timeout
                          # of the application, the ADC, one SysTick reload (each 349 ms)
TICK_MS = 0.1             # CONFIG_SYS_CLOCK_TICKS_PER_SEC=10000: sleeps end up to 1 tick late

# DHT11 datasheet timing, us
DHT_RESP_DELAY_MAX = 40   # sensor answers 20-40 us after the start edge
DHT_RESP_LOW = 80
DHT_RESP_HIGH = 80
DHT_BIT_LOW = 50
DHT_ONE_HIGH = 70         # '1' high; '0' high is 26-28 us
DHT_ZERO_HIGH_MAX = 28

# IWDG clock: LSI is 40 kHz nominal, 30-50 kHz over parts and temperature
LSI_NOM, LSI_MIN, LSI_MAX = 40, 30, 50

# System requirements chosen for this application (docs/timing-analysis.md)
REQ_ALARM_MS = 3000        # out-of-range value shown on the LED within 3 s
REQ_RESET_MS = 25000       # a stuck producer thread leads to a reset within 25 s
REQ_START_LOW_MIN_MS = 18  # DHT11 start signal at least 18 ms

# Longest console line of each job: timestamp, message, \r\n. The timestamp
# is 11 characters at first and grows with the uptime (32-bit milliseconds).
TS, CRLF = len("[4294967.295] "), 2
LINE_DHT = TS + len("DHT11 Temp: 255 C  Hum: 255%") + CRLF
LINE_LDR = TS + max(len("LDR (raw ADC): 4095"), len("ADC read error (err -22)")) + CRLF


def defines(path):
    text = (ROOT / path).read_text(encoding="utf-8")
    return {m.group(1): int(m.group(2))
            for m in re.finditer(r"^#define\s+(\w+)\s+(-?\d+)\b", text, re.M)}


def kconfig(path, name):
    m = re.search(rf"^{name}=(\S+)", (ROOT / path).read_text(encoding="utf-8"), re.M)
    return m.group(1) if m else None


def fmt(x):
    return f"{x:.2f}" if x < 1000 else f"{x:.0f}"


# === Textbook check: preemptive fixed priority, R = C + B + sum(ceil(R/Tj) Cj) ===

def rta_fixed_priority(tasks):
    """tasks: list of (name, C, T, D, B), highest priority first."""
    out = []
    for i, (name, c, t, d, b) in enumerate(tasks):
        r = c + b
        seq = [r]
        while True:
            rn = c + b + sum(math.ceil(r / tj) * cj for _, cj, tj, _, _ in tasks[:i])
            if rn == r or rn > d:
                break
            r = rn
            seq.append(r)
        if rn != r:
            seq.append(rn)
        out.append((name, seq, seq[-1] <= d))
    return out


def ll_bound(n):
    return n * (2 ** (1 / n) - 1)


def selftest(verbose=True):
    tasks = [("A", 1, 4, 4, 0), ("B", 2, 6, 6, 0), ("C", 3, 12, 12, 0)]
    res = rta_fixed_priority(tasks)
    u = sum(c / t for _, c, t, _, _ in tasks)
    ok = ([s for _, s, _ in res] == [[1], [2, 3], [3, 6, 7, 9, 10]]
          and abs(ll_bound(3) - 0.7798) < 1e-4)
    if verbose:
        print("Method check on the textbook set A (C=1, T=4), B (C=2, T=6), "
              "C (C=3, T=12), rate monotonic:")
        print(f"  U = {u:.2f}, Liu & Layland bound for n = 3: {ll_bound(3):.2f}"
              " (U above it: the bound cannot decide)")
        for name, seq, sched in res:
            print(f"  R_{name}: {' -> '.join(str(x) for x in seq)}"
                  f"  ({'<=' if sched else '>'} D = {dict((n, d) for n, _, _, d, _ in tasks)[name]})")
        print(f"  {'matches the expected R = 1, 3, 10' if ok else 'MISMATCH'}\n")
    return ok


# === Application model ===

class Task:
    def __init__(self, name, c_ms, t_ms, d_ms, suspend_ms, suspensions, sporadic=False):
        self.name, self.c, self.t, self.d = name, c_ms, t_ms, d_ms
        self.s, self.ns, self.sporadic = suspend_ms, suspensions, sporadic


def jobs_ahead(task, other, r):
    """How many jobs of `other` can run before `task` finishes (FIFO, no preemption).

    At most one job of each thread is ever pending (periods of 2 s, LED
    semaphore with a maximum count of 1). One can be ahead when the job is
    released and one after each self-suspension; for a periodic thread also
    no more than the jobs it releases in the window."""
    n = 1 + task.ns
    if not other.sporadic:
        n = min(n, math.ceil((r + other.d) / other.t))
    return n


def response_time(task, peers):
    isr = ISR_PER_JOB * C_ISR_US / 1000
    r = task.s + task.c
    seq = [r]
    for _ in range(100):
        b = sum(jobs_ahead(task, p, r) * p.c for p in peers)
        rn = task.s + task.c + b + isr
        if abs(rn - r) < 1e-9:
            break
        r = rn
        seq.append(r)
    return r, seq


def build(t_iter, worst):
    h = defines("src/dht11.h")
    m = defines("src/main.c")
    g = defines("src/monitor_logic.h")

    polls = (h["DHT11_START_TIMEOUT_US"] + 2 * h["DHT11_RESP_TIMEOUT_US"]
             + 40 * 2 * h["DHT11_BIT_TIMEOUT_US"])
    waits = 1 + 2 + 40 * 2
    sample_us = h["DHT11_BIT_SAMPLE_US"] + BUSY_WAIT_EXTRA_US + GPIO_READ_US
    if worst:
        # Any line behaviour: every wait can run to its limit, counted in iterations
        frame_us = (h["DHT11_START_HIGH_US"] + polls * t_iter
                    + 40 * sample_us + waits * GPIO_READ_US)
    else:
        # Sensor within the datasheet: the frame lasts as long as the waveform
        frame_us = (h["DHT11_START_HIGH_US"]
                    + max(0, DHT_RESP_DELAY_MAX - h["DHT11_START_HIGH_US"])
                    + DHT_RESP_LOW + DHT_RESP_HIGH
                    + 40 * (DHT_BIT_LOW + DHT_ONE_HIGH) + 2 * t_iter)
    c_dht = (frame_us + LINE_DHT * CHAR_US + JOB_OVERHEAD_US) / 1000
    c_ldr = (ADC_US + LINE_LDR * CHAR_US + JOB_OVERHEAD_US) / 1000

    tasks = {
        "dht": Task("dht", c_dht, m["DHT_PERIOD_MS"], g["DHT_DEADLINE_MS"],
                    h["DHT11_START_LOW_MS"] + TICK_MS, 1),
        "ldr": Task("ldr", c_ldr, m["LDR_PERIOD_MS"], g["LDR_DEADLINE_MS"],
                    ADC_SUSPEND_MS, 1),
        # T is only used for the utilization: at most 4 releases every 2 s
        "led": Task("led", C_LED_MS, m["DHT_PERIOD_MS"] / 4, g["LED_DEADLINE_MS"],
                    0, 0, sporadic=True),
    }
    info = dict(polls=polls, frame_us=frame_us, sample_us=sample_us, h=h, m=m, g=g)
    return tasks, info


def analyse(tasks):
    res = {}
    for name, t in tasks.items():
        peers = [p for n, p in tasks.items() if n != name]
        res[name] = response_time(t, peers)
    return res


def max_t_iter():
    """Largest polling-iteration cost for which every deadline still holds."""
    lo, hi = 1.0, 100.0
    for _ in range(50):
        mid = (lo + hi) / 2
        tasks, _ = build(mid, worst=True)
        res = analyse(tasks)
        if all(res[n][0] <= tasks[n].d for n in tasks):
            lo = mid
        else:
            hi = mid
    return lo


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--t-iter", type=float, default=T_ITER_US,
                    help="cost of one DHT11 polling iteration, us (default %(default)s)")
    ap.add_argument("--selftest", action="store_true")
    args = ap.parse_args()

    if not selftest(verbose=True):
        print("RTA code does not reproduce the textbook example")
        return 1
    if args.selftest:
        return 0

    slice_size = kconfig("prj.conf", "CONFIG_TIMESLICE_SIZE")
    if slice_size != "0":
        print(f"prj.conf: CONFIG_TIMESLICE_SIZE={slice_size}; this analysis assumes 0")
        return 1

    failures = 0
    normal, info = build(args.t_iter, worst=False)
    worst, winfo = build(args.t_iter, worst=True)
    m, g, h = winfo["m"], winfo["g"], winfo["h"]

    print("Task model (equal priority, no time slicing, interrupts on top)")
    print(f"  cost of one DHT11 polling iteration t_iter = {args.t_iter} us; "
          f"UART character {CHAR_US:.1f} us")
    print(f"  DHT11 frame: {info['frame_us'] / 1000:.2f} ms with a sensor in spec, "
          f"at most {winfo['frame_us'] / 1000:.2f} ms for any line behaviour "
          f"({winfo['polls']} polling iterations)")
    print(f"  {'thread':6} {'T or min':>9} {'D':>6} {'C normal':>9} {'C bound':>8} "
          f"{'suspends':>9}")
    for n in ("dht", "ldr", "led"):
        tn, tw = normal[n], worst[n]
        period = f"{tw.t:.0f}" if not tw.sporadic else "publish"
        print(f"  {n:6} {period:>9} {tw.d:>6.0f} {tn.c:>9.2f} {tw.c:>8.2f} "
              f"{tw.s:>6.2f} ms")
    print("  (times in ms; led is released by each publish and at least every "
          f"{m['LED_EVAL_TIMEOUT_MS']} ms)\n")

    print("Utilization and Liu & Layland bound (rate monotonic, n = 3)")
    for label, ts in (("normal", normal), ("bound", worst)):
        u = sum(t.c / t.t for t in ts.values())
        print(f"  U ({label}) = {u * 100:.2f} %   bound {ll_bound(3) * 100:.1f} %")
    print("  Below the bound, but its assumptions (preemption, D = T, no blocking, no")
    print("  self-suspension) do not hold here: the response-time analysis decides.\n")

    print("Response-time analysis: R = S + C + sum(n_j C_j) + n_isr C_isr")
    for label, ts in (("sensor in spec", normal), ("any line behaviour (bound)", worst)):
        print(f"  {label}:")
        res = analyse(ts)
        for n in ("dht", "ldr", "led"):
            r, seq = res[n]
            ok = r <= ts[n].d
            print(f"    R_{n}: {' -> '.join(fmt(x) for x in seq)} ms   "
                  f"{'<=' if ok else '>'} D = {ts[n].d:.0f} ms ({r / ts[n].d * 100:.0f} %)")
            if label.startswith("any") and not ok:
                failures += 1
    rw = {n: analyse(worst)[n][0] for n in worst}
    print()

    print("System requirements (with the bound case)")
    r_prod = max(rw["dht"], rw["ldr"])
    alarm = m["DHT_PERIOD_MS"] + 2 * r_prod + rw["led"]
    alarm_d = m["DHT_PERIOD_MS"] + 2 * max(g["DHT_DEADLINE_MS"], g["LDR_DEADLINE_MS"]) \
        + g["LED_DEADLINE_MS"]
    wdt_min = m["WDT_TIMEOUT_MS"] * LSI_NOM / LSI_MAX
    wdt_max = m["WDT_TIMEOUT_MS"] * LSI_NOM / LSI_MIN
    feed = m["LED_EVAL_TIMEOUT_MS"] + rw["led"]
    age = m["DHT_PERIOD_MS"] + r_prod
    # The last feed comes before the heartbeat is stale, the reset wdt_max later
    reset = g["HEARTBEAT_STALE_MS"] + wdt_max
    start_low_max = worst["dht"].s + worst["ldr"].c + 2 * worst["led"].c
    sample = args.t_iter + winfo["sample_us"] + C_ISR_US
    checks = [
        ("alarm shown within 3 s of the change, if the reads succeed",
         alarm <= REQ_ALARM_MS, f"<= {alarm:.0f} ms (from the deadlines alone: {alarm_d} ms)"),
        ("watchdog fed before its shortest timeout",
         feed < wdt_min, f"feed interval <= {feed:.0f} ms < {wdt_min:.0f} ms (LSI at 50 kHz)"),
        ("no false watchdog trip",
         age < g["HEARTBEAT_STALE_MS"],
         f"heartbeat age <= {age:.0f} ms < {g['HEARTBEAT_STALE_MS']} ms"),
        ("stuck producer leads to a reset within 25 s",
         reset <= REQ_RESET_MS,
         f"<= {reset:.0f} ms after the last heartbeat (LSI at 30 kHz)"),
        ("DHT11 start signal at least 18 ms",
         h["DHT11_START_LOW_MS"] >= REQ_START_LOW_MIN_MS,
         f"{h['DHT11_START_LOW_MS']} ms to {start_low_max:.1f} ms"),
        ("DHT11 sample inside the '1' pulse, one interrupt included",
         DHT_ZERO_HIGH_MAX < sample < DHT_ONE_HIGH,
         f"{DHT_ZERO_HIGH_MAX} us < {sample:.1f} us < {DHT_ONE_HIGH} us"),
    ]
    for name, ok, detail in checks:
        print(f"  {'ok  ' if ok else 'FAIL'} {name}: {detail}")
        failures += 0 if ok else 1
    print()

    t_max = max_t_iter()
    print("Margins")
    print(f"  every deadline holds for t_iter up to {t_max:.1f} us "
          f"(estimate {args.t_iter} us, {t_max / args.t_iter:.1f}x)")
    print(f"  the sample point allows t_iter up to "
          f"{DHT_ONE_HIGH - winfo['sample_us'] - C_ISR_US:.1f} us with one interrupt")
    print()

    print("Comparison: 20 ms time slicing (Zephyr 4.2 default)")
    q = 20.0
    r_led_slice = worst["led"].c + sum(min(worst[n].c, q) for n in ("dht", "ldr"))
    print(f"  R_led <= {r_led_slice:.1f} ms instead of {rw['led']:.1f} ms, but a DHT11 frame")
    print("  longer than the slice can be cut by another thread, and the read fails.\n")

    print(f"RESULT: {'all deadlines and requirements met' if not failures else f'{failures} FAILED'}")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
