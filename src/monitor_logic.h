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

bool alarm_active(const struct sensor_data *d);

// True while both producer heartbeats are recent enough to keep feeding
// the watchdog
bool producers_alive(int64_t dht_age_ms, int64_t ldr_age_ms);

#endif // MONITOR_LOGIC_H
