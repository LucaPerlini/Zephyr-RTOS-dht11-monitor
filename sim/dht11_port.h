// DHT11 hardware access for the native_sim build. The line is the
// simulated sensor in dht11_sim.c; before each read the bench loads it
// with the values (or the fault) of the current scenario step.
// Waits also advance the simulated kernel clock.

#ifndef DHT11_PORT_H
#define DHT11_PORT_H

#include <stdbool.h>
#include <stdint.h>
#include <zephyr/kernel.h>

#include "bench.h"
#include "dht11_sim.h"

static inline bool dht11_port_ready(void)
{
    bench_dht11_prepare();
    return dht11_sim_ready();
}

static inline void dht11_port_output(int level)
{
    dht11_sim_drive(level);
}

static inline void dht11_port_set(int level)
{
    dht11_sim_drive(level);
}

static inline void dht11_port_input(void)
{
    dht11_sim_release();
}

static inline int dht11_port_read(void)
{
    return dht11_sim_read();
}

static inline void dht11_port_delay_us(uint32_t us)
{
    dht11_sim_delay_us(us);
    k_busy_wait(us);
}

static inline void dht11_port_sleep_ms(uint32_t ms)
{
    dht11_sim_sleep_ms(ms);
    k_msleep(ms);
}

#endif // DHT11_PORT_H
