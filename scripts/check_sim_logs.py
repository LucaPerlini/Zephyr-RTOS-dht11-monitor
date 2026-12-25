#!/usr/bin/env python3
"""Check the native_sim scenario logs against the expected behaviour.

Normal run (sim-normal-run.log):
  - the LED follows every alarm step of the bench, within one sampling
    period, and makes no other change
  - with the DHT11 disconnected the read returns -2, nothing else, the
    other threads keep running and nothing resets
  - readings come back after the sensor is reconnected

Normal and watchdog runs: no deadline miss reported by the firmware's deadline monitor.

Watchdog run (sim-watchdog-reset-run.log):
  - after the injected hang the DHT thread prints nothing more, while the
    LDR thread keeps running
  - the SoC resets 15-16 s after the last DHT heartbeat: 6 s until the
    heartbeat counts as stale, minus up to one 1 s LED wake-up period,
    plus the 10 s watchdog timeout
  - the next boot comes up and runs normally

Overrun run (sim-overrun-run.log), optional:
  - one LDR job is made to run 500 ms; the deadline monitor reports it
  - any other miss is a job that was queued behind the overrun (listed)
  - no reset, and no miss once the overrun is over

Usage: check_sim_logs.py NORMAL_LOG WATCHDOG_LOG [OVERRUN_LOG]
"""

import re
import sys

LINE = re.compile(r"^\[\s*(\d+)\.(\d{3})\] (.*)$")
SAMPLE_PERIOD_S = 2.0
SLACK_S = 0.1

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), detail))


def skip(name, detail):
    results.append((name, None, detail))


def parse(path):
    """Split the log into boots, each a list of (time_s, message)."""
    boots = []
    for raw in open(path, encoding="utf-8", errors="replace"):
        raw = raw.rstrip("\n")
        if raw.startswith("===== simulated boot"):
            boots.append([])
            continue
        m = LINE.match(raw)
        if m and boots:
            boots[-1].append((int(m.group(1)) + int(m.group(2)) / 1000.0, m.group(3)))
    return boots


def first(events, pred, after=-1.0):
    for t, msg in events:
        if t >= after and pred(msg):
            return t, msg
    return None


def led_events(events):
    return [(t, msg) for t, msg in events if msg.startswith("[bench] LED ")]


def check_normal(path):
    boots = parse(path)
    check("normal: one boot, no reset", len(boots) == 1, f"{len(boots)} boot(s)")
    if not boots:
        return
    ev = boots[0]
    check("normal: no fatal error", not any("FATAL" in m for _, m in ev))

    leds = led_events(ev)
    check("normal: LED off at start", leds and leds[0][1] == "[bench] LED off")

    steps = [("LDR covered", "ON"), ("LDR uncovered", "off"),
             ("warmed in the hand", "ON"), ("back to 23 C", "off"),
             ("breath on the sensor", "ON"), ("back to 55 %RH", "off")]
    for text, state in steps:
        step = first(ev, lambda m, s=text: m.startswith("[bench]") and s in m)
        if not step:
            check(f"normal: step '{text}' present", False)
            continue
        led = first(ev, lambda m: m.startswith("[bench] LED "), after=step[0])
        delay = led[0] - step[0] if led else None
        ok = led is not None and led[1].endswith(state) and delay <= SAMPLE_PERIOD_S + SLACK_S
        check(f"normal: '{text}' -> LED {state}", ok,
              f"after {delay:.3f} s" if delay is not None else "no LED change")
    check("normal: no other LED changes", len(leds) == 1 + len(steps),
          f"{len(leds) - 1} changes")

    disc = first(ev, lambda m: "disconnected" in m)
    reco = first(ev, lambda m: "reconnected" in m)
    errors = [(t, m) for t, m in ev if m.startswith("DHT11 error")]
    in_window = all(disc[0] <= t <= reco[0] for t, _ in errors) if disc and reco else False
    codes = sorted({m for _, m in errors})
    check("normal: DHT11 errors only while disconnected", errors and in_window,
          f"{len(errors)} errors")
    check("normal: disconnected sensor reported as -2", codes == ["DHT11 error (code -2)"],
          ", ".join(codes))
    back = first(ev, lambda m: m.startswith("DHT11 Temp"), after=reco[0]) if reco else None
    check("normal: readings come back after reconnect",
          back and back[0] - reco[0] <= SAMPLE_PERIOD_S + SLACK_S,
          f"after {back[0] - reco[0]:.3f} s" if back else "none")

    ldr_times = [t for t, m in ev if m.startswith("LDR (raw ADC)")]
    gaps = [b - a for a, b in zip(ldr_times, ldr_times[1:])]
    check("normal: LDR thread never stalls", gaps and max(gaps) <= SAMPLE_PERIOD_S + SLACK_S,
          f"longest gap {max(gaps):.3f} s" if gaps else "")
    check("normal: scenario completed", any("end of scenario" in m for _, m in ev))
    misses = [m for _, m in ev if m.startswith("DEADLINE MISS")]
    check("normal: no deadline miss", not misses, f"{len(misses)} misses")


