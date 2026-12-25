#include "platform.h"

/* DMA guard. Without an IOMMU the kernel cannot confine a device's DMA, so it
   keeps bus mastering off for every PCI function it does not drive and
   reports whether the firmware exposes an IOMMU (DMAR for VT-d, IVRS for
   AMD-Vi) that a future driver could program. */

static unsigned allowed, blocked;
static int kind;

static int kernel_driven(const struct pci_device *d) {
    if (d->vendor == 0x8086 && d->device == 0x100e) return 1; /* e1000 */
    if (d->vendor == 0x106b && d->device == 0x003f) return 1; /* OHCI */
    if (d->vendor == 0x15ad && d->device == 0x0405) return 1; /* VMSVGA */
    return 0;
}

void iommu_init(void) {
    kind = acpi_iommu_kind();
    allowed = blocked = 0;
    for (int i = 0; i < pci_count(); ++i) {
        const struct pci_device *d = pci_device(i);
        if (!d) continue;
        uint16_t command = pci_read16(d->bus, d->slot, d->func, 0x04);
        if (kernel_driven(d)) {
            if (!(command & 0x4)) pci_write32(d->bus, d->slot, d->func, 0x04, command | 0x4);
            ++allowed;
        } else {
            if (command & 0x4) pci_write32(d->bus, d->slot, d->func, 0x04, command & ~0x4);
            ++blocked;
        }
    }
    serial_text("SEVER NATIVE: IOMMU kind=");
    serial_hex((uint64_t)kind);
    serial_text(" allowed=");
    serial_hex(allowed);
    serial_text(" blocked=");
    serial_hex(blocked);
    serial_text("\r\n");
}

uint32_t iommu_allowed(void) { return allowed; }
uint32_t iommu_blocked(void) { return blocked; }

static char *put(char *p, const char *s) {
    while (*s) *p++ = *s++;
    return p;
}

static char *put_number(char *p, uint64_t value) {
    char buf[21];
    const char *s = decimal(value, buf);
    while (*s) *p++ = *s++;
    return p;
}

void iommu_report(void (*show)(const char *)) {
    char line[96], *p = line;
    p = put(p, "DMA: bus master on ");
    p = put_number(p, allowed);
    p = put(p, " devices, off ");
    p = put_number(p, blocked);
    p = put(p, ", IOMMU ");
    p = put(p, kind == 1 ? "VT-d" : kind == 2 ? "AMD-Vi" : "absent");
    *p = 0;
    show(line);
}

void iommu_selftest(void (*show)(const char *)) {
    unsigned passed = 0, failed = 0;
    for (int i = 0; i < pci_count(); ++i) {
        const struct pci_device *d = pci_device(i);
        if (!d) continue;
        int on = (pci_read16(d->bus, d->slot, d->func, 0x04) & 0x4) != 0;
        if (on == kernel_driven(d)) ++passed; else ++failed;
    }
    show(failed ? "DMA: FAIL" : "DMA: OK");
    serial_text("SEVER NATIVE: IOMMU passed=");
    serial_hex(passed);
    serial_text(" failed=");
    serial_hex(failed);
    serial_text("\r\n");
}
