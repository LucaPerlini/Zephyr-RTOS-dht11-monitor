#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/drivers/watchdog.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/util.h>

#include "dht11.h"
#include "monitor_logic.h"

// printk with the uptime in front, e.g. "[  12.345] LDR (raw ADC): 1500"
#define ts_printk(fmt, ...)                                         \
    do {                                                            \
        uint32_t ms_ = k_uptime_get_32();                           \
        printk("[%4u.%03u] " fmt, ms_ / 1000U, ms_ % 1000U,         \
               ##__VA_ARGS__);                                      \
    } while (0)

// === LED (devicetree alias led0: PA5 on the Nucleo) ===
static const struct gpio_dt_spec led = GPIO_DT_SPEC_GET(DT_ALIAS(led0), gpios);

// === ADC / LDR (zephyr,user io-channels: ADC1 channel 0 on PA0) ===
// Gain, reference and 12-bit resolution are set in the devicetree overlay.
static const struct adc_dt_spec ldr_adc = ADC_DT_SPEC_GET(DT_PATH(zephyr_user));
static uint16_t adc_sample;
static struct adc_sequence sequence = {
    .buffer = &adc_sample,
    .buffer_size = sizeof(adc_sample),
};

// === Hardware watchdog (devicetree alias watchdog0: the IWDG) ===
// Independent timer that resets the chip if it is not fed in time.
// Catches a thread that stops making progress for some reason the
// bounded waits in the DHT11 driver don't already handle.
static const struct device *const wdt_dev = DEVICE_DT_GET(DT_ALIAS(watchdog0));
static int wdt_channel_id = -1;

// === Thread stacks and priority ===
// A stack overflow on any of these is caught by CONFIG_STACK_SENTINEL
// (set in prj.conf), which checks a guard word at the end of each stack.
#define STACK_SIZE 1024
#define PRIORITY 5

K_THREAD_STACK_DEFINE(dht_stack, STACK_SIZE);
K_THREAD_STACK_DEFINE(ldr_stack, STACK_SIZE);
K_THREAD_STACK_DEFINE(led_stack, STACK_SIZE);
struct k_thread dht_thread_data;
struct k_thread ldr_thread_data;
struct k_thread led_thread_data;

// === Timing and liveness parameters (kept in one place) ===
#define DHT_PERIOD        K_SECONDS(2)   // DHT sampling period
#define LDR_PERIOD        K_SECONDS(2)   // LDR sampling period
#define LED_EVAL_TIMEOUT  K_MSEC(1000)   // LED thread wakes at least this often
#define WDT_TIMEOUT_MS     10000         // larger than producer period plus staleness margin
// HEARTBEAT_STALE_MS and the alarm thresholds are in monitor_logic.h

// === Shared sensor state, grouped into one struct ===
static struct sensor_data shared = {0};

// Each producer writes the current uptime here at the end of every loop.
// The LED thread reads them to decide whether to keep feeding the watchdog.
static int64_t last_dht_ms;
static int64_t last_ldr_ms;

// Protects both "shared" and the two timestamps above. So the LED thread
// never reads a half-updated snapshot, and the 64-bit timestamp writes
// (not atomic on Cortex-M0) stay safe against the producers.
K_MUTEX_DEFINE(data_mutex);

// Signals the LED thread when a producer has new data, instead of letting
// it poll on a timer. Max count 1, so several gives before a take collapse
// into a single wake-up.
K_SEM_DEFINE(data_ready_sem, 0, 1);

// === DHT11 thread ===
void dht_thread(void *arg1, void *arg2, void *arg3) {
    uint8_t local_temp = 0, local_hum = 0;
    while (1) {
#ifdef CONFIG_APP_FAULT_HANG
        // Test build only: the thread stops here for good, as if stuck.
        if (k_uptime_get() >= CONFIG_APP_FAULT_AFTER_S * 1000LL) {
            ts_printk("FAULT INJECTION: DHT thread hangs now\n");
            k_sleep(K_FOREVER);
        }
#endif
        int ret = dht11_read(&local_temp, &local_hum);
        if (ret == DHT11_OK) {
            ts_printk("DHT11 Temp: %d C  Hum: %d%%\n", local_temp, local_hum);

            k_mutex_lock(&data_mutex, K_FOREVER);
            shared.temp = local_temp;
            shared.hum = local_hum;
            k_mutex_unlock(&data_mutex);

            k_sem_give(&data_ready_sem);
        } else {
            ts_printk("DHT11 error (code %d)\n", ret);
        }

        // Update the heartbeat: the loop ran, so the thread is alive.
        // Done on errors too. A flaky sensor shouldn't trip the watchdog,
        // only a real hang where no iteration completes at all.
        k_mutex_lock(&data_mutex, K_FOREVER);
        last_dht_ms = k_uptime_get();
        k_mutex_unlock(&data_mutex);

        k_sleep(DHT_PERIOD);
    }
}

// === LDR thread ===
void ldr_thread(void *arg1, void *arg2, void *arg3) {
    while (1) {
        int ret = adc_read_dt(&ldr_adc, &sequence);
        if (ret == 0) {
            uint16_t local_ldr = adc_sample;
            ts_printk("LDR (raw ADC): %d\n", local_ldr);

            k_mutex_lock(&data_mutex, K_FOREVER);
            shared.ldr = local_ldr;
            k_mutex_unlock(&data_mutex);

            k_sem_give(&data_ready_sem);
        } else {
            ts_printk("ADC read error (err %d)\n", ret);
        }

        k_mutex_lock(&data_mutex, K_FOREVER);
        last_ldr_ms = k_uptime_get();
        k_mutex_unlock(&data_mutex);

        k_sleep(LDR_PERIOD);
    }
}

// === LED thread: event-driven, and it feeds the watchdog ===
void led_thread(void *arg1, void *arg2, void *arg3) {
    while (1) {
        // Wake on new data, but time out so the LED and the watchdog
        // logic still run if a producer stalls.
        k_sem_take(&data_ready_sem, LED_EVAL_TIMEOUT);

        struct sensor_data snapshot;
        int64_t now, dht_age, ldr_age;

        k_mutex_lock(&data_mutex, K_FOREVER);
        snapshot = shared;
        now = k_uptime_get();
        dht_age = now - last_dht_ms;
        ldr_age = now - last_ldr_ms;
        k_mutex_unlock(&data_mutex);

        // Alarm logic.
        gpio_pin_set_dt(&led, alarm_active(&snapshot) ? 1 : 0);

        // Feed the watchdog only while both producers look alive. If either
        // timestamp goes stale, stop feeding on purpose and let the watchdog
        // reset the board into a known-good state.
        if (wdt_channel_id >= 0 && producers_alive(dht_age, ldr_age)) {
            wdt_feed(wdt_dev, wdt_channel_id);
        }
    }
}

// Set up the independent watchdog. If any step fails, log it and run
// without the watchdog rather than block startup.
static void watchdog_init(void)
{
    if (!device_is_ready(wdt_dev)) {
        ts_printk("WARNING: watchdog not ready, running without it\n");
        return;
    }

    struct wdt_timeout_cfg cfg = {
        .window.min = 0,
        .window.max = WDT_TIMEOUT_MS,
        .callback = NULL,                 // IWDG resets directly, no pre-warning
        .flags = WDT_FLAG_RESET_SOC,
    };

    wdt_channel_id = wdt_install_timeout(wdt_dev, &cfg);
    if (wdt_channel_id < 0) {
        ts_printk("WARNING: wdt_install_timeout failed (%d)\n", wdt_channel_id);
        return;
    }

    // Pause the watchdog when the core is halted in the debugger, so a
    // breakpoint during development doesn't cause a reset. Not every
    // watchdog supports this, so fall back to a plain setup.
    int err = wdt_setup(wdt_dev, WDT_OPT_PAUSE_HALTED_BY_DBG);
    if (err == -ENOTSUP) {
        err = wdt_setup(wdt_dev, 0);
    }
    if (err < 0) {
        ts_printk("WARNING: wdt_setup failed (%d)\n", err);
        wdt_channel_id = -1;
    }
}

// === MAIN ===
int main(void) {
    ts_printk("Starting DHT11 + LDR with LED (mutex + semaphore + watchdog)...\n");

    if (!adc_is_ready_dt(&ldr_adc)) {
        ts_printk("ADC device not ready\n");
        return -ENODEV;
    }

    int ret = adc_channel_setup_dt(&ldr_adc);
    if (ret) {
        ts_printk("ADC setup error (err %d)\n", ret);
        return ret;
    }
    (void)adc_sequence_init_dt(&ldr_adc, &sequence);

    if (!gpio_is_ready_dt(&led)) {
        ts_printk("LED device not ready\n");
        return -ENODEV;
    }

    ret = gpio_pin_configure_dt(&led, GPIO_OUTPUT_INACTIVE);   // LED off at startup
    if (ret) {
        ts_printk("LED config error (err %d)\n", ret);
        return ret;
    }

    // Seed the timestamps so the first ~2 s cycle isn't seen as stale.
    last_dht_ms = k_uptime_get();
    last_ldr_ms = k_uptime_get();

    watchdog_init();

    k_thread_create(&dht_thread_data, dht_stack, STACK_SIZE,
                    dht_thread, NULL, NULL, NULL,
                    PRIORITY, 0, K_NO_WAIT);
    k_thread_name_set(&dht_thread_data, "dht");

    k_thread_create(&ldr_thread_data, ldr_stack, STACK_SIZE,
                    ldr_thread, NULL, NULL, NULL,
                    PRIORITY, 0, K_NO_WAIT);
    k_thread_name_set(&ldr_thread_data, "ldr");

    k_thread_create(&led_thread_data, led_stack, STACK_SIZE,
                    led_thread, NULL, NULL, NULL,
                    PRIORITY, 0, K_NO_WAIT);
    k_thread_name_set(&led_thread_data, "led");

    return 0;
}