def check_watchdog(path):
    boots = parse(path)
    # Zephyr < 4.2 has no native_sim restart: the reset ends the process
    no_restart = "sys_arch_reboot called" in open(path, encoding="utf-8",
                                                  errors="replace").read()
    if not boots:
        check("watchdog: application booted", False)
        return
    ev = boots[0]
    fault = first(ev, lambda m: m.startswith("FAULT INJECTION"))
    reset = first(ev, lambda m: m == "[bench] SoC reset")
    check("watchdog: hang injected", fault is not None)
    check("watchdog: SoC reset logged", reset is not None)
    if not (fault and reset):
        return

    dht_after = [t for t, m in ev if m.startswith("DHT11") and t > fault[0]]
    check("watchdog: DHT thread silent after the hang", not dht_after)
    ldr_after = [t for t, m in ev if m.startswith("LDR") and fault[0] < t < reset[0]]
    check("watchdog: LDR thread still running until the reset", len(ldr_after) >= 5,
          f"{len(ldr_after)} readings")

    last_hb = max((t for t, m in ev if m.startswith("DHT11") and t < fault[0]), default=0.0)
    gap = reset[0] - last_hb
    check("watchdog: reset 15-16 s after the last DHT heartbeat",
          15.0 - SLACK_S <= gap <= 16.0 + SLACK_S,
          f"last heartbeat {last_hb:.3f} s, reset {reset[0]:.3f} s, gap {gap:.3f} s")
    check("watchdog: no fatal error", not any("FATAL" in m for b in boots for _, m in b))
    misses = [m for b in boots for _, m in b if m.startswith("DEADLINE MISS")]
    check("watchdog: no deadline miss", not misses, f"{len(misses)} misses")

    if len(boots) < 2 and no_restart:
        skip("watchdog: second boot after the reset",
             "this Zephyr version has no native_sim restart (needs 4.2)")
        return
    check("watchdog: second boot after the reset", len(boots) == 2, f"{len(boots)} boot(s)")
    if len(boots) < 2:
        return
    ev2 = boots[1]
    readings = [m for _, m in ev2 if m.startswith("DHT11 Temp")]
    check("watchdog: second boot reads the sensor again", len(readings) >= 2,
          f"{len(readings)} readings")
    check("watchdog: second boot runs to the end", any("end of scenario" in m for _, m in ev2))


MISS = re.compile(r"DEADLINE MISS: (\w+) took (\d+) ms \(deadline (\d+) ms\)")


def check_overrun(path):
    boots = parse(path)
    check("overrun: one boot, no reset", len(boots) == 1, f"{len(boots)} boot(s)")
    if not boots:
        return
    ev = boots[0]
    check("overrun: no fatal error", not any("FATAL" in m for _, m in ev))
    fault = first(ev, lambda m: m.startswith("FAULT INJECTION: LDR job overruns"))
    check("overrun: overrun injected", fault is not None)
    if not fault:
        return
    length = int(re.search(r"by (\d+) ms", fault[1]).group(1)) / 1000.0
    end = fault[0] + length

    misses = [(t, MISS.match(m)) for t, m in ev if MISS.match(m)]
    ldr = [(t, mm) for t, mm in misses if mm.group(1) == "ldr"]
    check("overrun: LDR miss reported", len(ldr) == 1 and int(ldr[0][1].group(2)) >= length * 1000,
          f"ldr took {ldr[0][1].group(2)} ms" if ldr else "not reported")
    others = [f"{mm.group(1)} took {mm.group(2)} ms" for t, mm in misses if mm.group(1) != "ldr"]
    in_window = all(fault[0] <= t <= end + 0.2 for t, _ in misses)
    check("overrun: every miss is the overrun or queued behind it", misses and in_window,
          ", ".join(others) if others else "no other thread affected")
    later = [t for t, _ in misses if t > end + 0.2]
    check("overrun: no miss after the overrun", not later, f"{len(later)} later misses")
    ldr_after = [t for t, m in ev if m.startswith("LDR (raw ADC)") and t > end + 0.2]
    check("overrun: LDR keeps sampling afterwards", len(ldr_after) >= 5,
          f"{len(ldr_after)} readings")
    reports = [m for _, m in ev if m.startswith("timing:")]
    last = reports[-1] if reports else ""
    n = re.search(r"misses (\d+)", last)
    check("overrun: timing report counts the misses", n and int(n.group(1)) == len(misses),
          last)


def main():
    if len(sys.argv) not in (3, 4):
        print(__doc__)
        return 2
    check_normal(sys.argv[1])
    check_watchdog(sys.argv[2])
    if len(sys.argv) == 4:
        check_overrun(sys.argv[3])
    width = max(len(n) for n, _, _ in results)
    for name, ok, detail in results:
        mark = "SKIP" if ok is None else ("PASS" if ok else "FAIL")
        print(f"{mark}  {name:<{width}}  {detail}")
    failed = sum(1 for _, ok, _ in results if ok is False)
    skipped = sum(1 for _, ok, _ in results if ok is None)
    ran = len(results) - skipped
    print(f"\n{ran - failed} of {ran} checks passed" + (f", {skipped} skipped" if skipped else ""))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
