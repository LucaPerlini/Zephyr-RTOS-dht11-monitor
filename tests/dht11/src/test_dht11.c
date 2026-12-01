// Unit tests for the DHT11 driver (src/dht11.c), run against the bus
// simulator (sim/dht11_sim.c) in virtual time.
//
//  - one test per return code
//  - regression tests for the two bugs found in the first version
//  - every realistic value pair
//  - stuck-line faults injected at every microsecond of the frame
//  - response-delay, bit-timing and polling-overhead sweeps
//
// The sweeps print their statistics, so the test log doubles as the
// verification report.

#include <setjmp.h>
#include <zephyr/ztest.h>

#include "dht11.h"
#include "dht11_sim.h"

#define HUNG 999
#define US_TO_NS(x) ((uint64_t)(x) * 1000ULL)

// Upper bound of one read with 1 us per polling iteration and no other
// overhead: start signal, start window, two response waits, and per bit
// two waits plus the sample delay.
#define WCET_BOUND_US (DHT11_START_LOW_MS * 1000 + DHT11_START_HIGH_US +   \
                       DHT11_START_TIMEOUT_US + 2 * DHT11_RESP_TIMEOUT_US + \
                       40 * (2 * DHT11_BIT_TIMEOUT_US + DHT11_BIT_SAMPLE_US))

// Upper bound of line reads in one read, whatever each read costs: a
// wait of max_us does at most max_us + 1 reads, plus one sample per bit.
#define MAX_LINE_READS ((DHT11_START_TIMEOUT_US + 1) +                   \
                        2 * (DHT11_RESP_TIMEOUT_US + 1) +                \
                        40 * (2 * (DHT11_BIT_TIMEOUT_US + 1) + 1))

struct result {
    int code;
    uint8_t t;
    uint8_t h;
    uint64_t elapsed_ns;
    uint32_t reads;
};

// Static, so it survives the longjmp out of a hung read
static struct result res;
static jmp_buf hang_jmp;

void dht11_sim_on_hang(void)
{
    longjmp(hang_jmp, 1);
}

static struct result run(const struct dht11_sim_cfg *cfg)
{
    res = (struct result){ .t = 0xEE, .h = 0xEE };
    dht11_sim_reset(cfg);
    if (setjmp(hang_jmp) == 0) {
        res.code = dht11_read(&res.t, &res.h);
    } else {
        res.code = HUNG;
    }
    res.elapsed_ns = dht11_sim_now_ns();
    res.reads = dht11_sim_line_reads();
    return res;
}

static struct dht11_sim_cfg base(void)
{
    struct dht11_sim_cfg c;
    dht11_sim_default_cfg(&c, 55, 24);
    return c;
}

static uint32_t rng = 12345;
static uint8_t rand_u8(uint8_t lo, uint8_t hi)
{
    rng = rng * 1103515245u + 12345u;
    return (uint8_t)(lo + (rng >> 16) % (hi - lo + 1));
}

// === One test per return code ===

ZTEST(dht11, test_code_0_ok)
{
    struct dht11_sim_cfg c = base();
    struct result r = run(&c);

    zassert_equal(r.code, DHT11_OK, "got %d", r.code);
    zassert_equal(r.t, 24);
    zassert_equal(r.h, 55);
}

ZTEST(dht11, test_code_1_not_ready)
{
    struct dht11_sim_cfg c = base();
    c.device_ready = false;
    zassert_equal(run(&c).code, DHT11_ERR_NOT_READY);
}

ZTEST(dht11, test_code_2_no_response)
{
    // Sensor missing or data wire open: the pull-up keeps the line high
    struct dht11_sim_cfg c = base();
    c.fault = DHT11_SIM_FAULT_NO_RESPONSE;
    struct result r = run(&c);

    zassert_equal(r.code, DHT11_ERR_NO_RESPONSE, "got %d", r.code);
}

ZTEST(dht11, test_code_3_checksum)
{
    struct dht11_sim_cfg c = base();
    c.frame[4] ^= 0x01;
    zassert_equal(run(&c).code, DHT11_ERR_CHECKSUM);
}

