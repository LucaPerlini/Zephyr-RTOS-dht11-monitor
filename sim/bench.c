// Simulated test bench for the native_sim build.
//
// Plays a fixed scenario on the simulated sensors and logs what the LED
// does, so the whole application (threads, mutex, semaphore, heartbeats,
// watchdog) can be run and checked without the board:
//
//   time   event                                  expected
//   0 s    room: 23 C, 55 %RH, LDR 1500           LED off
//   6 s    LDR covered: raw 3400                  LED on
//   11 s   LDR uncovered                          LED off
//   14 s   sensor warmed in the hand: 30 C        LED on
//   19 s   back to 23 C                           LED off
//   22 s   breath on the sensor: 93 %RH           LED on
//   26 s   back to 55 %RH                         LED off
//   28 s   DHT11 data wire disconnected           error -2 each read, no reset
//   34 s   DHT11 reconnected                      readings come back
//
// With CONFIG_APP_FAULT_HANG the DHT thread also hangs at
// CONFIG_APP_FAULT_AFTER_S: the watchdog should reset the simulated SoC.
// After a reset only the first step is played, for a few seconds.

#include <zephyr/kernel.h>
#include <zephyr/init.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/drivers/adc/adc_emul.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/gpio/gpio_emul.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/util.h>

#include "posix_board_if.h"
#include "bench.h"
#include "dht11_sim.h"

// Host side, sim/boot_count_bottom.c
int sim_boot_count(void);
void sim_bench_finished(void);

#define bench_printk(fmt, ...)                                      \
    do {                                                            \
        uint32_t ms_ = k_uptime_get_32();                           \
        printk("[%4u.%03u] [bench] " fmt, ms_ / 1000U, ms_ % 1000U, \
               ##__VA_ARGS__);                                      \
    } while (0)

struct step {
    uint32_t at_ms;
    const char *what;
    uint8_t temp;
    uint8_t hum;
    uint16_t ldr;
    bool dht_connected;
};

static const struct step scenario[] = {
    {     0, "room: 23 C, 55 %RH, LDR 1500",     23, 55, 1500, true  },
    {  6000, "LDR covered: raw 3400",             23, 55, 3400, true  },
    { 11000, "LDR uncovered",                     23, 55, 1500, true  },
    { 14000, "sensor warmed in the hand: 30 C",   30, 55, 1500, true  },
    { 19000, "back to 23 C",                      23, 55, 1500, true  },
    { 22000, "breath on the sensor: 93 %RH",      23, 93, 1500, true  },
    { 26000, "back to 55 %RH",                    23, 55, 1500, true  },
    { 28000, "DHT11 data wire disconnected",      23, 55, 1500, false },
    { 34000, "DHT11 reconnected",                 23, 55, 1500, true  },
};

#define SECOND_BOOT_RUN_MS 8000

#ifdef CONFIG_APP_FAULT_HANG
#define FIRST_BOOT_RUN_MS ((CONFIG_APP_FAULT_AFTER_S + 40) * 1000U)
#else
#define FIRST_BOOT_RUN_MS 42000U
#endif

static int boot;

static const struct step *current_step(void)
{
    uint32_t now = k_uptime_get_32();
    size_t steps = (boot == 1) ? ARRAY_SIZE(scenario) : 1;
    const struct step *s = &scenario[0];

    for (size_t i = 0; i < steps; i++) {
        if (now >= scenario[i].at_ms) {
            s = &scenario[i];
        }
    }
    return s;
}

void bench_dht11_prepare(void)
{
    const struct step *s = current_step();
    struct dht11_sim_cfg cfg;

    dht11_sim_default_cfg(&cfg, s->hum, s->temp);
    if (!s->dht_connected) {
        cfg.fault = DHT11_SIM_FAULT_NO_RESPONSE;   // line stays pulled up
    }
    dht11_sim_reset(&cfg);
}

// LDR on the emulated ADC: raw value of the current step
static int ldr_raw(const struct device *dev, unsigned int chan, void *data,
                   uint32_t *result)
{
    ARG_UNUSED(dev);
    ARG_UNUSED(chan);
    ARG_UNUSED(data);
    *result = current_step()->ldr;
    return 0;
}

static int bench_init(void)
{
    const struct device *adc = DEVICE_DT_GET(DT_IO_CHANNELS_CTLR(DT_PATH(zephyr_user)));

    boot = sim_boot_count();
    printk("\n===== simulated boot %d%s =====\n", boot,
           boot > 1 ? " (after reset)" : "");
    return adc_emul_raw_value_func_set(adc, DT_IO_CHANNELS_INPUT(DT_PATH(zephyr_user)),
                                       ldr_raw, NULL);
}
SYS_INIT(bench_init, APPLICATION, 99);

// Logs scenario steps and LED changes, and ends the run
static void bench_thread(void *a, void *b, void *c)
{
    const struct gpio_dt_spec led = GPIO_DT_SPEC_GET(DT_ALIAS(led0), gpios);
    uint32_t end_ms = (boot == 1) ? FIRST_BOOT_RUN_MS : SECOND_BOOT_RUN_MS;
    const struct step *shown = NULL;
    int led_state = -1;

    while (1) {
        const struct step *s = current_step();
        if (s != shown) {
            bench_printk("%s\n", s->what);
            shown = s;
        }

        int v = gpio_emul_output_get(led.port, led.pin);
        if (v != led_state) {
            bench_printk("LED %s\n", v ? "ON" : "off");
            led_state = v;
        }

        if (k_uptime_get_32() >= end_ms) {
            bench_printk("end of scenario\n");
            sim_bench_finished();
            posix_exit(0);
        }
        k_msleep(10);
    }
}
K_THREAD_DEFINE(bench, 1024, bench_thread, NULL, NULL, NULL, 8, 0, 0);
