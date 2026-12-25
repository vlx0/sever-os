#include "platform.h"

/* The timer lends the CPU to the clock worker when its displayed second
   changes. The worker yields back to the suspended foreground IRQ handler. */
extern void switch_stack(uintptr_t *save, uintptr_t restore);
extern void clock_entry(void);
static uintptr_t clock_stack[2048] __attribute__((aligned(16)));
static uintptr_t stacks[2];
static unsigned current;
static volatile unsigned enabled;
static volatile uint64_t switches, clock_passes;
static volatile uint64_t seconds;
uint64_t uptime_seconds(void) { return seconds; }

void start_tasks(void) {
    size_t end = sizeof(clock_stack)/sizeof(clock_stack[0]);
    clock_stack[end-1] = (uintptr_t)clock_entry;
    stacks[1] = (uintptr_t)&clock_stack[end-9];
    __asm__ volatile("" ::: "memory");
    enabled = 1;
}

static void switch_task(void) {
    unsigned previous = current;
    current ^= 1;
    ++switches;
    switch_stack(&stacks[previous], stacks[current]);
}

void schedule_tick(uint64_t tick) {
    if (enabled && current == 0 && (!clock_passes || tick / 100 != seconds))
        switch_task();
}

_Noreturn void clock_worker(void) {
    for (;;) {
        /* The worker is dispatched with interrupts masked and gives the CPU
           back as soon as its work is done. The foreground IRQ frame restores IF. */
        seconds = timer_ticks() / 100;
        ++clock_passes;
        switch_task();
    }
}

void list_tasks(void (*show)(const char *)) {
    show("TID  Kernel thread");
    show("  1  console");
    show("  2  clock");
    uint64_t flags;
    __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
    uint64_t visits = clock_passes, changes = switches;
    if (flags & (1u << 9)) __asm__ volatile("sti" ::: "memory");
    serial_text("SEVER NATIVE: TASKS switches="); serial_hex(changes);
    serial_text(" clock_runs="); serial_hex(visits); serial_text("\r\n");
}
