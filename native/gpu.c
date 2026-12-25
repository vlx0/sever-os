#include "platform.h"

/* VMware SVGA II (VMSVGA) registers, mode and capabilities. */
enum {
    SVGA_REG_ID = 0, SVGA_REG_ENABLE = 1, SVGA_REG_WIDTH = 2, SVGA_REG_HEIGHT = 3,
    SVGA_REG_MAX_WIDTH = 4, SVGA_REG_MAX_HEIGHT = 5, SVGA_REG_DEPTH = 6,
    SVGA_REG_BITS_PER_PIXEL = 7, SVGA_REG_RED_MASK = 9, SVGA_REG_GREEN_MASK = 10,
    SVGA_REG_BLUE_MASK = 11, SVGA_REG_BYTES_PER_LINE = 12, SVGA_REG_FB_START = 13,
    SVGA_REG_FB_OFFSET = 14, SVGA_REG_VRAM_SIZE = 15, SVGA_REG_FB_SIZE = 16,
    SVGA_REG_CAPABILITIES = 17, SVGA_REG_MEM_START = 18, SVGA_REG_MEM_SIZE = 19,
    SVGA_REG_CONFIG_DONE = 20, SVGA_REG_SYNC = 21, SVGA_REG_BUSY = 22,
    SVGA_REG_PITCHLOCK = 32, SVGA_REG_IRQMASK = 33
};
enum {
    SVGA_CAP_RECT_COPY = 1u << 1, SVGA_CAP_CURSOR = 1u << 5, SVGA_CAP_CURSOR_BYPASS = 1u << 6,
    SVGA_CAP_ALPHA_CURSOR = 1u << 9, SVGA_CAP_3D = 1u << 14, SVGA_CAP_EXTENDED_FIFO = 1u << 15,
    SVGA_CAP_MULTIMON = 1u << 16, SVGA_CAP_PITCHLOCK = 1u << 17, SVGA_CAP_IRQMASK = 1u << 18
};

static int gpu_ready;
static uint16_t gpu_io, gpu_vendor, gpu_device;
static uint32_t gpu_id, gpu_max_width, gpu_max_height, gpu_vram, gpu_fb_start, gpu_fb_size;
static uint32_t gpu_caps, gpu_bpp, gpu_width, gpu_height, gpu_stride, gpu_mem_start, gpu_mem_size;

static uint32_t svga_read(uint32_t reg) {
    out32(gpu_io, reg);
    return in32((uint16_t)(gpu_io + 1));
}

static void svga_write(uint32_t reg, uint32_t value) {
    out32(gpu_io, reg);
    out32((uint16_t)(gpu_io + 1), value);
}

void gpu_init(void) {
    const struct pci_device *d = pci_find(0x15ad, 0x0405);
    if (!d) {
        serial_text("SEVER NATIVE: GPU none\r\n");
        return;
    }
    uint32_t bar0 = d->bar[0];
    if (!(bar0 & 1)) {
        serial_text("SEVER NATIVE: GPU no io\r\n");
        return;
    }
    gpu_io = (uint16_t)(bar0 & ~3u);
    gpu_vendor = d->vendor;
    gpu_device = d->device;
    uint32_t command = pci_read16(d->bus, d->slot, d->func, 0x04);
    pci_write32(d->bus, d->slot, d->func, 0x04, command | 0x7);
    svga_write(SVGA_REG_ID, 0x90000002u);
    gpu_id = svga_read(SVGA_REG_ID);
    if (gpu_id != 0x90000002u) {
        svga_write(SVGA_REG_ID, 0x90000001u);
        gpu_id = svga_read(SVGA_REG_ID);
    }
    gpu_max_width = svga_read(SVGA_REG_MAX_WIDTH);
    gpu_max_height = svga_read(SVGA_REG_MAX_HEIGHT);
    gpu_vram = svga_read(SVGA_REG_VRAM_SIZE);
    gpu_fb_start = svga_read(SVGA_REG_FB_START);
    gpu_fb_size = svga_read(SVGA_REG_FB_SIZE);
    gpu_caps = svga_read(SVGA_REG_CAPABILITIES);
    gpu_bpp = svga_read(SVGA_REG_BITS_PER_PIXEL);
    gpu_width = svga_read(SVGA_REG_WIDTH);
    gpu_height = svga_read(SVGA_REG_HEIGHT);
    gpu_stride = svga_read(SVGA_REG_BYTES_PER_LINE);
    gpu_mem_start = svga_read(SVGA_REG_MEM_START);
    gpu_mem_size = svga_read(SVGA_REG_MEM_SIZE);
    gpu_ready = 1;
    serial_text("SEVER NATIVE: GPU VMSVGA id="); serial_hex(gpu_id);
    serial_text(" max="); serial_hex(gpu_max_width); serial_text("x"); serial_hex(gpu_max_height);
    serial_text(" vram="); serial_hex(gpu_vram);
    serial_text(" fb="); serial_hex(gpu_fb_start);
    serial_text(" bpp="); serial_hex(gpu_bpp);
    serial_text(" caps="); serial_hex(gpu_caps);
    serial_text("\r\n");
}

