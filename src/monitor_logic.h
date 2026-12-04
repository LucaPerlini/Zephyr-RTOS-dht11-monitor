// Decision logic of the monitor, kept free of kernel and driver calls so
// it can be unit tested on its own.

#ifndef MONITOR_LOGIC_H
#define MONITOR_LOGIC_H

#include <stdbool.h>
#include <stdint.h>

struct sensor_data {
    uint8_t temp;    // C
    uint8_t hum;     // %RH
    uint16_t ldr;    // raw 12-bit ADC
};

// Alarm thresholds: the LED turns on when any value is above its limit
#define ALARM_TEMP_C    28
#define ALARM_HUM_PCT   90
#define ALARM_LDR_RAW 3000

// A producer thread counts as stuck when its heartbeat is this old
// (3 missed 2 s cycles)
#define HEARTBEAT_STALE_MS 6000

// Deadlines, in ms. Derivation and response-time analysis in
// docs/timing-analysis.md; scripts/rta.py reads them from here.
#define DHT_DEADLINE_MS 200   // release to reading published and heartbeat stamped
#define LDR_DEADLINE_MS 200   // same, for the LDR
#define LED_DEADLINE_MS 200   // reading published to LED and watchdog updated

bool alarm_active(const struct sensor_data *d);

// True while both producer heartbeats are recent enough to keep feeding
// the watchdog
bool producers_alive(int64_t dht_age_ms, int64_t ldr_age_ms);

// True when a job that started at start_ms and finished at end_ms met
// its deadline
bool deadline_met(int64_t start_ms, int64_t end_ms, int32_t deadline_ms);

#endif // MONITOR_LOGIC_H
