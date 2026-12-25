#include "platform.h"
#include "accounts.h"

#define PAGE_BYTES UINT64_C(4096)

static void serial_init(void) {
    out8(0x3f9, 0);
    out8(0x3fb, 0x80);
    out8(0x3f8, 1);
    out8(0x3f9, 0);
    out8(0x3fb, 3);
    out8(0x3fa, 7);
    out8(0x3fc, 3);
}

static void serial_char(char c) {
    for (unsigned i = 0; i < 10000000; ++i) {
        if ((in8(0x3fd) & 0x60) == 0x60) {
            out8(0x3f8, (uint8_t)c);
            return;
        }
        __asm__ volatile("pause");
    }
}

void serial_text(const char *s) {
    while (*s)
        serial_char(*s++);
}

void serial_hex(uint64_t value) {
    serial_text("0x");
    for (int shift = 60; shift >= 0; shift -= 4)
        serial_char("0123456789abcdef"[(value >> shift) & 15]);
}

char *decimal(uint64_t value, char buf[21]) {
    unsigned pos = 20;
    buf[pos] = 0;
    do { buf[--pos] = (char)('0' + value % 10); value /= 10; } while (value);
    return buf + pos;
}

void report_boot_error(uint64_t status) {
    serial_init();
    serial_text("SEVER NATIVE: EFI ERROR ");
    serial_hex(status);
    serial_text("\r\n");
}

void report_signature_error(void) {
    serial_init();
    serial_text("SEVER NATIVE: KERNEL SIGNATURE INVALID\r\n");
}

/* Original 5 by 7 glyphs, one five-bit row per byte. */
static const uint8_t glyphs[127][7] = {
    ['A']={14,17,17,31,17,17,17}, ['B']={30,17,17,30,17,17,30},
    ['C']={14,17,16,16,16,17,14}, ['D']={30,17,17,17,17,17,30},
    ['E']={31,16,16,30,16,16,31}, ['F']={31,16,16,30,16,16,16},
    ['G']={14,17,16,23,17,17,14}, ['H']={17,17,17,31,17,17,17},
    ['I']={14,4,4,4,4,4,14},      ['J']={7,2,2,2,18,18,12},
    ['K']={17,18,20,24,20,18,17}, ['L']={16,16,16,16,16,16,31},
    ['M']={17,27,21,21,17,17,17}, ['N']={17,25,25,21,19,19,17},
    ['O']={14,17,17,17,17,17,14}, ['P']={30,17,17,30,16,16,16},
    ['Q']={14,17,17,17,21,18,13}, ['R']={30,17,17,30,20,18,17},
    ['S']={15,16,16,14,1,1,30},   ['T']={31,4,4,4,4,4,4},
    ['U']={17,17,17,17,17,17,14}, ['V']={17,17,17,17,17,10,4},
    ['W']={17,17,17,21,21,27,17}, ['X']={17,17,10,4,10,17,17},
    ['Y']={17,17,10,4,4,4,4},     ['Z']={31,1,2,4,8,16,31},
    ['a']={0,0,14,1,15,17,15}, ['b']={16,16,22,25,17,17,30},
    ['c']={0,0,14,17,16,17,14}, ['d']={1,1,13,19,17,17,15},
    ['e']={0,0,14,17,31,16,14}, ['f']={6,9,8,28,8,8,8},
    ['g']={0,0,15,17,15,1,14}, ['h']={16,16,22,25,17,17,17},
    ['i']={4,0,12,4,4,4,14}, ['j']={2,0,6,2,2,18,12},
    ['k']={16,16,18,20,24,20,18}, ['l']={12,4,4,4,4,4,14},
    ['m']={0,0,26,21,21,21,21}, ['n']={0,0,22,25,17,17,17},
    ['o']={0,0,14,17,17,17,14}, ['p']={0,0,30,17,30,16,16},
    ['q']={0,0,15,17,15,1,1}, ['r']={0,0,22,25,16,16,16},
    ['s']={0,0,15,16,14,1,30}, ['t']={8,8,28,8,8,9,6},
    ['u']={0,0,17,17,17,19,13}, ['v']={0,0,17,17,17,10,4},
    ['w']={0,0,17,17,21,21,10}, ['x']={0,0,17,10,4,10,17},
    ['y']={0,0,17,17,15,1,14}, ['z']={0,0,31,2,4,8,31},
    ['0']={14,17,19,21,25,17,14}, ['1']={4,12,4,4,4,4,14},
    ['2']={14,17,1,2,4,8,31}, ['3']={30,1,1,14,1,1,30},
    ['4']={2,6,10,18,31,2,2}, ['5']={31,16,16,30,1,1,30},
    ['6']={14,16,16,30,17,17,14}, ['7']={31,1,2,4,8,8,8},
    ['8']={14,17,17,14,17,17,14}, ['9']={14,17,17,15,1,1,14},
    ['!']={4,4,4,4,4,0,4}, [34]={10,10,10}, ['#']={10,31,10,10,31,10,0},
    ['$']={4,15,20,14,5,30,4}, ['%']={25,26,2,4,8,11,19}, ['&']={12,18,20,8,21,18,13},
    [39]={4,4,8}, ['(']={2,4,8,8,8,4,2}, [')']={8,4,2,2,2,4,8},
    ['*']={0,17,10,31,10,17,0}, ['+']={0,4,4,31,4,4,0}, [',']={0,0,0,0,0,4,8},
    ['-']={0,0,0,31,0,0,0}, ['.']={0,0,0,0,0,0,4}, ['/']={1,2,2,4,8,8,16},
    [':']={0,0,4,0,0,4,0}, [';']={0,0,4,0,0,4,8}, ['<']={2,4,8,16,8,4,2},
    ['=']={0,0,31,0,31,0,0}, ['>']={8,4,2,1,2,4,8}, ['?']={14,17,1,2,4,0,4},
    ['@']={14,17,23,21,23,16,14}, ['[']={14,8,8,8,8,8,14}, [92]={16,8,8,4,2,2,1},
    [']']={14,2,2,2,2,2,14}, ['^']={4,10,17}, ['_']={0,0,0,0,0,0,31},
    [96]={8,4,2}, ['{']={3,4,4,8,4,4,3}, ['|']={4,4,4,4,4,4,4},
    ['}']={24,4,4,2,4,4,24}, ['~']={0,0,9,22,0,0,0}
};

