#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/drivers/watchdog.h>
#include <zephyr/sys/printk.h>
#include <zephyr/sys/util.h>

// === LED definitions (PA5) ===
#define LED_GPIO_PORT DT_NODELABEL(gpioa)
#define LED_PIN 5
const struct device *led_dev = DEVICE_DT_GET(LED_GPIO_PORT);

// === DHT11 (PA1) ===
#define DHT_PIN 1
#define DHT_GPIO_PORT DT_NODELABEL(gpioa)
const struct device *dht_gpio_dev = DEVICE_DT_GET(DHT_GPIO_PORT);

// === ADC / LDR (PA0) ===
#define ADC_NODE DT_NODELABEL(adc1)
#define ADC_CHANNEL 0
#define BUFFER_SIZE 1
static uint16_t adc_sample_buffer[BUFFER_SIZE];
const struct device *adc_dev = DEVICE_DT_GET(ADC_NODE);

// === Hardware watchdog (STM32 IWDG) ===
// Independent timer that resets the SoC if it is not "fed" in time.
// It is the last line of defence against a thread that stops making
// progress for any reason not already caught by the bounded waits below.
#define WDT_NODE DT_NODELABEL(iwdg)
const struct device *wdt_dev = DEVICE_DT_GET(WDT_NODE);
static int wdt_channel_id = -1;

static struct adc_channel_cfg channel_cfg = {
    .gain = ADC_GAIN_1,
    .reference = ADC_REF_INTERNAL,
    .acquisition_time = ADC_ACQ_TIME_DEFAULT,
    .channel_id = ADC_CHANNEL,
    .differential = 0,
};

static struct adc_sequence sequence = {
    .channels = BIT(ADC_CHANNEL),
    .buffer = adc_sample_buffer,
    .buffer_size = sizeof(adc_sample_buffer),
    .resolution = 12,
};

// === Thread stacks and priority ===
#define STACK_SIZE 1024
#define PRIORITY 5

K_THREAD_STACK_DEFINE(dht_stack, STACK_SIZE);
K_THREAD_STACK_DEFINE(ldr_stack, STACK_SIZE);
K_THREAD_STACK_DEFINE(led_stack, STACK_SIZE);
struct k_thread dht_thread_data;
struct k_thread ldr_thread_data;
struct k_thread led_thread_data;

// === Timing / liveness parameters (one place, so the WCET budget is explicit) ===
#define DHT_PERIOD        K_SECONDS(2)   // DHT sampling period
#define LDR_PERIOD        K_SECONDS(2)   // LDR sampling period
#define LED_EVAL_TIMEOUT  K_MSEC(1000)   // LED thread wakes at least this often
#define HEARTBEAT_STALE_MS 6000          // a producer is "stuck" after 3 missed cycles
#define WDT_TIMEOUT_MS     10000         // > producer period + staleness margin

// DHT11 single-wire protocol bounds (worst case, in microseconds).
// Every wait on the sensor line is capped by one of these, so the read
// routine has a bounded worst-case execution time and can never hang.
#define DHT_RESP_TIMEOUT_US 200          // sensor's 80 us low / 80 us high response phases
#define DHT_BIT_TIMEOUT_US  200          // start-of-bit low, and the long high of a '1'
#define DHT_BIT_SAMPLE_US   45           // sample point between a '0' (~27 us) and a '1' (~70 us) high

// === Shared sensor state, grouped into one struct ===
struct sensor_data {
    uint8_t temp;
    uint8_t hum;
    uint16_t ldr;
};
static struct sensor_data shared = {0};

// Liveness timestamps: each producer stamps the uptime at the end of
// every loop iteration. The LED thread uses them to decide whether the
// system is healthy enough to keep feeding the watchdog.
static int64_t last_dht_ms;
static int64_t last_ldr_ms;

// Protects "shared" AND the heartbeat timestamps, so the LED thread never
// sees a torn combination and never races the producers on the int64 stamps
// (64-bit writes are not atomic on Cortex-M0).
K_MUTEX_DEFINE(data_mutex);

// Wakes the LED thread whenever a sensor thread publishes fresh data,
// instead of the LED thread polling on a fixed timer. Count capped at 1:
// several "give"s before a "take" collapse into one wake-up (event flag).
K_SEM_DEFINE(data_ready_sem, 0, 1);

