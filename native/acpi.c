#include "platform.h"

/* ACPI tables, RTC clock, power off and reboot. */

struct acpi_rsdp {
    char signature[8];
    uint8_t checksum, oem_id[6], revision;
    uint32_t rsdt_address;
    uint32_t length;
    uint64_t xsdt_address;
    uint8_t extended_checksum;
    uint8_t reserved[3];
} __attribute__((packed));

struct acpi_header {
    char signature[4];
    uint32_t length;
    uint8_t revision, checksum;
    char oem_id[6], oem_table_id[8];
    uint32_t oem_revision, creator_id, creator_revision;
} __attribute__((packed));

struct acpi_gas {
    uint8_t space, bit_width, bit_offset, access;
    uint64_t address;
} __attribute__((packed));

struct acpi_fadt {
    struct acpi_header header;
    uint32_t firmware_ctrl, dsdt;
    uint8_t reserved0, preferred_profile;
    uint16_t sci_int;
    uint32_t smi_cmd;
    uint8_t acpi_enable, acpi_disable, s4bios_req, pstate_cnt;
    uint32_t pm1a_evt_blk, pm1b_evt_blk, pm1a_cnt_blk, pm1b_cnt_blk;
    uint32_t pm2_cnt_blk, pm_tmr_blk, gpe0_blk, gpe1_blk;
    uint8_t pm1_evt_len, pm1_cnt_len, pm2_cnt_len, pm_tmr_len;
    uint8_t gpe0_blk_len, gpe1_blk_len, gpe1_base, cst_cnt;
    uint16_t p_lvl2_lat, p_lvl3_lat, flush_size, flush_stride;
    uint8_t duty_offset, duty_width, day_alrm, mon_alrm, century;
    uint16_t iapc_boot_arch;
    uint8_t reserved1;
    uint32_t flags;
    struct acpi_gas reset_reg;
    uint8_t reset_value, arm_boot_arch, minor_version;
    uint64_t x_firmware_ctrl, x_dsdt;
    struct acpi_gas x_pm1a_evt_blk, x_pm1b_evt_blk, x_pm1a_cnt_blk, x_pm1b_cnt_blk;
    struct acpi_gas x_pm2_cnt_blk, x_pm_tmr_blk, x_gpe0_blk, x_gpe1_blk;
} __attribute__((packed));

struct acpi_madt {
    struct acpi_header header;
    uint32_t lapic_address, flags;
} __attribute__((packed));

struct acpi_hpet {
    struct acpi_header header;
    uint32_t event_timer_block_id;
    struct acpi_gas base_address;
    uint8_t hpet_number;
    uint16_t minimum_tick;
    uint8_t page_protection;
} __attribute__((packed));

struct acpi_mcfg {
    struct acpi_header header;
    uint64_t reserved;
} __attribute__((packed));

_Static_assert(offsetof(struct acpi_fadt, pm1a_cnt_blk) == 64, "FADT PM1a_CNT_BLK");
_Static_assert(offsetof(struct acpi_fadt, flags) == 112, "FADT flags");
_Static_assert(offsetof(struct acpi_fadt, reset_reg) == 116, "FADT reset register");
_Static_assert(offsetof(struct acpi_fadt, x_dsdt) == 139, "FADT X_DSDT");
_Static_assert(offsetof(struct acpi_fadt, x_pm1a_cnt_blk) == 171, "FADT X_PM1A_CNT_BLK");

static int acpi_ready;
static const struct acpi_fadt *fadt;
static uint64_t dsdt_address;
static uint16_t pm1a_cnt, pm1b_cnt;
static uint8_t s5_type_a = 5, s5_type_b = 5;
static uint8_t reset_value;
static struct acpi_gas reset_reg;
static int has_reset_reg;
static unsigned cpu_count;
static uint32_t lapic_address, ioapic_address;
static uint64_t hpet_address, mcfg_base;
static uint8_t mcfg_start_bus, mcfg_end_bus;
static uint8_t acpi_revision;
static unsigned table_count;
static int iommu_kind;
static char oem_id[7], oem_table_id[9];

static int same(const char *a, const char *b, unsigned n) {
    for (unsigned i = 0; i < n; ++i)
        if (a[i] != b[i]) return 0;
    return 1;
}

