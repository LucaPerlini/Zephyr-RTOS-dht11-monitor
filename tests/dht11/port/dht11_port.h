// DHT11 hardware access for the unit tests: straight to the simulator,
// with virtual time only (no kernel calls), so every read is exact and
// repeatable.
//
// This directory must come before sim/ in the include path, because
// sim/ has the application's own dht11_port.h.

#ifndef DHT11_PORT_H
#define DHT11_PORT_H

#include <stdbool.h>
#include <stdint.h>

#include "dht11_sim.h"

static inline bool dht11_port_ready(void)
{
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
}

static inline void dht11_port_sleep_ms(uint32_t ms)
{
    dht11_sim_sleep_ms(ms);
}

#endif // DHT11_PORT_H