// Busy-wait until the DHT line reaches `level`, for at most `max_us`
// microseconds. Returns the microseconds actually waited, or -1 on
// timeout. This is the single primitive that turns every unbounded
// "while (gpio_pin_get(...) ...);" spin into a bounded one.
static int dht_wait_level(int level, uint32_t max_us)
{
    uint32_t waited = 0;
    while (gpio_pin_get(dht_gpio_dev, DHT_PIN) != level) {
        if (waited >= max_us) {
            return -1;              // bounded: give up instead of spinning forever
        }
        k_busy_wait(1);
        waited++;
    }
    return (int)waited;
}

// === DHT11 read function (bounded) ===
// Return codes:
//   0  success
//  -1  GPIO device not ready
//  -2  no response (line never dropped)
//  -3  checksum mismatch
//  -4  timeout waiting for a response edge
//  -5  timeout waiting for a bit edge
int dht_read_real(uint8_t *temperature, uint8_t *humidity) {
    if (!device_is_ready(dht_gpio_dev)) return -1;

    // Start signal: hold the line low ~20 ms, release high, then listen.
    gpio_pin_configure(dht_gpio_dev, DHT_PIN, GPIO_OUTPUT);
    gpio_pin_set(dht_gpio_dev, DHT_PIN, 0);
    k_sleep(K_MSEC(20));
    gpio_pin_set(dht_gpio_dev, DHT_PIN, 1);
    k_busy_wait(30);
    gpio_pin_configure(dht_gpio_dev, DHT_PIN, GPIO_INPUT);

    // Wait for the sensor to pull the line low (was already bounded).
    uint32_t timeout = 100;
    while (gpio_pin_get(dht_gpio_dev, DHT_PIN) == 1 && timeout--) k_busy_wait(1);
    if (!timeout) return -2;

    // Sensor response: ~80 us low, then ~80 us high. Both bounded now.
    if (dht_wait_level(1, DHT_RESP_TIMEOUT_US) < 0) return -4;  // end of the 80 us low
    if (dht_wait_level(0, DHT_RESP_TIMEOUT_US) < 0) return -4;  // end of the 80 us high

    // Read the 40 bits (5 bytes).
    uint8_t data[5] = {0};
    for (int i = 0; i < 40; i++) {
        // Each bit starts with ~50 us low; wait (bounded) for the high.
        if (dht_wait_level(1, DHT_BIT_TIMEOUT_US) < 0) return -5;

        // Sample partway through the high pulse: still high => '1'.
        k_busy_wait(DHT_BIT_SAMPLE_US);
        if (gpio_pin_get(dht_gpio_dev, DHT_PIN)) {
            data[i / 8] |= (1 << (7 - (i % 8)));
            // Wait (bounded) for the long high of a '1' to end.
            if (dht_wait_level(0, DHT_BIT_TIMEOUT_US) < 0) return -5;
        }
    }

    if ((data[0] + data[1] + data[2] + data[3]) != data[4]) return -3;

    *humidity = data[0];
    *temperature = data[2];
    return 0;
}

// === DHT11 thread ===
void dht_thread(void *arg1, void *arg2, void *arg3) {
    uint8_t local_temp = 0, local_hum = 0;
    while (1) {
        int ret = dht_read_real(&local_temp, &local_hum);
        if (ret == 0) {
            printk("DHT11 Temp: %d C  Hum: %d%%\n", local_temp, local_hum);

            k_mutex_lock(&data_mutex, K_FOREVER);
            shared.temp = local_temp;
            shared.hum = local_hum;
            k_mutex_unlock(&data_mutex);

            k_sem_give(&data_ready_sem);
        } else {
            printk("DHT11 error (code %d)\n", ret);
        }

        // Heartbeat: the thread completed a loop iteration and is alive.
        // Stamped on error too — a flaky sensor must not trip the watchdog;
        // only a genuine hang (no iteration at all) should.
        k_mutex_lock(&data_mutex, K_FOREVER);
        last_dht_ms = k_uptime_get();
        k_mutex_unlock(&data_mutex);

        k_sleep(DHT_PERIOD);
    }
}

