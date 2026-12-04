// Unit tests for the alarm decision, the heartbeat check that gates the
// watchdog feed, and the deadline check (src/monitor_logic.c).

#include <zephyr/ztest.h>

#include "monitor_logic.h"

static bool alarm(uint8_t t, uint8_t h, uint16_t l)
{
    struct sensor_data d = { .temp = t, .hum = h, .ldr = l };
    return alarm_active(&d);
}

ZTEST(monitor_logic, test_alarm_off_in_normal_room)
{
    zassert_false(alarm(23, 55, 1500));
    zassert_false(alarm(0, 0, 0));
}

// Each threshold is "strictly above": the limit itself is still normal
ZTEST(monitor_logic, test_alarm_temperature_boundary)
{
    zassert_false(alarm(ALARM_TEMP_C, 55, 1500));
    zassert_true(alarm(ALARM_TEMP_C + 1, 55, 1500));
}

ZTEST(monitor_logic, test_alarm_humidity_boundary)
{
    zassert_false(alarm(23, ALARM_HUM_PCT, 1500));
    zassert_true(alarm(23, ALARM_HUM_PCT + 1, 1500));
}

ZTEST(monitor_logic, test_alarm_ldr_boundary)
{
    zassert_false(alarm(23, 55, ALARM_LDR_RAW));
    zassert_true(alarm(23, 55, ALARM_LDR_RAW + 1));
    zassert_true(alarm(23, 55, 4095));   // 12-bit full scale
}

// Exhaustive over temperature and humidity at three light levels:
// the result must equal the rule written out by hand
ZTEST(monitor_logic, test_alarm_matches_rule_everywhere)
{
    const uint16_t ldr_levels[] = { 0, ALARM_LDR_RAW, ALARM_LDR_RAW + 1, 4095 };
    unsigned checked = 0;

    for (int t = 0; t <= 255; t++) {
        for (int h = 0; h <= 255; h++) {
            for (size_t i = 0; i < ARRAY_SIZE(ldr_levels); i++) {
                uint16_t l = ldr_levels[i];
                bool expected = t > 28 || h > 90 || l > 3000;

                zassert_equal(alarm(t, h, l), expected, "T=%d H=%d L=%u", t, h, l);
                checked++;
            }
        }
    }
    TC_PRINT("alarm rule checked on %u combinations\n", checked);
}

ZTEST(monitor_logic, test_producers_alive_fresh)
{
    zassert_true(producers_alive(0, 0));
    zassert_true(producers_alive(2000, 2000));
}

// Stale at exactly HEARTBEAT_STALE_MS (3 missed 2 s cycles)
ZTEST(monitor_logic, test_producers_alive_boundary)
{
    zassert_true(producers_alive(HEARTBEAT_STALE_MS - 1, 0));
    zassert_false(producers_alive(HEARTBEAT_STALE_MS, 0));
    zassert_true(producers_alive(0, HEARTBEAT_STALE_MS - 1));
    zassert_false(producers_alive(0, HEARTBEAT_STALE_MS));
}

// One stuck producer is enough to stop feeding the watchdog
ZTEST(monitor_logic, test_one_stuck_producer_stops_feeding)
{
    zassert_false(producers_alive(60000, 100));
    zassert_false(producers_alive(100, 60000));
    zassert_false(producers_alive(60000, 60000));
}

// A response time equal to the deadline still meets it
ZTEST(monitor_logic, test_deadline_boundary)
{
    zassert_true(deadline_met(1000, 1000 + DHT_DEADLINE_MS, DHT_DEADLINE_MS));
    zassert_false(deadline_met(1000, 1000 + DHT_DEADLINE_MS + 1, DHT_DEADLINE_MS));
    zassert_true(deadline_met(1000, 1000, LED_DEADLINE_MS));
}

// Large uptimes: no overflow in the subtraction (64-bit milliseconds)
ZTEST(monitor_logic, test_deadline_late_in_uptime)
{
    const int64_t start = 40LL * 24 * 3600 * 1000;   // 40 days

    zassert_true(deadline_met(start, start + 150, 200));
    zassert_false(deadline_met(start, start + 510, 200));
}

ZTEST_SUITE(monitor_logic, NULL, NULL, NULL, NULL, NULL);
