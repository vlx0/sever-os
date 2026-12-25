#include "platform.h"
#include "process.h"

struct gate {
    uint16_t low, selector;
    uint8_t ist, flags;
    uint16_t middle;
    uint32_t high, reserved;
} __attribute__((packed));
struct table_pointer { uint16_t limit; uint64_t base; } __attribute__((packed));
_Static_assert(sizeof(struct gate) == 16 && sizeof(struct table_pointer) == 10, "x64 IDT");
extern const uintptr_t interrupt_vectors[50];
extern void user_call_gate(void);
static struct gate idt[256] __attribute__((aligned(4096)));
static volatile unsigned breakpoints;
static volatile uint64_t ticks;

uint64_t timer_ticks(void) { return ticks; }

static uint64_t read_msr(uint32_t reg) {
    uint32_t lo, hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(reg));
    return ((uint64_t)hi << 32) | lo;
}

static void apic_write(uint64_t base, unsigned offset, uint32_t value) {
    if (base & (1u << 10)) {
        __asm__ volatile("wrmsr" : : "c"(0x800 + offset / 16), "a"(value), "d"(0u) : "memory");
    } else {
        volatile uint32_t *reg = (void *)(uintptr_t)((base & UINT64_C(0x000ffffffffff000)) + offset);
        *reg = value;
        (void)*reg;
    }
}

void start_timer(void) {
    /* Route the legacy PIC through LINT0 on the single virtual processor. */
    uint64_t apic = read_msr(0x1b);
    if (apic & (1u << 11)) {
        apic_write(apic, 0x80, 0);         /* Task priority */
        apic_write(apic, 0x320, 1u << 16); /* Mask the firmware local timer */
        apic_write(apic, 0x350, 7u << 8);  /* LINT0, ExtINT */
        apic_write(apic, 0xf0, 0x1ff);     /* Enable local APIC, spurious vector 255 */
    }
    out8(0x20, 0x11); out8(0xa0, 0x11);
    out8(0x21, 0x20); out8(0xa1, 0x28);  /* Interrupt bases */
    out8(0x21, 4);    out8(0xa1, 2);     /* Cascade wiring */
    out8(0x21, 1);    out8(0xa1, 1);     /* 8086 mode */
    out8(0x21, 0xfe); out8(0xa1, 0xff);  /* Only IRQ0 */
    const uint16_t divisor = 11932;      /* 1193182 Hz / 11932 ~= 100 Hz */
    out8(0x43, 0x34);
    out8(0x40, (uint8_t)divisor);
    out8(0x40, divisor >> 8);
    __asm__ volatile("sti" ::: "memory");
}

void install_interrupts(void) {
    for (unsigned i = 0; i < 256; ++i) {
        uintptr_t target = interrupt_vectors[i < 48 ? i : (i == 255 ? 48 : 49)];
        if (i == 128) target = (uintptr_t)user_call_gate;
        idt[i] = (struct gate){target, 8, 0, i == 128 ? 0xee : 0x8e, target >> 16, target >> 32, 0};
    }
    init_process_entry();
    struct table_pointer pointer = {sizeof(idt) - 1, (uintptr_t)idt};
    __asm__ volatile("lidt %0; int3" : : "m"(pointer) : "memory");
    serial_text(breakpoints == 1 ? "SEVER NATIVE: IDT OK\r\n" : "SEVER NATIVE: IDT FAIL\r\n");
}

void interrupts_lock(void) {
    security_make_readonly(idt, sizeof(idt));
}

int interrupts_readonly(void) {
    return security_page_readonly(idt);
}

uintptr_t interrupts_idt(void) { return (uintptr_t)idt; }

void interrupt_dispatch(struct interrupt_frame *trap) {
    int from_user = (trap->cs & 3) == 3;
    if (from_user && trap->vector < 32 && trap->vector != 2 && trap->vector != 8 && trap->vector != 18)
        user_fault((unsigned)trap->vector);
    if (from_user && trap->vector == 128) {
        user_call(trap);
        return;
    }
    if (trap->vector == 3) {
        ++breakpoints;
        return;
    }
    if (trap->vector == 32) {
        ++ticks;
        out8(0x20, 0x20);
        usb_poll();
        if (from_user && process_cancelled()) user_fault(256);
        schedule_tick(ticks);
        if (from_user) process_tick();
        return;
    }
    if (trap->vector == 33 || trap->vector == 44) {
        keyboard_irq();
        if (trap->vector == 44) out8(0xa0, 0x20);
        out8(0x20, 0x20);
        return;
    }
    if (trap->vector == 39) /* Spurious IRQ7, masked in this profile */
        return;
    if (trap->vector == 255)
        return;
    serial_text("SEVER NATIVE: EXCEPTION vector=");
    serial_hex(trap->vector);
    serial_text(" error=");
    serial_hex(trap->error);
    serial_text(" rip=");
    serial_hex(trap->rip);
    serial_text("\r\n");
    for (;;) __asm__ volatile("cli; hlt");
}
