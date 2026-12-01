// Fatal error hook. Zephyr's default handler reports through the logging
// subsystem, which this build does not enable, so a fault (for example a
// stack overflow caught by CONFIG_STACK_SENTINEL) would halt silently.
// This prints the reason and the thread on the console, then halts.
// Nothing feeds the watchdog after that, so it resets the board.

#include <zephyr/kernel.h>
#include <zephyr/fatal.h>
#include <zephyr/sys/printk.h>

static const char *reason_str(unsigned int reason)
{
    switch (reason) {
    case K_ERR_CPU_EXCEPTION:  return "CPU exception";
    case K_ERR_SPURIOUS_IRQ:   return "spurious interrupt";
    case K_ERR_STACK_CHK_FAIL: return "stack overflow";
    case K_ERR_KERNEL_OOPS:    return "kernel oops";
    case K_ERR_KERNEL_PANIC:   return "kernel panic";
    default:                   return "unknown";
    }
}

void k_sys_fatal_error_handler(unsigned int reason, const struct arch_esf *esf)
{
    ARG_UNUSED(esf);

    const char *name = k_thread_name_get(k_current_get());

    printk("FATAL: %s (reason %u) in thread %s\n",
           reason_str(reason), reason, (name && name[0]) ? name : "?");
    k_fatal_halt(reason);
}
