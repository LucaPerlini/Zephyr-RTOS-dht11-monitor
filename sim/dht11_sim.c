// DHT11 single-wire bus simulator. See dht11_sim.h.

#include "dht11_sim.h"

#include <string.h>

#define US(x) ((uint64_t)(x) * 1000ULL)

static struct dht11_sim_cfg cfg;
static uint64_t now_ns;
static bool host_driving;
static int host_level;
static bool anchored;        // start-signal rising edge seen
static uint64_t rise_ns;     // time of that rising edge
static uint32_t reads;
static bool hung;

void dht11_sim_default_cfg(struct dht11_sim_cfg *c, uint8_t hum, uint8_t temp)
{
    memset(c, 0, sizeof(*c));
    c->frame[0] = hum;
    c->frame[1] = 0;
    c->frame[2] = temp;
    c->frame[3] = 0;
    c->frame[4] = (uint8_t)(hum + temp);
    c->device_ready = true;
    c->resp_delay_ns = US(30);
    c->resp_low_ns   = US(80);
    c->resp_high_ns  = US(80);
    c->bit_low_ns    = US(50);
    c->zero_high_ns  = US(27);
    c->one_high_ns   = US(70);
    c->end_low_ns    = US(50);
    c->fault = DHT11_SIM_FAULT_NONE;
}

void dht11_sim_reset(const struct dht11_sim_cfg *c)
{
    cfg = *c;
    now_ns = 0;
    host_driving = false;
    host_level = 1;
    anchored = false;
    rise_ns = 0;
    reads = 0;
    hung = false;
}

static int frame_bit(int i)
{
    return (cfg.frame[i / 8] >> (7 - (i % 8))) & 1;
}

uint64_t dht11_sim_t_response(const struct dht11_sim_cfg *c)
{
    return c->resp_delay_ns;
}

uint64_t dht11_sim_t_bit(const struct dht11_sim_cfg *c, int bit)
{
    uint64_t t = (uint64_t)c->resp_delay_ns + c->resp_low_ns + c->resp_high_ns;
    for (int i = 0; i < bit; i++) {
        int b = (c->frame[i / 8] >> (7 - (i % 8))) & 1;
        t += c->bit_low_ns + (b ? c->one_high_ns : c->zero_high_ns);
    }
    return t;
}

uint64_t dht11_sim_t_end(const struct dht11_sim_cfg *c)
{
    return dht11_sim_t_bit(c, 40) + c->end_low_ns;
}

// Level the sensor puts on the line at time t (ns after the rising edge)
static int sensor_level(uint64_t t)
{
    if (cfg.fault == DHT11_SIM_FAULT_NO_RESPONSE) {
        return 1;
    }
    if (cfg.fault == DHT11_SIM_FAULT_STUCK_LOW && t >= cfg.fault_at_ns) {
        return 0;
    }
    if (cfg.fault == DHT11_SIM_FAULT_STUCK_HIGH && t >= cfg.fault_at_ns) {
        return 1;
    }

    uint64_t edge = cfg.resp_delay_ns;
    if (t < edge) {
        return 1;
    }
    edge += cfg.resp_low_ns;
    if (t < edge) {
        return 0;
    }
    edge += cfg.resp_high_ns;
    if (t < edge) {
        return 1;
    }
    for (int i = 0; i < 40; i++) {
        edge += cfg.bit_low_ns;
        if (t < edge) {
            return 0;
        }
        edge += frame_bit(i) ? cfg.one_high_ns : cfg.zero_high_ns;
        if (t < edge) {
            return 1;
        }
    }
    edge += cfg.end_low_ns;
    if (t < edge) {
        return 0;
    }
    return 1;   // released, pulled up
}

__attribute__((weak)) void dht11_sim_on_hang(void)
{
}

static void check_hang(void)
{
    if (!hung && (now_ns > DHT11_SIM_HANG_LIMIT_NS ||
                  reads > DHT11_SIM_HANG_LIMIT_READS)) {
        hung = true;
        dht11_sim_on_hang();
    }
}

static void advance(uint64_t ns)
{
    now_ns += ns;
    check_hang();
}

bool dht11_sim_ready(void)
{
    return cfg.device_ready;
}

void dht11_sim_drive(int level)
{
    if (!anchored && host_driving && host_level == 0 && level) {
        anchored = true;
        rise_ns = now_ns;
    }
    host_driving = true;
    host_level = level ? 1 : 0;
}

void dht11_sim_release(void)
{
    host_driving = false;
}

int dht11_sim_read(void)
{
    reads++;
    advance(cfg.gpio_read_cost_ns);
    if (host_driving) {
        return host_level;
    }
    if (!anchored) {
        return 1;
    }
    return sensor_level(now_ns - rise_ns);
}

void dht11_sim_delay_us(uint32_t us)
{
    advance(US(us) + cfg.busy_wait_overhead_ns);
}

void dht11_sim_sleep_ms(uint32_t ms)
{
    advance(US(ms) * 1000ULL);
}

uint64_t dht11_sim_now_ns(void)
{
    return now_ns;
}

uint32_t dht11_sim_line_reads(void)
{
    return reads;
}

bool dht11_sim_hung(void)
{
    return hung;
}