static int checksum(const void *data, unsigned length) {
    const uint8_t *p = data;
    uint8_t sum = 0;
    for (unsigned i = 0; i < length; ++i) sum = (uint8_t)(sum + p[i]);
    return sum == 0;
}

static const void *physical(uint64_t address) {
    return (const void *)(uintptr_t)address;
}

static const struct acpi_rsdp *find_rsdp(uint64_t hint) {
    if (hint) {
        const struct acpi_rsdp *r = physical(hint);
        if (same(r->signature, "RSD PTR ", 8) && checksum(r, 20)) return r;
    }
    uint16_t ebda = *(const volatile uint16_t *)(uintptr_t)0x40e;
    uint64_t start = (uint64_t)ebda << 4;
    if (start >= 0x80000 && start < 0xa0000) {
        for (uint64_t p = start; p < start + 1024; p += 16) {
            const struct acpi_rsdp *r = physical(p);
            if (same(r->signature, "RSD PTR ", 8) && checksum(r, 20)) return r;
        }
    }
    for (uint64_t p = 0xe0000; p < 0x100000; p += 16) {
        const struct acpi_rsdp *r = physical(p);
        if (same(r->signature, "RSD PTR ", 8) && checksum(r, 20)) return r;
    }
    return NULL;
}

static unsigned aml_length(const uint8_t *p, unsigned *size) {
    uint8_t lead = p[0];
    unsigned extra = lead >> 6;
    if (!extra) { *size = 1; return lead & 0x3f; }
    unsigned length = lead & 0x0f;
    for (unsigned i = 0; i < extra; ++i) length |= (unsigned)p[1 + i] << (4 + 8 * i);
    *size = 1 + extra;
    return length;
}

static int aml_value(const uint8_t *p, unsigned *size) {
    switch (p[0]) {
    case 0x00: *size = 1; return 0;
    case 0x01: *size = 1; return 1;
    case 0x0a: *size = 2; return p[1];
    case 0x0b: *size = 3; return p[1] | (p[2] << 8);
    case 0x0c: *size = 5; return p[1] | (p[2] << 8) | (p[3] << 16) | (p[4] << 24);
    default: *size = 1; return -1;
    }
}

static int parse_s5(uint64_t address) {
    const uint8_t *p = physical(address);
    if (!p || (!same((const char *)p, "DSDT", 4) && !same((const char *)p, "SSDT", 4))) return 0;
    unsigned length = *(const uint32_t *)(p + 4);
    for (unsigned i = 36; i + 8 <= length; ++i) {
        if (p[i] != '_' || p[i + 1] != 'S' || p[i + 2] != '5' || p[i + 3] != '_') continue;
        unsigned j = i + 4;
        while (j < length && j < i + 16 && p[j] != 0x12) ++j;
        if (j >= length || p[j] != 0x12) continue;
        unsigned size;
        unsigned pkg = aml_length(p + j + 1, &size);
        unsigned pos = j + 1 + size;
        if (pos + 1 >= length || pos + pkg > length) continue;
        ++pos;
        unsigned step;
        int a = aml_value(p + pos, &step);
        if (a < 0) continue;
        pos += step;
        int b = aml_value(p + pos, &step);
        if (b < 0) continue;
        s5_type_a = (uint8_t)a;
        s5_type_b = (uint8_t)b;
        return 1;
    }
    return 0;
}

static void parse_madt(const struct acpi_madt *madt) {
    lapic_address = madt->lapic_address;
    const uint8_t *p = (const uint8_t *)madt;
    unsigned length = madt->header.length, pos = sizeof(struct acpi_madt);
    while (pos + 2 <= length) {
        uint8_t type = p[pos], len = p[pos + 1];
        if (len < 2 || pos + len > length) break;
        if (type == 0 && len >= 8) {
            if (p[pos + 4] & 1) ++cpu_count;
        } else if (type == 1 && len >= 12) {
            ioapic_address = *(const uint32_t *)(p + pos + 4);
        } else if (type == 5 && len >= 12) {
            lapic_address = *(const uint64_t *)(p + pos + 4);
        }
        pos += len;
    }
}

