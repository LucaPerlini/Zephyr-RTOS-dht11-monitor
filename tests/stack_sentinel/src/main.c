// Checks on a Cortex-M0 (QEMU) what happens when a thread runs past the
// end of its stack with CONFIG_STACK_SENTINEL, and that the application's
// fatal error hook (src/fatal.c) reports it on the console.
// Same stack size and thread name as the LDR thread in src/main.c.
//
// Two variants (see testcase.yaml):
//  - default: the stack is exceeded in small steps with a context switch
//    after each one, so the sentinel check comes right after the edge is
//    crossed: reported as a stack overflow.
//  - OVERFLOW_INSIDE_PRINTK: the stack runs out in the middle of a long
//    call. The overflow writes over the memory below the stack before
//    the next check (on this layout, kernel data in .bss), and the crash
//    shows up as a CPU exception instead. Still caught by the hook.

#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>

#define STACK_SIZE 1024   // as in src/main.c
#define MAX_DEPTH  100    // far more than 1 KB can hold

K_THREAD_STACK_DEFINE(ldr_stack, STACK_SIZE);
static struct k_thread ldr_thread_data;

static int depth;

// Each level puts 64 bytes on the stack, then yields. The yield is a
// context switch, where the kernel checks the sentinel.
static void eat_stack(void)
{
    volatile uint8_t pad[64];
    uintptr_t top = ldr_thread_data.stack_info.start + ldr_thread_data.stack_info.size;

    uintptr_t used = top - (uintptr_t)&pad[0];

    pad[0] = (uint8_t)depth;
    depth++;
#ifdef OVERFLOW_INSIDE_PRINTK
    bool print = true;
#else
    // Stop printing near the end: from there each level only adds its
    // frame and yields
    bool print = used + 256 < ldr_thread_data.stack_info.size;
#endif
    if (print) {
        printk("depth %2d: %u of %u bytes used\n", depth, (unsigned)used,
               (unsigned)ldr_thread_data.stack_info.size);
    }
    k_yield();

    if (depth < MAX_DEPTH) {
        eat_stack();
    } else {
        printk("ERROR: no stack overflow detected\n");
    }
    pad[63] = pad[0];     // uses the frame after the call: no tail call
}

static void ldr_thread(void *a, void *b, void *c)
{
    ARG_UNUSED(a);
    ARG_UNUSED(b);
    ARG_UNUSED(c);
    eat_stack();
}

int main(void)
{
    printk("stack sentinel test: overflowing a %d-byte thread stack\n", STACK_SIZE);
    k_thread_create(&ldr_thread_data, ldr_stack, STACK_SIZE,
                    ldr_thread, NULL, NULL, NULL, 5, 0, K_NO_WAIT);
    k_thread_name_set(&ldr_thread_data, "ldr");
    return 0;
}