ZTEST(dht11, test_code_4_response_low_stuck)
{
    struct dht11_sim_cfg c = base();
    c.fault = DHT11_SIM_FAULT_STUCK_LOW;
    c.fault_at_ns = dht11_sim_t_response(&c) + US_TO_NS(10);
    zassert_equal(run(&c).code, DHT11_ERR_RESP_TIMEOUT);
}

ZTEST(dht11, test_code_4_response_high_stuck)
{
    struct dht11_sim_cfg c = base();
    c.fault = DHT11_SIM_FAULT_STUCK_HIGH;
    c.fault_at_ns = dht11_sim_t_response(&c) + c.resp_low_ns + US_TO_NS(10);
    zassert_equal(run(&c).code, DHT11_ERR_RESP_TIMEOUT);
}

ZTEST(dht11, test_code_5_bit_low_stuck)
{
    struct dht11_sim_cfg c = base();
    c.fault = DHT11_SIM_FAULT_STUCK_LOW;
    c.fault_at_ns = dht11_sim_t_bit(&c, 17) + US_TO_NS(10);
    zassert_equal(run(&c).code, DHT11_ERR_BIT_TIMEOUT);
}

ZTEST(dht11, test_code_5_bit_high_stuck)
{
    // Bit 3 of 55 (0b00110111) is a '1'; stuck inside its high pulse
    struct dht11_sim_cfg c = base();
    c.fault = DHT11_SIM_FAULT_STUCK_HIGH;
    c.fault_at_ns = dht11_sim_t_bit(&c, 3) + c.bit_low_ns + US_TO_NS(10);
    zassert_equal(run(&c).code, DHT11_ERR_BIT_TIMEOUT);
}

// === Regression tests for the bugs found in the first version ===

// The first version counted the start window with "timeout--" in the
// loop condition. When the count ran out it wrapped to UINT32_MAX, the
// "if (!timeout)" check missed it, and a missing sensor came back as -4.
// A late response was then decoded one phase early (bit-shifted frame).
ZTEST(dht11, test_regression_late_response_is_no_response)
{
    struct dht11_sim_cfg c = base();
    c.resp_delay_ns = US_TO_NS(150);   // spec: 20-40 us
    struct result r = run(&c);

    zassert_equal(r.code, DHT11_ERR_NO_RESPONSE, "got %d", r.code);
}

// The checksum is the low 8 bits of the byte sum (datasheet). The first
// version compared the full sum, so a valid frame with a sum above 255
// failed. No effect with DHT11 value ranges, checked here for the rule.
ZTEST(dht11, test_regression_checksum_low_byte)
{
    struct dht11_sim_cfg c = base();
    c.frame[0] = 90;
    c.frame[2] = 200;
    c.frame[4] = (uint8_t)(90 + 200);   // 290 -> 34
    struct result r = run(&c);

    zassert_equal(r.code, DHT11_OK, "got %d", r.code);
    zassert_equal(r.h, 90);
    zassert_equal(r.t, 200);
}

ZTEST(dht11, test_checksum_rule)
{
    const uint8_t ok1[5]  = { 55, 0, 24, 0, 79 };
    const uint8_t ok2[5]  = { 255, 255, 255, 255, (uint8_t)(4 * 255) };
    const uint8_t bad1[5] = { 55, 0, 24, 0, 78 };
    const uint8_t bad2[5] = { 90, 0, 200, 0, 34 + 1 };

    zassert_true(dht11_checksum_ok(ok1));
    zassert_true(dht11_checksum_ok(ok2));
    zassert_false(dht11_checksum_ok(bad1));
    zassert_false(dht11_checksum_ok(bad2));
}

// === Every realistic value pair ===

