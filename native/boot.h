#ifndef SEVER_BOOT_H
#define SEVER_BOOT_H

#include <stddef.h>
#include <stdint.h>

struct memory_range {
    uint32_t type, padding;
    uint64_t physical, virtual_address, pages, attributes;
};

struct screen {
    uint64_t address, bytes;
    uint32_t width, height, stride, format;
};

/* Dimensions required by the three boot status lines. */
#define BOOT_SCREEN_MIN_WIDTH 177
#define BOOT_SCREEN_MIN_HEIGHT 152

struct boot_info {
    const uint8_t *map;
    size_t map_bytes, descriptor_bytes;
    struct screen screen;
    uint32_t clock_seconds;
    uint64_t acpi_rsdp;
    uint64_t smbios;
};

_Noreturn void kernel_main(const struct boot_info *boot);
void report_boot_error(uint64_t status);
void report_signature_error(void);
int kernel_signature_valid(void);

#endif
