#include "platform.h"

/* ACPI Embedded Controller battery (Smart Battery layout at EC 0xB0-0xB6). */

static int ec_wait(int write) {
    for (unsigned i = 0; i < 100000; ++i) {
        uint8_t status = in8(0x66);
        if (write ? !(status & 2) : (status & 1)) return 1;
        __asm__ volatile("pause");
    }
    return 0;
}

static int ec_read(uint8_t reg, uint8_t *value) {
    if (!ec_wait(1)) return 0;
    out8(0x62, reg);
    if (!ec_wait(0)) return 0;
    *value = in8(0x62);
    return 1;
}

static char *put_text(char *out, const char *text) {
    while (*text) *out++ = *text++;
    return out;
}

static char *put_dec(char *out, unsigned value) {
    char digits[10];
    unsigned count = 0;
    do { digits[count++] = (char)('0' + value % 10); value /= 10; } while (value);
    while (count) *out++ = digits[--count];
    return out;
}

void battery_report(void (*show)(const char *)) {
    uint8_t state, rate_lo, rate_hi, cap_lo, cap_hi, volt_lo, volt_hi;
    if (!ec_read(0xb0, &state) || !ec_read(0xb1, &rate_lo) || !ec_read(0xb2, &rate_hi) ||
        !ec_read(0xb3, &cap_lo) || !ec_read(0xb4, &cap_hi) ||
        !ec_read(0xb5, &volt_lo) || !ec_read(0xb6, &volt_hi)) {
        show("No battery (EC not found).");
        return;
    }
    unsigned rate = rate_lo | (rate_hi << 8);
    unsigned capacity = cap_lo | (cap_hi << 8);
    unsigned voltage = volt_lo | (volt_hi << 8);
    if (capacity == 0xffff || voltage == 0xffff || capacity == 0) {
        show("No battery.");
        return;
    }
    char line[64], *p = line;
    p = put_text(p, "Battery: ");
    if (state & 1) p = put_text(p, "discharging");
    else if (state & 2) p = put_text(p, "charging");
    else p = put_text(p, "idle");
    p = put_text(p, " "); p = put_dec(p, capacity); p = put_text(p, " mAh ");
    p = put_dec(p, rate); p = put_text(p, " mW ");
    p = put_dec(p, voltage); p = put_text(p, " mV");
    *p = 0;
    show(line);
}
