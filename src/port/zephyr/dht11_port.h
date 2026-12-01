// DHT11 hardware access for the firmware build: Zephyr GPIO and timing.
// The data pin comes from the devicetree (zephyr,user dht11-gpios),
// PA1 on the Nucleo-F030R8, see boards/nucleo_f030r8.overlay.

#ifndef DHT11_PORT_H
#define DHT11_PORT_H

#include <stdbool.h>
#include <stdint.h>
#include <zephyr/kernel.h>
#include <zephyr/drivers/gpio.h>

static const struct gpio_dt_spec dht11_gpio =
    GPIO_DT_SPEC_GET(DT_PATH(zephyr_user), dht11_gpios);

static inline bool dht11_port_ready(void)
{
    return gpio_is_ready_dt(&dht11_gpio);
}

// Configure the pin as output and drive `level`
static inline void dht11_port_output(int level)
{
    gpio_pin_configure_dt(&dht11_gpio, GPIO_OUTPUT);
    gpio_pin_set_dt(&dht11_gpio, level);
}

static inline void dht11_port_set(int level)
{
    gpio_pin_set_dt(&dht11_gpio, level);
}

// Release the line (input), the sensor drives it from here
static inline void dht11_port_input(void)
{
    gpio_pin_configure_dt(&dht11_gpio, GPIO_INPUT);
}

static inline int dht11_port_read(void)
{
    return gpio_pin_get_dt(&dht11_gpio);
}

static inline void dht11_port_delay_us(uint32_t us)
{
    k_busy_wait(us);
}

static inline void dht11_port_sleep_ms(uint32_t ms)
{
    k_msleep(ms);
}

#endif // DHT11_PORT_H