void draw_text(const struct screen *screen, const char *text,
                      unsigned x, unsigned y, unsigned scale, uint32_t color) {
    volatile uint32_t *pixels = (volatile uint32_t *)(uintptr_t)screen->address;
    for (; *text && x + 5 * scale <= screen->width; ++text, x += 6 * scale) {
        unsigned ch = (unsigned char)*text;
        if (ch >= 127)
            continue;
        const uint8_t *glyph = glyphs[ch];
        for (unsigned dy = 0; dy < 7 * scale && y + dy < screen->height; ++dy)
            for (unsigned dx = 0; dx < 5 * scale; ++dx)
                if (glyph[dy / scale] & (16 >> (dx / scale)))
                    pixels[(size_t)(y + dy) * screen->stride + x + dx] = color;
    }
}

struct screen_line {
    const char *text;
    unsigned y, scale;
};

static int report_on_screen(const struct screen *screen, int passed) {
    static const struct screen_line lines[] = {
        {"SEVER", 36, 5}, {"KERNEL READY", 105, 2},
        {"PAGE FAIL", 138, 2}, {"PAGE OK", 138, 2}
    };
    if (!screen->address || screen->width < BOOT_SCREEN_MIN_WIDTH ||
        screen->height < BOOT_SCREEN_MIN_HEIGHT)
        return 0;
    volatile uint32_t *pixels = (volatile uint32_t *)(uintptr_t)screen->address;
    for (unsigned y = 0; y < screen->height; ++y)
        for (unsigned x = 0; x < screen->width; ++x)
            pixels[(size_t)y * screen->stride + x] = 0x181818;
    const unsigned visible[] = {0, 1, passed ? 3u : 2u};
    for (unsigned i = 0; i < 3; ++i) {
        const struct screen_line *line = &lines[visible[i]];
        draw_text(screen, line->text, 32, line->y, line->scale, 0xf0f0f0);
    }
    return 1;
}

static int test_pages(uint64_t first, uint64_t second) {
    if (!first || !second || first == second)
        return 0;
    volatile uint64_t *a = (volatile uint64_t *)(uintptr_t)first;
    volatile uint64_t *b = (volatile uint64_t *)(uintptr_t)second;
    for (size_t i = 0; i < PAGE_BYTES / sizeof(*a); ++i) {
        a[i] = first ^ i;
        b[i] = ~(second ^ i);
    }
    for (size_t i = 0; i < PAGE_BYTES / sizeof(*a); ++i)
        if (a[i] != (first ^ i) || b[i] != ~(second ^ i))
            return 0;
    return 1;
}

uint32_t boot_clock_seconds;
_Noreturn void kernel_run(const struct boot_info *boot) {
    boot_clock_seconds = boot->clock_seconds;
    serial_init();
    security_seed();
    install_interrupts();
    pmm_init(boot);
    serial_text("SEVER NATIVE: boot services exited\r\nmap entries=");
    serial_hex(boot->map_bytes / boot->descriptor_bytes);
    uint64_t first = pmm_alloc(1);
    uint64_t second = pmm_alloc(1);
    serial_text(" page1=");
    serial_hex(first);
    serial_text(" page2=");
    serial_hex(second);
    serial_text("\r\n");
    int passed = test_pages(first, second);
    pmm_free(first, 1);
    pmm_free(second, 1);
    serial_text("SEVER NATIVE: MEM total=");
    serial_hex(pmm_total_pages());
    serial_text(" used=");
    serial_hex(pmm_used_pages());
    serial_text(" free=");
    serial_hex(pmm_free_pages());
    serial_text("\r\n");
    cpu_init();
    security_init();
    process_init_stack();
    pci_init();
    gpu_init();
    usb_init(boot->screen.width, boot->screen.height);
    acpi_init(boot->acpi_rsdp);
    smbios_init(boot->smbios);
    uint32_t rtc = rtc_seconds();
    if (rtc != UINT32_MAX) boot_clock_seconds = rtc;
    serial_text(passed ? "SEVER NATIVE: PAGE OK\r\n" : "SEVER NATIVE: PAGE FAIL\r\n");
    int shown = report_on_screen(&boot->screen, passed);
    start_timer();
    while (timer_ticks() < 10)
        __asm__ volatile("hlt");
    serial_text("SEVER NATIVE: PIT OK ticks=");
    serial_hex(timer_ticks());
    serial_text("\r\n");
    net_init();
    iommu_init();
    accounts_init();
    serial_text(shown ? "SEVER NATIVE: SCREEN READY\r\n" : "SEVER NATIVE: NO SCREEN\r\n");
    if (passed && shown && start_keyboard())
        run_console(&boot->screen);
    serial_text("SEVER NATIVE: CONSOLE UNAVAILABLE\r\n");
    for (;;)
        __asm__ volatile("hlt");
}
