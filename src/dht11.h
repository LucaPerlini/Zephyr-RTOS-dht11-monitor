// DHT11 temperature / humidity sensor, single-wire protocol.
//
// Every wait on the line is bounded, so a read always returns within a
// known time, also when the sensor is missing or the line is stuck.

#ifndef DHT11_H
#define DHT11_H

#include <stdbool.h>
#include <stdint.h>

// Return codes of dht11_read()
enum dht11_status {
    DHT11_OK               =  0,
    DHT11_ERR_NOT_READY    = -1,   // GPIO device not ready
    DHT11_ERR_NO_RESPONSE  = -2,   // sensor never pulled the line low
    DHT11_ERR_CHECKSUM     = -3,   // checksum mismatch
    DHT11_ERR_RESP_TIMEOUT = -4,   // timeout waiting for a response edge
    DHT11_ERR_BIT_TIMEOUT  = -5,   // timeout waiting for a bit edge
};

// Protocol timing. Every wait on the line is capped by one of the
// *_TIMEOUT_US values, which is what bounds the read time. They count
// polling steps of 1 us plus overhead, so the real limits are longer
// (see wait_level() in dht11.c).
#define DHT11_START_LOW_MS      20   // host start signal: line held low
#define DHT11_START_HIGH_US     30   // host drives high before releasing
#define DHT11_START_TIMEOUT_US 100   // sensor must pull the line low within this
#define DHT11_RESP_TIMEOUT_US  200   // sensor response: 80 us low, then 80 us high
#define DHT11_BIT_TIMEOUT_US   200   // start-of-bit low, and the long high of a '1'
#define DHT11_BIT_SAMPLE_US     45   // sample between a '0' high (~27 us) and a '1' high (~70 us)

// Read one frame. On DHT11_OK, *temperature (C) and *humidity (%RH) are set.
int dht11_read(uint8_t *temperature, uint8_t *humidity);

// Checksum rule from the datasheet: byte 4 is the low 8 bits of the sum
// of bytes 0..3.
bool dht11_checksum_ok(const uint8_t data[5]);

#endif // DHT11_H