static char *append(char *out, const char *text) {
    while (*text) *out++ = *text++;
    return out;
}

static char *append_number(char *out, uint64_t value) {
    char buf[21];
    return append(out, decimal(value, buf));
}

static char *append_hex(char *out, uint32_t value) {
    static const char digits[] = "0123456789abcdef";
    int started = 0;
    for (int shift = 28; shift >= 0; shift -= 4) {
        unsigned digit = (value >> shift) & 15;
        if (digit || started || !shift) { *out++ = digits[digit]; started = 1; }
    }
    return out;
}

void gpu_report(void (*show)(const char *)) {
    if (!gpu_ready) {
        show("No VMSVGA GPU.");
        return;
    }
    char line[96], *p = line;
    p = append(p, "GPU: VMSVGA ");
    p = append_hex(p, gpu_vendor); *p++ = ':'; p = append_hex(p, gpu_device);
    p = append(p, " id "); p = append_hex(p, gpu_id);
    *p = 0;
    show(line);
    p = line;
    p = append(p, "Max "); p = append_number(p, gpu_max_width); *p++ = 'x';
    p = append_number(p, gpu_max_height);
    p = append(p, ", VRAM "); p = append_number(p, gpu_vram / (1024 * 1024));
    p = append(p, " MB, mode "); p = append_number(p, gpu_width); *p++ = 'x';
    p = append_number(p, gpu_height); p = append(p, "x"); p = append_number(p, gpu_bpp);
    *p = 0;
    show(line);
    p = line;
    p = append(p, "FB "); p = append_hex(p, gpu_fb_start);
    p = append(p, " stride "); p = append_number(p, gpu_stride);
    p = append(p, " FIFO "); p = append_hex(p, gpu_mem_start);
    p = append(p, " size "); p = append_number(p, gpu_mem_size / 1024);
    p = append(p, " KB");
    *p = 0;
    show(line);
    p = line;
    p = append(p, "Caps:");
    if (gpu_caps & SVGA_CAP_RECT_COPY) p = append(p, " rect-copy");
    if (gpu_caps & SVGA_CAP_CURSOR) p = append(p, " cursor");
    if (gpu_caps & SVGA_CAP_CURSOR_BYPASS) p = append(p, " cursor-bypass");
    if (gpu_caps & SVGA_CAP_ALPHA_CURSOR) p = append(p, " alpha-cursor");
    if (gpu_caps & SVGA_CAP_3D) p = append(p, " 3d");
    if (gpu_caps & SVGA_CAP_EXTENDED_FIFO) p = append(p, " ext-fifo");
    if (gpu_caps & SVGA_CAP_MULTIMON) p = append(p, " multimon");
    if (gpu_caps & SVGA_CAP_PITCHLOCK) p = append(p, " pitchlock");
    if (gpu_caps & SVGA_CAP_IRQMASK) p = append(p, " irqmask");
    *p = 0;
    show(line);
}