void acpi_init(uint64_t rsdp_hint) {
    const struct acpi_rsdp *rsdp = find_rsdp(rsdp_hint);
    if (!rsdp) {
        serial_text("SEVER NATIVE: ACPI none\r\n");
        return;
    }
    acpi_revision = rsdp->revision;
    for (unsigned i = 0; i < 6; ++i) oem_id[i] = rsdp->oem_id[i];
    oem_id[6] = 0;
    uint64_t xsdt = 0;
    if (rsdp->revision >= 2 && rsdp->xsdt_address && rsdp->length >= 36 && checksum(rsdp, rsdp->length))
        xsdt = rsdp->xsdt_address;
    uint64_t root_address = xsdt ? xsdt : rsdp->rsdt_address;
    const struct acpi_header *root = physical(root_address);
    if (!root || !same(root->signature, xsdt ? "XSDT" : "RSDT", 4) || root->length < sizeof(*root)) {
        serial_text("SEVER NATIVE: ACPI BAD ROOT\r\n");
        return;
    }
    unsigned entry_size = xsdt ? 8 : 4;
    unsigned entries = (root->length - sizeof(*root)) / entry_size;
    const uint8_t *list = (const uint8_t *)(root + 1);
    for (unsigned i = 0; i < entries; ++i) {
        uint64_t address = xsdt ? ((const uint64_t *)list)[i] : ((const uint32_t *)list)[i];
        if (!address) continue;
        const struct acpi_header *h = physical(address);
        if (!same(h->signature, "FACP", 4) && !same(h->signature, "APIC", 4) &&
            !same(h->signature, "HPET", 4) && !same(h->signature, "MCFG", 4) &&
            !same(h->signature, "DSDT", 4) && !same(h->signature, "SSDT", 4) &&
            !same(h->signature, "DMAR", 4) && !same(h->signature, "IVRS", 4)) continue;
        ++table_count;
        if (same(h->signature, "DMAR", 4)) iommu_kind = 1;
        else if (same(h->signature, "IVRS", 4)) iommu_kind = 2;
        if (same(h->signature, "FACP", 4) && h->length >= 116) {
            fadt = (const struct acpi_fadt *)h;
            for (unsigned k = 0; k < 8; ++k) oem_table_id[k] = h->oem_table_id[k];
            oem_table_id[8] = 0;
            pm1a_cnt = (uint16_t)fadt->pm1a_cnt_blk;
            pm1b_cnt = (uint16_t)fadt->pm1b_cnt_blk;
            if (h->length >= offsetof(struct acpi_fadt, x_pm1a_cnt_blk) + sizeof(struct acpi_gas) &&
                fadt->x_pm1a_cnt_blk.address && fadt->x_pm1a_cnt_blk.space == 1)
                pm1a_cnt = (uint16_t)fadt->x_pm1a_cnt_blk.address;
            if (h->length >= offsetof(struct acpi_fadt, x_pm1b_cnt_blk) + sizeof(struct acpi_gas) &&
                fadt->x_pm1b_cnt_blk.address && fadt->x_pm1b_cnt_blk.space == 1)
                pm1b_cnt = (uint16_t)fadt->x_pm1b_cnt_blk.address;
            if (h->length >= offsetof(struct acpi_fadt, reset_value) + 1) {
                reset_reg = fadt->reset_reg;
                reset_value = fadt->reset_value;
                has_reset_reg = (fadt->flags & (1u << 10)) && reset_reg.address;
            }
            dsdt_address = (h->length >= offsetof(struct acpi_fadt, x_dsdt) + 8 && fadt->x_dsdt)
                           ? fadt->x_dsdt : fadt->dsdt;
        } else if (same(h->signature, "APIC", 4)) {
            parse_madt((const struct acpi_madt *)h);
        } else if (same(h->signature, "HPET", 4) && h->length >= sizeof(struct acpi_hpet)) {
            hpet_address = ((const struct acpi_hpet *)h)->base_address.address;
        } else if (same(h->signature, "MCFG", 4) && h->length >= sizeof(struct acpi_mcfg) + 16) {
            const uint8_t *e = (const uint8_t *)h + sizeof(struct acpi_mcfg);
            mcfg_base = *(const uint64_t *)e;
            mcfg_start_bus = e[10];
            mcfg_end_bus = e[11];
        } else if (same(h->signature, "DSDT", 4) || same(h->signature, "SSDT", 4)) {
            parse_s5(address);
        }
    }
    if (dsdt_address) parse_s5(dsdt_address);
    acpi_ready = 1;
    serial_text("SEVER NATIVE: ACPI rsdp="); serial_hex((uint64_t)(uintptr_t)rsdp);
    serial_text(" rev="); serial_hex(acpi_revision);
    serial_text(" tables="); serial_hex(table_count);
    serial_text(" pm1a="); serial_hex(pm1a_cnt);
    serial_text(" s5="); serial_hex(s5_type_a);
    serial_text(" cpus="); serial_hex(cpu_count);
    serial_text("\r\n");
}

