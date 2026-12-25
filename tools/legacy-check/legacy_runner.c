// Runs the first version's dht_read_real() (extracted verbatim from its
// main.c) against the bus simulator and prints a report: one case per
// documented return code, out-of-spec cases, and fault sweeps.
// Exit code 0 means every documented code behaved as documented.

#include <setjmp.h>
#include <stdio.h>
#include "dht11_sim.h"

int dht_read_real(uint8_t *temperature, uint8_t *humidity);

#define HUNG 999
#define US(x) ((uint64_t)(x) * 1000ULL)

static jmp_buf hang_jmp;

void dht11_sim_on_hang(void)
{
    longjmp(hang_jmp, 1);
}

struct result {
    int code;
    uint8_t t, h;
    double elapsed_us;
};

static struct result res;   // static: survives the longjmp

static struct result run(const struct dht11_sim_cfg *cfg)
{
    res = (struct result){ .t = 0xEE, .h = 0xEE };
    dht11_sim_reset(cfg);
    if (setjmp(hang_jmp) == 0) {
        res.code = dht_read_real(&res.t, &res.h);
    } else {
        res.code = HUNG;
    }
    res.elapsed_us = dht11_sim_now_ns() / 1000.0;
    return res;
}

static int failures;

static void expect(const char *name, const struct dht11_sim_cfg *cfg, int expected,
                   uint8_t exp_t, uint8_t exp_h)
{
    struct result r = run(cfg);
    int ok = r.code == expected && (expected != 0 || (r.t == exp_t && r.h == exp_h));
    char got[32];

    if (r.code == HUNG) {
        snprintf(got, sizeof(got), "HANG");
    } else if (r.code == 0) {
        snprintf(got, sizeof(got), "0 (T=%u H=%u)", r.t, r.h);
    } else {
        snprintf(got, sizeof(got), "%d", r.code);
    }
    printf("  %-4s %-56s expected %3d  got %s\n", ok ? "ok" : "FAIL", name, expected, got);
    if (!ok) {
        failures++;
    }
}

static void stuck_sweep(const char *label, enum dht11_sim_fault fault)
{
    struct dht11_sim_cfg c;
    unsigned counts[8] = {0}, positions = 0;
    double worst = 0;

    dht11_sim_default_cfg(&c, 55, 24);
    for (uint64_t at = 0; at <= dht11_sim_t_end(&c) + US(100); at += US(1)) {
        struct dht11_sim_cfg f = c;
        f.fault = fault;
        f.fault_at_ns = at;
        struct result r = run(&f);
        positions++;
        if (r.code == HUNG) {
            counts[6]++;
        } else if (r.code == 0 && (r.t != 24 || r.h != 55)) {
            counts[7]++;
        } else if (r.code <= 0 && r.code >= -5) {
            counts[-r.code]++;
        }
        if (r.elapsed_us > worst) {
            worst = r.elapsed_us;
        }
    }
    printf("  %s: %u positions, 1 us apart\n", label, positions);
    printf("    0 (data correct): %u", counts[0]);
    for (int k = 1; k <= 5; k++) {
        if (counts[k]) {
            printf(", -%d: %u", k, counts[k]);
        }
    }
    printf("\n    hangs: %u, silent wrong data: %u, longest read %.1f us\n",
           counts[6], counts[7], worst);
}