ZTEST(dht11, test_all_value_pairs)
{
    unsigned frames = 0;

    for (int h = 0; h <= 100; h++) {
        for (int t = 0; t <= 60; t++) {
            struct dht11_sim_cfg c;
            dht11_sim_default_cfg(&c, (uint8_t)h, (uint8_t)t);
            // Decimal bytes are not used by the DHT11 but are part of
            // the frame and of the checksum
            c.frame[1] = (uint8_t)((h * 7) % 10);
            c.frame[3] = (uint8_t)((t * 3) % 10);
            c.frame[4] = (uint8_t)(c.frame[0] + c.frame[1] + c.frame[2] + c.frame[3]);

            struct result r = run(&c);
            zassert_equal(r.code, DHT11_OK, "H=%d T=%d: got %d", h, t, r.code);
            zassert_equal(r.h, h);
            zassert_equal(r.t, t);
            frames++;
        }
    }
    TC_PRINT("decoded %u frames (H 0..100 %%, T 0..60 C), all exact\n", frames);
}

// === Stuck-line faults at every microsecond ===

static void stuck_sweep(enum dht11_sim_fault fault, const char *label)
{
    struct dht11_sim_cfg c = base();
    uint64_t end = dht11_sim_t_end(&c) + US_TO_NS(100);
    unsigned counts[6] = {0};
    unsigned positions = 0;
    uint64_t worst_ns = 0;
    uint32_t worst_reads = 0;

    for (uint64_t at = 0; at <= end; at += US_TO_NS(1)) {
        struct dht11_sim_cfg f = c;
        f.fault = fault;
        f.fault_at_ns = at;
        struct result r = run(&f);

        zassert_not_equal(r.code, HUNG, "hang, fault at %u us", (unsigned)(at / 1000));
        zassert_true(r.code <= 0 && r.code >= -5, "bad code %d", r.code);
        zassert_not_equal(r.code, DHT11_ERR_NOT_READY);
        if (r.code == DHT11_OK) {
            zassert_true(r.t == 24 && r.h == 55,
                         "silent wrong data, fault at %u us", (unsigned)(at / 1000));
        }
        zassert_true(r.elapsed_ns <= US_TO_NS(WCET_BOUND_US),
                     "read too long: %u us", (unsigned)(r.elapsed_ns / 1000));
        zassert_true(r.reads <= MAX_LINE_READS, "too many reads: %u", r.reads);

        counts[-r.code]++;
        positions++;
        worst_ns = MAX(worst_ns, r.elapsed_ns);
        worst_reads = MAX(worst_reads, r.reads);
    }

    TC_PRINT("%s: %u fault positions, 1 us apart, 0..%u us after the start edge\n",
             label, positions, (unsigned)(end / 1000));
    TC_PRINT("  0 (fault after the last sample, data correct): %u\n", counts[0]);
    for (int k = 2; k <= 5; k++) {
        if (counts[k]) {
            TC_PRINT("  -%d: %u\n", k, counts[k]);
        }
    }
    TC_PRINT("  hangs: 0, silent wrong data: 0\n");
    TC_PRINT("  longest read %u us (bound %u us), most line reads %u (bound %u)\n",
             (unsigned)(worst_ns / 1000), WCET_BOUND_US, worst_reads, MAX_LINE_READS);
}

ZTEST(dht11, test_sweep_line_stuck_low)
{
    stuck_sweep(DHT11_SIM_FAULT_STUCK_LOW, "line stuck LOW from t");
}

ZTEST(dht11, test_sweep_line_stuck_high)
{
    stuck_sweep(DHT11_SIM_FAULT_STUCK_HIGH, "line stuck HIGH from t");
}

// === Response delay ===

// The host listens from DHT11_START_HIGH_US after the rising edge for
// DHT11_START_TIMEOUT_US. A response inside that window must decode, a
// later one must be reported as no response, never decoded.
ZTEST(dht11, test_sweep_response_delay)
{
    const uint32_t window_end = DHT11_START_HIGH_US + DHT11_START_TIMEOUT_US;
    unsigned ok = 0, no_resp = 0;

    rng = 12345;

    for (int f = 0; f < 16; f++) {
        uint8_t h = rand_u8(20, 90), t = rand_u8(0, 50);

        for (uint32_t d = 0; d <= 400; d++) {
            struct dht11_sim_cfg c;
            dht11_sim_default_cfg(&c, h, t);
            c.resp_delay_ns = US_TO_NS(d);
            struct result r = run(&c);

            if (d <= window_end) {
                zassert_equal(r.code, DHT11_OK, "delay %u us: got %d", d, r.code);
                zassert_true(r.h == h && r.t == t);
                ok++;
            } else {
                zassert_equal(r.code, DHT11_ERR_NO_RESPONSE, "delay %u us: got %d",
                              d, r.code);
                no_resp++;
            }
        }
    }
    TC_PRINT("response delay 0..400 us x 16 frames: %u decoded (delay <= %u us), "
             "%u reported as -2 (later), 0 misdecoded\n", ok, window_end, no_resp);
}

