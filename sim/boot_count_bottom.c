// Host side of the simulated bench. Built into the native simulator
// runner with the host C library, not into the Zephyr image.
//
// native_sim implements a SoC reset by restarting the process (execv).
// The environment survives the restart, so a variable counts the boots
// and the bench plays the fault scenario only on the first one.

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "nsi_tasks.h"
#include "nsi_hws_models_if.h"

#define BOOT_VAR "ENV_MONITOR_SIM_BOOT"

static int boot;
static bool finished;

int sim_boot_count(void)
{
    if (boot == 0) {
        const char *s = getenv(BOOT_VAR);
        char buf[12];

        boot = s ? atoi(s) + 1 : 1;
        snprintf(buf, sizeof(buf), "%d", boot);
        setenv(BOOT_VAR, buf, 1);
    }
    return boot;
}

void sim_bench_finished(void)
{
    finished = true;
}

// On process exit: if the bench did not end the run itself, the exit is
// a reset (only the watchdog resets in this application). Log it, and
// flush before the restart replaces the process.
static void report_exit(void)
{
    if (!finished) {
        uint64_t us = nsi_hws_get_time();
        printf("[%4u.%03u] [bench] SoC reset\n",
               (unsigned)(us / 1000000U), (unsigned)((us / 1000U) % 1000U));
    }
    fflush(NULL);
}
NSI_TASK(report_exit, ON_EXIT_PRE, 100);