int acpi_iommu_kind(void) { return iommu_kind; }

static char *put_text(char *out, const char *text) {
    while (*text) *out++ = *text++;
    return out;
}

static char *put_hex(char *out, uint64_t value) {
    static const char digits[] = "0123456789abcdef";
    int started = 0;
    for (int shift = 60; shift >= 0; shift -= 4) {
        unsigned digit = (unsigned)((value >> shift) & 15);
        if (digit || started || !shift) { *out++ = digits[digit]; started = 1; }
    }
    return out;
}

static char *put_dec(char *out, unsigned value) {
    char digits[10];
    unsigned count = 0;
    do { digits[count++] = (char)('0' + value % 10); value /= 10; } while (value);
    while (count) *out++ = digits[--count];
    return out;
}

static char *put_two(char *out, unsigned value) {
    if (value < 10) *out++ = '0';
    return put_dec(out, value);
}

void acpi_report(void (*show)(const char *)) {
    if (!acpi_ready) {
        show("No ACPI tables.");
        return;
    }
    char line[96], *p = line;
    p = put_text(p, "ACPI "); p = put_text(p, oem_id);
    p = put_text(p, " rev "); p = put_hex(p, acpi_revision);
    p = put_text(p, " tables "); p = put_hex(p, table_count);
    *p = 0;
    show(line);
    p = line;
    p = put_text(p, "PM1a_CNT "); p = put_hex(p, pm1a_cnt);
    p = put_text(p, " S5 "); p = put_hex(p, s5_type_a);
    p = put_text(p, " reset "); p = put_hex(p, has_reset_reg ? reset_reg.address : 0);
    *p = 0;
    show(line);
    p = line;
    p = put_text(p, "CPUs "); p = put_hex(p, cpu_count);
    p = put_text(p, " LAPIC "); p = put_hex(p, lapic_address);
    p = put_text(p, " IOAPIC "); p = put_hex(p, ioapic_address);
    *p = 0;
    show(line);
    p = line;
    p = put_text(p, "HPET "); p = put_hex(p, hpet_address);
    p = put_text(p, " MCFG "); p = put_hex(p, mcfg_base);
    if (mcfg_base) {
        p = put_text(p, " bus "); p = put_hex(p, mcfg_start_bus);
        p = put_text(p, "-"); p = put_hex(p, mcfg_end_bus);
    }
    *p = 0;
    show(line);
}

void acpi_poweroff(void) {
    if (pm1a_cnt) {
        out16(pm1a_cnt, (uint16_t)(((uint16_t)s5_type_a << 10) | (1u << 13)));
        if (pm1b_cnt)
            out16(pm1b_cnt, (uint16_t)(((uint16_t)s5_type_b << 10) | (1u << 13)));
    } else {
        out16(0x4004, (uint16_t)((5u << 10) | (1u << 13)));
    }
    for (;;) __asm__ volatile("cli; hlt");
}

void acpi_reboot(void) {
    if (has_reset_reg) {
        if (reset_reg.space == 1) {
            if (reset_reg.bit_width <= 8) out8((uint16_t)reset_reg.address, reset_value);
            else out16((uint16_t)reset_reg.address, reset_value);
        } else if (reset_reg.space == 0) {
            volatile uint8_t *p = (volatile uint8_t *)(uintptr_t)reset_reg.address;
            *p = reset_value;
        }
    }
    out8(0xcf9, 0x06);
    out8(0x64, 0xfe);
    for (;;) __asm__ volatile("cli; hlt");
}

static uint8_t cmos_read(uint8_t reg) {
    out8(0x70, reg);
    return in8(0x71);
}