// === Bit timing ===

// Widest timing variation that still decodes every frame of a set.
// The datasheet gives '0' high 26-28 us, '1' high 70 us, bit low 50 us.
static bool decodes_all(void (*tweak)(struct dht11_sim_cfg *, uint32_t), uint32_t v)
{
    rng = 777;
    for (int f = 0; f < 16; f++) {
        uint8_t h = rand_u8(20, 90), t = rand_u8(0, 50);
        struct dht11_sim_cfg c;

        dht11_sim_default_cfg(&c, h, t);
        tweak(&c, v);
        struct result r = run(&c);
        if (r.code != DHT11_OK || r.h != h || r.t != t) {
            return false;
        }
    }
    return true;
}

static void set_zero_high(struct dht11_sim_cfg *c, uint32_t us) { c->zero_high_ns = US_TO_NS(us); }
static void set_one_high(struct dht11_sim_cfg *c, uint32_t us)  { c->one_high_ns = US_TO_NS(us); }
static void set_bit_low(struct dht11_sim_cfg *c, uint32_t us)   { c->bit_low_ns = US_TO_NS(us); }

ZTEST(dht11, test_sweep_bit_timing)
{
    uint32_t zero_max = 0, one_min = 0, one_max = 0, low_max = 0;

    for (uint32_t us = 1; us <= 120; us++) {
        if (decodes_all(set_zero_high, us)) {
            zero_max = us;
        }
    }
    for (uint32_t us = 300; us >= 1; us--) {
        if (decodes_all(set_one_high, us)) {
            one_min = us;
        } else if (one_min) {
            break;
        }
    }
    for (uint32_t us = 1; us <= 400; us++) {
        if (decodes_all(set_one_high, us)) {
            one_max = us;
        }
        if (decodes_all(set_bit_low, us)) {
            low_max = us;
        }
    }

    TC_PRINT("decodes with: '0' high up to %u us (datasheet 26-28), "
             "'1' high %u..%u us (datasheet 70), bit low up to %u us (datasheet 50)\n",
             zero_max, one_min, one_max, low_max);
    zassert_true(zero_max >= 28 + 10, "too little margin on '0'");
    zassert_true(one_min <= 70 - 10 && one_max >= 70 + 10, "too little margin on '1'");
    zassert_true(low_max >= 50 + 50, "too little margin on bit low");
}

// === Polling overhead ===

// On the MCU each polling iteration costs more than the 1 us busy wait
// (GPIO read and call overhead), which delays edge detection and the
// sample point. Find how much extra time per iteration the decoder
// tolerates. Not a measurement of the MCU, which was not available.
static void set_read_cost(struct dht11_sim_cfg *c, uint32_t ns) { c->gpio_read_cost_ns = ns; }

ZTEST(dht11, test_sweep_polling_overhead)
{
    uint32_t max_ok_ns = 0;

    for (uint32_t ns = 0; ns <= 40000; ns += 250) {
        if (!decodes_all(set_read_cost, ns)) {
            break;
        }
        max_ok_ns = ns;
    }
    TC_PRINT("decodes with up to %u.%02u us of extra time per polling iteration\n",
             max_ok_ns / 1000, (max_ok_ns % 1000) / 10);
    zassert_true(max_ok_ns >= 5000, "less than 5 us of margin");
}

ZTEST_SUITE(dht11, NULL, NULL, NULL, NULL, NULL);
