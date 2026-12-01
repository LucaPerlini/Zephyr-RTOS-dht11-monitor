// Minimal stand-ins for the Zephyr calls used by the first version of
// the DHT11 code, routed to the bus simulator (sim/dht11_sim.c).

#ifndef ZEPHYR_MOCK_H
#define ZEPHYR_MOCK_H

#include <stdbool.h>
#include <stdint.h>
#include "dht11_sim.h"

struct device { int unused; };
typedef struct { uint32_t ms; } k_timeout_t;

#define K_MSEC(x)   ((k_timeout_t){ .ms = (x) })
#define GPIO_OUTPUT 1
#define GPIO_INPUT  2
#define DHT_PIN     1

static const struct device dht_dev_obj;
static const struct device *dht_gpio_dev = &dht_dev_obj;

static inline bool device_is_ready(const struct device *d)
{
    (void)d;
    return dht11_sim_ready();
}

static inline int gpio_pin_configure(const struct device *d, int pin, int flags)
{
    (void)d; (void)pin;
    if (flags == GPIO_INPUT) {
        dht11_sim_release();
    }
    return 0;
}

static inline int gpio_pin_set(const struct device *d, int pin, int value)
{
    (void)d; (void)pin;
    dht11_sim_drive(value);
    return 0;
}

static inline int gpio_pin_get(const struct device *d, int pin)
{
    (void)d; (void)pin;
    return dht11_sim_read();
}

static inline void k_busy_wait(uint32_t us)
{
    dht11_sim_delay_us(us);
}

static inline int32_t k_sleep(k_timeout_t t)
{
    dht11_sim_sleep_ms(t.ms);
    return 0;
}

#endif // ZEPHYR_MOCK_H