int main(void)
{
    struct dht11_sim_cfg base, c;
    dht11_sim_default_cfg(&base, 55, 24);

    printf("DHT11 code of the first version, extracted verbatim from its src/main.c,\n"
           "run on the simulator the unit tests use (sim/dht11_sim.c).\n"
           "The FAIL lines are the bugs of that version (see CHANGELOG.md).\n\n");
    printf("One case per documented return code\n");
    expect("valid frame (55 %RH, 24 C)", &base, 0, 24, 55);
    c = base; c.device_ready = false;
    expect("GPIO device not ready", &c, -1, 0, 0);
    c = base; c.fault = DHT11_SIM_FAULT_NO_RESPONSE;
    expect("no response: sensor never pulls the line low", &c, -2, 0, 0);
    c = base; c.frame[4] ^= 1;
    expect("checksum byte corrupted", &c, -3, 0, 0);
    c = base; c.fault = DHT11_SIM_FAULT_STUCK_LOW;
    c.fault_at_ns = dht11_sim_t_response(&c) + US(10);
    expect("line stuck low during the response low", &c, -4, 0, 0);
    c = base; c.fault = DHT11_SIM_FAULT_STUCK_HIGH;
    c.fault_at_ns = dht11_sim_t_response(&c) + c.resp_low_ns + US(10);
    expect("line stuck high during the response high", &c, -4, 0, 0);
    c = base; c.fault = DHT11_SIM_FAULT_STUCK_LOW;
    c.fault_at_ns = dht11_sim_t_bit(&c, 17) + US(10);
    expect("line stuck low in the data bits (bit 17)", &c, -5, 0, 0);
    c = base; c.fault = DHT11_SIM_FAULT_STUCK_HIGH;
    c.fault_at_ns = dht11_sim_t_bit(&c, 3) + c.bit_low_ns + US(10);
    expect("line stuck high on a '1' bit (bit 3)", &c, -5, 0, 0);
    int code_failures = failures;

    printf("\nOut-of-spec and protocol-definition cases\n");
    c = base; c.resp_delay_ns = US(150);
    expect("late response, 150 us (spec 20-40 us)", &c, -2, 0, 0);
    c = base; c.frame[0] = 90; c.frame[2] = 200; c.frame[4] = (uint8_t)(90 + 200);
    expect("byte sum > 255, checksum = low 8 bits", &c, 0, 200, 90);

    printf("\nResponse delay 20..400 us, 64 random frames\n");
    unsigned correct = 0, codes[6] = {0}, silent = 0;
    uint32_t seed = 12345, first_bad = 0;
    for (int f = 0; f < 64; f++) {
        seed = seed * 1103515245u + 12345u;
        uint8_t h = 20 + (seed >> 16) % 71;
        seed = seed * 1103515245u + 12345u;
        uint8_t t = (seed >> 16) % 51;
        for (uint32_t d = 20; d <= 400; d++) {
            dht11_sim_default_cfg(&c, h, t);
            c.resp_delay_ns = US(d);
            struct result r = run(&c);
            if (r.code == 0) {
                (r.t == t && r.h == h) ? correct++ : silent++;
            } else if (r.code < 0 && r.code >= -5) {
                codes[-r.code]++;
                if (!first_bad) {
                    first_bad = d;
                }
            }
        }
    }
    printf("  correct: %u", correct);
    for (int k = 1; k <= 5; k++) {
        if (codes[k]) {
            printf(", -%d: %u", k, codes[k]);
        }
    }
    printf("\n  silent wrong data: %u, first delay giving an error: %u us\n", silent, first_bad);

    printf("\nLate response (150 us) for every H 0..99, T 0..50\n");
    unsigned caught = 0;
    silent = 0;
    for (int h = 0; h <= 99; h++) {
        for (int t = 0; t <= 50; t++) {
            dht11_sim_default_cfg(&c, h, t);
            c.resp_delay_ns = US(150);
            struct result r = run(&c);
            if (r.code == 0) {
                silent++;
            } else {
                caught++;
            }
        }
    }
    printf("  %u frames: %u returned an error, %u returned 0 (wrong data)\n",
           caught + silent, caught, silent);

    printf("\nStuck-line fault sweep\n");
    stuck_sweep("line stuck LOW from t", DHT11_SIM_FAULT_STUCK_LOW);
    stuck_sweep("line stuck HIGH from t", DHT11_SIM_FAULT_STUCK_HIGH);

    printf("\nRESULT: %d of 8 documented return-code cases behave as documented\n",
           8 - code_failures);
    return code_failures ? 1 : 0;
}