// === LDR thread ===
void ldr_thread(void *arg1, void *arg2, void *arg3) {
    while (1) {
        int ret = adc_read(adc_dev, &sequence);
        if (ret == 0) {
            uint16_t local_ldr = adc_sample_buffer[0];
            printk("LDR (raw ADC): %d\n", local_ldr);

            k_mutex_lock(&data_mutex, K_FOREVER);
            shared.ldr = local_ldr;
            k_mutex_unlock(&data_mutex);

            k_sem_give(&data_ready_sem);
        } else {
            printk("ADC read error (err %d)\n", ret);
        }

        k_mutex_lock(&data_mutex, K_FOREVER);
        last_ldr_ms = k_uptime_get();
        k_mutex_unlock(&data_mutex);

        k_sleep(LDR_PERIOD);
    }
}

// === LED thread: event-driven, and the watchdog's keeper ===
void led_thread(void *arg1, void *arg2, void *arg3) {
    while (1) {
        // Wait for "new data", but time out so the LED is re-evaluated
        // and the watchdog logic runs even if a producer stalls.
        k_sem_take(&data_ready_sem, LED_EVAL_TIMEOUT);

        struct sensor_data snapshot;
        int64_t now, dht_age, ldr_age;

        k_mutex_lock(&data_mutex, K_FOREVER);
        snapshot = shared;
        now = k_uptime_get();
        dht_age = now - last_dht_ms;
        ldr_age = now - last_ldr_ms;
        k_mutex_unlock(&data_mutex);

        // Control logic (unchanged).
        if (snapshot.temp > 28 || snapshot.hum > 90 || snapshot.ldr > 3000) {
            gpio_pin_set(led_dev, LED_PIN, 1);
        } else {
            gpio_pin_set(led_dev, LED_PIN, 0);
        }

        // Feed the watchdog ONLY while both producers are proven alive.
        // If either heartbeat goes stale, we stop feeding on purpose and
        // let the watchdog reset the board into a known-good state.
        if (wdt_channel_id >= 0 &&
            dht_age < HEARTBEAT_STALE_MS && ldr_age < HEARTBEAT_STALE_MS) {
            wdt_feed(wdt_dev, wdt_channel_id);
        }
    }
}

// Configure and start the independent watchdog. On failure the system
// runs without it rather than refusing to boot, but says so on the log.
static void watchdog_init(void)
{
    if (!device_is_ready(wdt_dev)) {
        printk("WARNING: watchdog not ready, running without it\n");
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
        printk("WARNING: wdt_install_timeout failed (%d)\n", wdt_channel_id);
        return;
    }

    // Keep the watchdog paused while halted in the debugger, so a breakpoint
    // during development does not trigger a reset.
    if (wdt_setup(wdt_dev, WDT_OPT_PAUSE_HALT_DEBUG) < 0) {
        printk("WARNING: wdt_setup failed\n");
        wdt_channel_id = -1;
    }
}

// === MAIN ===
void main(void) {
    printk("Starting DHT11 + LDR with LED (mutex + semaphore + watchdog)...\n");

    if (!device_is_ready(adc_dev)) {
        printk("ADC device not ready\n");
        return;
    }

    int ret = adc_channel_setup(adc_dev, &channel_cfg);
    if (ret) {
        printk("ADC setup error (err %d)\n", ret);
        return;
    }

    if (!device_is_ready(led_dev)) {
        printk("LED device not ready\n");
        return;
    }

    ret = gpio_pin_configure(led_dev, LED_PIN, GPIO_OUTPUT_ACTIVE);
    if (ret) {
        printk("LED config error (err %d)\n", ret);
        return;
    }
    gpio_pin_set(led_dev, LED_PIN, 0); // LED off at startup

    // Seed the heartbeats so the first ~2 s cycle is not seen as stale.
    last_dht_ms = k_uptime_get();
    last_ldr_ms = k_uptime_get();

    watchdog_init();

    k_thread_create(&dht_thread_data, dht_stack, STACK_SIZE,
                    dht_thread, NULL, NULL, NULL,
                    PRIORITY, 0, K_NO_WAIT);

    k_thread_create(&ldr_thread_data, ldr_stack, STACK_SIZE,
                    ldr_thread, NULL, NULL, NULL,
                    PRIORITY, 0, K_NO_WAIT);

    k_thread_create(&led_thread_data, led_stack, STACK_SIZE,
                    led_thread, NULL, NULL, NULL,
                    PRIORITY, 0, K_NO_WAIT);
}