#include "platform.h"

enum { MAX_PCI_DEVICES = 32 };

static struct pci_device devices[MAX_PCI_DEVICES];
static int device_count;

static uint32_t address(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    return 0x80000000u | ((uint32_t)bus << 16) | ((uint32_t)slot << 11) |
           ((uint32_t)func << 8) | (offset & 0xfc);
}

uint32_t pci_read32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    out32(0xcf8, address(bus, slot, func, offset));
    return in32(0xcfc);
}

void pci_write32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint32_t value) {
    out32(0xcf8, address(bus, slot, func, offset));
    out32(0xcfc, value);
}

uint16_t pci_read16(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    return (uint16_t)(pci_read32(bus, slot, func, offset) >> ((offset & 2) * 8));
}

uint8_t pci_read8(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset) {
    return (uint8_t)(pci_read32(bus, slot, func, offset) >> ((offset & 3) * 8));
}

static void add_device(uint8_t bus, uint8_t slot, uint8_t func) {
    if (device_count == MAX_PCI_DEVICES) return;
    struct pci_device *d = &devices[device_count++];
    uint32_t id = pci_read32(bus, slot, func, 0);
    uint32_t class_reg = pci_read32(bus, slot, func, 8);
    uint32_t header = pci_read32(bus, slot, func, 0x0c);
    d->bus = bus; d->slot = slot; d->func = func;
    d->vendor = (uint16_t)id;
    d->device = (uint16_t)(id >> 16);
    d->progif = (uint8_t)(class_reg >> 8);
    d->subclass = (uint8_t)(class_reg >> 16);
    d->class_code = (uint8_t)(class_reg >> 24);
    d->header = (uint8_t)(header >> 16);
    d->irq = (uint8_t)pci_read32(bus, slot, func, 0x3c);
    for (int i = 0; i < 6; ++i) d->bar[i] = pci_read32(bus, slot, func, 0x10 + i * 4);
}

static void scan_bus(uint8_t bus, unsigned depth);

static void scan_function(uint8_t bus, uint8_t slot, uint8_t func, unsigned depth) {
    uint32_t id = pci_read32(bus, slot, func, 0);
    if ((id & 0xffff) == 0xffff) return;
    add_device(bus, slot, func);
    uint32_t header = pci_read32(bus, slot, func, 0x0c);
    if (((header >> 16) & 0x7f) == 1 && depth < 4) {
        uint8_t secondary = (uint8_t)(pci_read32(bus, slot, func, 0x18) >> 8);
        if (secondary && secondary != bus) scan_bus(secondary, depth + 1);
    }
}

static void scan_bus(uint8_t bus, unsigned depth) {
    for (uint8_t slot = 0; slot < 32; ++slot) {
        uint32_t id = pci_read32(bus, slot, 0, 0);
        if ((id & 0xffff) == 0xffff) continue;
        scan_function(bus, slot, 0, depth);
        uint32_t header = pci_read32(bus, slot, 0, 0x0c);
        if ((header >> 16) & 0x80)
            for (uint8_t func = 1; func < 8; ++func) scan_function(bus, slot, func, depth);
    }
}

static char *hex2(char *out, unsigned value) {
    static const char digits[] = "0123456789abcdef";
    *out++ = digits[(value >> 4) & 15];
    *out++ = digits[value & 15];
    return out;
}

static char *hex4(char *out, unsigned value) {
    out = hex2(out, (value >> 8) & 255);
    return hex2(out, value & 255);
}

static void format_device(const struct pci_device *d, char *out) {
    char *p = out;
    p = hex2(p, d->bus); *p++ = ':'; p = hex2(p, d->slot); *p++ = '.';
    *p++ = "0123456789abcdef"[d->func & 15];
    *p++ = ' '; p = hex4(p, d->vendor); *p++ = ':'; p = hex4(p, d->device);
    *p++ = ' '; p = hex2(p, d->class_code); *p++ = '.'; p = hex2(p, d->subclass);
    *p++ = '.'; p = hex2(p, d->progif);
    *p = 0;
}

void pci_init(void) {
    device_count = 0;
    scan_bus(0, 0);
    serial_text("SEVER NATIVE: PCI devices=");
    serial_hex((uint64_t)device_count);
    serial_text("\r\n");
    for (int i = 0; i < device_count; ++i) {
        char line[48];
        format_device(&devices[i], line);
        serial_text("SEVER NATIVE: PCI ");
        serial_text(line);
        serial_text("\r\n");
    }
}

void pci_report(void (*show)(const char *)) {
    char line[48];
    for (int i = 0; i < device_count; ++i) {
        format_device(&devices[i], line);
        show(line);
    }
}

int pci_count(void) { return device_count; }

const struct pci_device *pci_device(int index) {
    return index >= 0 && index < device_count ? &devices[index] : NULL;
}

const struct pci_device *pci_find(uint16_t vendor, uint16_t device) {
    for (int i = 0; i < device_count; ++i)
        if (devices[i].vendor == vendor && devices[i].device == device) return &devices[i];
    return NULL;
}

const struct pci_device *pci_find_class(uint8_t class_code, uint8_t subclass) {
    for (int i = 0; i < device_count; ++i)
        if (devices[i].class_code == class_code && devices[i].subclass == subclass) return &devices[i];
    return NULL;
}