static uint8_t from_bcd(uint8_t value) {
    return (uint8_t)((value & 0x0f) + (value >> 4) * 10);
}

static int rtc_wait(void) {
    for (unsigned i = 0; i < 100000; ++i) {
        if (!(cmos_read(0x0a) & 0x80)) return 1;
        __asm__ volatile("pause");
    }
    return 0;
}

uint32_t rtc_seconds(void) {
    if (!rtc_wait()) return UINT32_MAX;
    uint8_t second = cmos_read(0x00), minute = cmos_read(0x02), hour = cmos_read(0x04);
    uint8_t regb = cmos_read(0x0b);
    if (!(regb & 0x04)) {
        second = from_bcd(second);
        minute = from_bcd(minute);
        hour = (uint8_t)(from_bcd(hour & 0x7f) | (hour & 0x80));
    }
    if (!(regb & 0x02) && (hour & 0x80)) hour = (uint8_t)(((hour & 0x7f) + 12) % 24);
    hour &= 0x7f;
    if (second > 59 || minute > 59 || hour > 23) return UINT32_MAX;
    return (uint32_t)(hour * 3600u + minute * 60u + second);
}

static uint32_t rtc_days(int year, unsigned month, unsigned day) {
    int y = year - (month <= 2);
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (uint32_t)(era * 146097 + (int)doe - 719468);
}

uint32_t rtc_epoch_seconds(void) {
    if (!rtc_wait()) return UINT32_MAX;
    uint8_t second = cmos_read(0x00), minute = cmos_read(0x02), hour = cmos_read(0x04);
    uint8_t day = cmos_read(0x07), month = cmos_read(0x08), year = cmos_read(0x09);
    uint8_t regb = cmos_read(0x0b);
    uint8_t century = fadt && fadt->century ? cmos_read(fadt->century) : cmos_read(0x32);
    if (!(regb & 0x04)) {
        second = from_bcd(second);
        minute = from_bcd(minute);
        hour = (uint8_t)(from_bcd(hour & 0x7f) | (hour & 0x80));
        day = from_bcd(day);
        month = from_bcd(month);
        year = from_bcd(year);
        century = from_bcd(century);
    }
    if (!(regb & 0x02) && (hour & 0x80)) hour = (uint8_t)(((hour & 0x7f) + 12) % 24);
    hour &= 0x7f;
    if (second > 59 || minute > 59 || hour > 23 || day < 1 || day > 31 || month < 1 || month > 12) return UINT32_MAX;
    int full_year = (century >= 19 && century <= 21 ? century * 100 : 2000) + year;
    return rtc_days(full_year, month, day) * 86400u + (uint32_t)hour * 3600u + (uint32_t)minute * 60u + second;
}

void rtc_report(void (*show)(const char *)) {
    if (!rtc_wait()) {
        show("RTC unavailable.");
        return;
    }
    uint8_t second = cmos_read(0x00), minute = cmos_read(0x02), hour = cmos_read(0x04);
    uint8_t day = cmos_read(0x07), month = cmos_read(0x08), year = cmos_read(0x09);
    uint8_t regb = cmos_read(0x0b);
    uint8_t century = fadt && fadt->century ? cmos_read(fadt->century) : cmos_read(0x32);
    if (!(regb & 0x04)) {
        second = from_bcd(second);
        minute = from_bcd(minute);
        hour = (uint8_t)(from_bcd(hour & 0x7f) | (hour & 0x80));
        day = from_bcd(day);
        month = from_bcd(month);
        year = from_bcd(year);
        century = from_bcd(century);
    }
    if (!(regb & 0x02) && (hour & 0x80)) hour = (uint8_t)(((hour & 0x7f) + 12) % 24);
    hour &= 0x7f;
    char line[48], *p = line;
    p = put_text(p, "RTC ");
    if (century >= 19 && century <= 21) p = put_dec(p, century);
    else p = put_text(p, "20");
    p = put_two(p, year);
    *p++ = '-';
    p = put_two(p, month);
    *p++ = '-';
    p = put_two(p, day);
    *p++ = ' ';
    p = put_two(p, hour);
    *p++ = ':';
    p = put_two(p, minute);
    *p++ = ':';
    p = put_two(p, second);
    *p = 0;
    show(line);
}
