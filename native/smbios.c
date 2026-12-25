#include "platform.h"

/* SMBIOS/DMI: BIOS, system, baseboard, processor and memory information. */

struct smbios_entry {
    char anchor[4];
    uint8_t checksum, length, major, minor;
    uint16_t max_size;
    uint8_t entry_revision;
    uint8_t formatted[5];
    char intermediate[5];
    uint8_t intermediate_checksum;
    uint16_t table_length;
    uint32_t table_address;
    uint16_t structure_count;
    uint8_t bcd_revision;
} __attribute__((packed));

struct smbios3_entry {
    char anchor[5];
    uint8_t checksum, length, major, minor, docrev, revision, reserved;
    uint32_t table_max_size;
    uint64_t table_address;
} __attribute__((packed));

static int smbios_ready;
static char bios_vendor[64], bios_version[64], bios_date[32];
static char system_vendor[64], system_product[64];
static char board_vendor[64], board_product[64];
static char cpu_socket[64], cpu_version[64];
static uint64_t memory_bytes;

static int same(const char *a, const char *b, unsigned n) {
    for (unsigned i = 0; i < n; ++i)
        if (a[i] != b[i]) return 0;
    return 1;
}

static void copy_string(const uint8_t *table, unsigned table_length, const uint8_t *s,
                        unsigned length, unsigned index, char *out, unsigned cap) {
    out[0] = 0;
    if (!index) return;
    const uint8_t *p = s + length, *end = table + table_length;
    while (index > 1) {
        while (p < end && *p) ++p;
        if (p >= end) return;
        ++p;
        --index;
    }
    unsigned n = 0;
    while (p < end && *p && n + 1 < cap) out[n++] = (char)*p++;
    out[n] = 0;
}

static const uint8_t *next_structure(const uint8_t *s, const uint8_t *end) {
    const uint8_t *p = s + s[1];
    while (p + 1 < end && !(p[0] == 0 && p[1] == 0)) ++p;
    p += 2;
    return p <= end ? p : end;
}

void smbios_init(uint64_t hint) {
    if (!hint) {
        serial_text("SEVER NATIVE: SMBIOS none\r\n");
        return;
    }
    const uint8_t *entry = (const uint8_t *)(uintptr_t)hint;
    const uint8_t *table = NULL;
    unsigned table_length = 0;
    if (same((const char *)entry, "_SM3_", 5)) {
        const struct smbios3_entry *e = (const struct smbios3_entry *)entry;
        table = (const uint8_t *)(uintptr_t)e->table_address;
        table_length = e->table_max_size;
    } else if (same((const char *)entry, "_SM_", 4)) {
        const struct smbios_entry *e = (const struct smbios_entry *)entry;
        table = (const uint8_t *)(uintptr_t)e->table_address;
        table_length = e->table_length;
    }
    if (!table || table_length < 4) {
        serial_text("SEVER NATIVE: SMBIOS none\r\n");
        return;
    }
    const uint8_t *end = table + table_length;
    for (const uint8_t *s = table; s + 4 <= end && s[1] >= 4;) {
        unsigned type = s[0], length = s[1];
        if (type == 0 && length >= 0x12) {
            copy_string(table, table_length, s, length, s[4], bios_vendor, sizeof(bios_vendor));
            copy_string(table, table_length, s, length, s[5], bios_version, sizeof(bios_version));
            copy_string(table, table_length, s, length, s[8], bios_date, sizeof(bios_date));
        } else if (type == 1 && length >= 0x1b) {
            copy_string(table, table_length, s, length, s[4], system_vendor, sizeof(system_vendor));
            copy_string(table, table_length, s, length, s[5], system_product, sizeof(system_product));
        } else if (type == 2 && length >= 0x0f) {
            copy_string(table, table_length, s, length, s[4], board_vendor, sizeof(board_vendor));
            copy_string(table, table_length, s, length, s[5], board_product, sizeof(board_product));
        } else if (type == 4 && length >= 0x1a) {
            copy_string(table, table_length, s, length, s[4], cpu_socket, sizeof(cpu_socket));
            copy_string(table, table_length, s, length, s[16], cpu_version, sizeof(cpu_version));
        } else if (type == 17 && length >= 0x15) {
            uint16_t size = (uint16_t)(s[12] | (s[13] << 8));
            if (size == 0x7fff && length >= 0x20) {
                uint32_t extended = *(const uint32_t *)(s + 28);
                memory_bytes += (uint64_t)(extended & 0x7fffffff) * 1024 * 1024;
            } else if (size != 0 && size != 0xffff) {
                memory_bytes += (uint64_t)size * 1024 * 1024;
            }
        }
        const uint8_t *next = next_structure(s, end);
        if (next <= s) break;
        s = next;
    }
    smbios_ready = 1;
    serial_text("SEVER NATIVE: SMBIOS ");
    serial_text(bios_vendor[0] ? bios_vendor : "unknown");
    serial_text(" ");
    serial_text(bios_version);
    serial_text("\r\n");
}

static char *put_text(char *out, const char *text) {
    while (*text) *out++ = *text++;
    return out;
}

static char *put_dec(char *out, uint64_t value) {
    char digits[20];
    unsigned count = 0;
    do { digits[count++] = (char)('0' + value % 10); value /= 10; } while (value);
    while (count) *out++ = digits[--count];
    return out;
}

static void show_pair(void (*show)(const char *), const char *label, const char *a, const char *b) {
    char line[128], *p = line;
    p = put_text(p, label);
    if (a[0]) { p = put_text(p, a); if (b[0]) *p++ = ' '; }
    if (b[0]) p = put_text(p, b);
    *p = 0;
    show(line);
}

void smbios_report(void (*show)(const char *)) {
    if (!smbios_ready) {
        show("No SMBIOS tables.");
        return;
    }
    show_pair(show, "BIOS: ", bios_vendor, bios_version);
    if (bios_date[0]) show_pair(show, "BIOS date: ", bios_date, "");
    show_pair(show, "System: ", system_vendor, system_product);
    show_pair(show, "Board: ", board_vendor, board_product);
    show_pair(show, "CPU: ", cpu_socket, cpu_version);
    char line[48], *p = line;
    p = put_text(p, "Memory: ");
    p = put_dec(p, memory_bytes / (1024 * 1024));
    p = put_text(p, " MB");
    *p = 0;
    show(line);
}
