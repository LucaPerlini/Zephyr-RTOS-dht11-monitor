// DHT11 driver. Hardware access goes through dht11_port.h: the firmware
// build maps it to Zephyr GPIO and timing calls (src/port/zephyr), the
// tests and the simulator map it to a simulated sensor.

#include "dht11.h"
#include "dht11_port.h"

// Busy-wait until the line reaches `level`, for at most `max_us` polling
// steps of 1 us. Returns the number of steps waited, or -1 on timeout.
// Used for every wait on the line. The GPIO read and the calls add to each
// step, so on the board a step lasts about 5.7 us (estimate, see
// docs/timing-analysis.md, section 4).
static int wait_level(int level, uint32_t max_us)
{
    uint32_t waited = 0;
    while (dht11_port_read() != level) {
        if (waited >= max_us) {
            return -1;              // give up instead of spinning forever
        }
        dht11_port_delay_us(1);
        waited++;
    }
    return (int)waited;
}

bool dht11_checksum_ok(const uint8_t data[5])
{
    uint8_t sum = (uint8_t)(data[0] + data[1] + data[2] + data[3]);
    return sum == data[4];
}

int dht11_read(uint8_t *temperature, uint8_t *humidity)
{
    if (!dht11_port_ready()) {
        return DHT11_ERR_NOT_READY;
    }

    // Start signal: hold the line low ~20 ms, release high, then listen.
    dht11_port_output(0);
    dht11_port_sleep_ms(DHT11_START_LOW_MS);
    dht11_port_set(1);
    dht11_port_delay_us(DHT11_START_HIGH_US);
    dht11_port_input();

    // Wait for the sensor to pull the line low.
    if (wait_level(0, DHT11_START_TIMEOUT_US) < 0) {
        return DHT11_ERR_NO_RESPONSE;
    }

    // Sensor response phase: ~80 us low, then ~80 us high.
    if (wait_level(1, DHT11_RESP_TIMEOUT_US) < 0) {
        return DHT11_ERR_RESP_TIMEOUT;      // end of the 80 us low
    }
    if (wait_level(0, DHT11_RESP_TIMEOUT_US) < 0) {
        return DHT11_ERR_RESP_TIMEOUT;      // end of the 80 us high
    }

    // Read the 40 bits (5 bytes), MSB first.
    uint8_t data[5] = {0};
    for (int i = 0; i < 40; i++) {
        // Each bit starts with ~50 us low, then a high pulse.
        if (wait_level(1, DHT11_BIT_TIMEOUT_US) < 0) {
            return DHT11_ERR_BIT_TIMEOUT;
        }

        // Sample partway through the high pulse: still high means '1'.
        dht11_port_delay_us(DHT11_BIT_SAMPLE_US);
        if (dht11_port_read()) {
            data[i / 8] |= (uint8_t)(1 << (7 - (i % 8)));
            // Wait for the long high of a '1' to end before the next bit.
            if (wait_level(0, DHT11_BIT_TIMEOUT_US) < 0) {
                return DHT11_ERR_BIT_TIMEOUT;
            }
        }
    }

    if (!dht11_checksum_ok(data)) {
        return DHT11_ERR_CHECKSUM;
    }

    *humidity = data[0];
    *temperature = data[2];
    return DHT11_OK;
}
