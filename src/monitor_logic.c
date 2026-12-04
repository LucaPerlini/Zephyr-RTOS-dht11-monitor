#include "monitor_logic.h"

bool alarm_active(const struct sensor_data *d)
{
    return d->temp > ALARM_TEMP_C ||
           d->hum > ALARM_HUM_PCT ||
           d->ldr > ALARM_LDR_RAW;
}

bool producers_alive(int64_t dht_age_ms, int64_t ldr_age_ms)
{
    return dht_age_ms < HEARTBEAT_STALE_MS && ldr_age_ms < HEARTBEAT_STALE_MS;
}

bool deadline_met(int64_t start_ms, int64_t end_ms, int32_t deadline_ms)
{
    return end_ms - start_ms <= deadline_ms;
}
