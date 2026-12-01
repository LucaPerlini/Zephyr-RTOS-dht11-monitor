// DHT11 single-wire bus simulator, used by the unit tests and by the
// native_sim build of the application.
//
// Time is virtual, in nanoseconds. It only moves forward when the code
// under test reads the line or waits, so a read that would hang on real
// hardware shows up here as a run that never ends. A hang limit catches
// that and calls dht11_sim_on_hang().
//
// The sensor timeline starts at the rising edge at the end of the host
// start signal, like on the real sensor:
//
//   high (resp_delay) | low 80 us | high 80 us |
//   40 x (low 50 us + high 26-28 us for '0' or 70 us for '1') |
//   low 50 us | high (released, pull-up)

#ifndef DHT11_SIM_H
#define DHT11_SIM_H

#include <stdbool.h>
#include <stdint.h>

enum dht11_sim_fault {
    DHT11_SIM_FAULT_NONE = 0,
    DHT11_SIM_FAULT_NO_RESPONSE,   // sensor never drives the line
    DHT11_SIM_FAULT_STUCK_LOW,     // line held low from fault_at_ns on
    DHT11_SIM_FAULT_STUCK_HIGH,    // line held high from fault_at_ns on
};

struct dht11_sim_cfg {
    uint8_t frame[5];          // bytes sent by the sensor, MSB first
    bool device_ready;

    // Waveform timing in ns (defaults: datasheet typical values)
    uint32_t resp_delay_ns;
    uint32_t resp_low_ns;
    uint32_t resp_high_ns;
    uint32_t bit_low_ns;
    uint32_t zero_high_ns;
    uint32_t one_high_ns;
    uint32_t end_low_ns;

    // Cost of the code under test in ns. Zero by default; set them to
    // check how much polling overhead the decoder tolerates.
    uint32_t gpio_read_cost_ns;
    uint32_t busy_wait_overhead_ns;

    enum dht11_sim_fault fault;
    uint64_t fault_at_ns;      // relative to the start-signal rising edge
};

// Limits after which the sim reports a hang: 1 s of virtual time, or a
// number of line reads no bounded read can reach (catches spins that do
// not advance time).
#define DHT11_SIM_HANG_LIMIT_NS    (1000000000ULL)
#define DHT11_SIM_HANG_LIMIT_READS (10000000UL)

// Typical timings, a valid frame for (hum, temp), no fault
void dht11_sim_default_cfg(struct dht11_sim_cfg *cfg, uint8_t hum, uint8_t temp);

// Load a configuration, reset virtual time and bus state
void dht11_sim_reset(const struct dht11_sim_cfg *cfg);

// Bus primitives, called through dht11_port.h
bool dht11_sim_ready(void);
void dht11_sim_drive(int level);       // host drives the line
void dht11_sim_release(void);          // host switches to input
int  dht11_sim_read(void);             // host samples the line
void dht11_sim_delay_us(uint32_t us);  // busy wait
void dht11_sim_sleep_ms(uint32_t ms);  // thread sleep

// For the tests
uint64_t dht11_sim_now_ns(void);
uint32_t dht11_sim_line_reads(void);
bool dht11_sim_hung(void);

// Called once when the hang limit is hit. Weak no-op by default; tests
// override it (longjmp) to get control back from a loop that never ends.
void dht11_sim_on_hang(void);

// Start of the response low, of bit `bit`'s low phase, and of the
// final low, in ns after the rising edge (for placing faults)
uint64_t dht11_sim_t_response(const struct dht11_sim_cfg *cfg);
uint64_t dht11_sim_t_bit(const struct dht11_sim_cfg *cfg, int bit);
uint64_t dht11_sim_t_end(const struct dht11_sim_cfg *cfg);

#endif // DHT11_SIM_H
