#include "boot.h"

struct ed25519_part { const uint8_t *data; size_t length; };
int ed25519_verify_parts(const uint8_t signature[64], const struct ed25519_part *parts,
                         unsigned count, const uint8_t public_key[32]);
extern const uint8_t sever_app_key[32];

/* x86-64 UEFI uses the Microsoft x64 calling convention selected by the build. */
typedef uint64_t status;
#define EFI_ERROR_BIT (UINT64_C(1) << 63)
#define INVALID_PARAMETER (EFI_ERROR_BIT | 2)
#define BUFFER_TOO_SMALL (EFI_ERROR_BIT | 5)
#define UNSUPPORTED (EFI_ERROR_BIT | 3)

struct guid {
    uint32_t a;
    uint16_t b, c;
    uint8_t d[8];
};

struct graphics_info {
    uint32_t version, width, height, format;
    uint32_t masks[4], stride;
};

struct graphics_mode {
    uint32_t count, current;
    struct graphics_info *info;
    size_t info_bytes;
    uint64_t base;
    size_t bytes;
};

struct graphics {
    void *methods[3];
    struct graphics_mode *mode;
};

struct boot_services {
    uint8_t header[24];
    void *raise_tpl, *restore_tpl;
    status (*allocate_pages)(uint32_t, uint32_t, size_t, uint64_t *);
    status (*free_pages)(uint64_t, size_t);
    status (*get_map)(size_t *, void *, size_t *, size_t *, uint32_t *);
    status (*allocate_pool)(uint32_t, size_t, void **);
    status (*free_pool)(void *);
    void *before_handle[9];
    status (*handle_protocol)(void *, const struct guid *, void **);
    void *before_exit[9];
    status (*exit_services)(void *, size_t);
    void *before_locate[9];
    status (*locate_handles)(uint32_t, const struct guid *, void *, size_t *, void ***);
};

struct text_output {
    void *reset;
    status (*write)(struct text_output *, const uint16_t *);
};

struct efi_time {
    uint16_t year;
    uint8_t month, day, hour, minute, second, reserved;
    uint32_t nanosecond;
    int16_t timezone;
    uint8_t daylight, pad;
};
struct runtime_table {
    uint8_t header[24];
    status (*get_time)(struct efi_time *, void *);
};
struct config_table {
    struct guid vendor_guid;
    void *vendor_table;
};
struct system_table {
    uint8_t before_console_out[56];
    void *console_out_handle;
    struct text_output *console_out;
    void *error_handle;
    struct text_output *std_error;
    struct runtime_table *runtime_services;
    struct boot_services *services;
    uint64_t table_entries;
    struct config_table *config_table;
};

_Static_assert(sizeof(void *) == 8 && sizeof(struct memory_range) == 40, "UEFI x64 ABI");
_Static_assert(offsetof(struct boot_services, get_map) == 56, "GetMemoryMap");
_Static_assert(offsetof(struct boot_services, exit_services) == 232, "ExitBootServices");
_Static_assert(offsetof(struct boot_services, handle_protocol) == 152, "HandleProtocol");
_Static_assert(offsetof(struct boot_services, locate_handles) == 312, "LocateHandleBuffer");
_Static_assert(offsetof(struct system_table, services) == 96, "BootServices");
_Static_assert(offsetof(struct system_table, config_table) == 112, "ConfigurationTable");
_Static_assert(offsetof(struct graphics_info, stride) == 32, "PixelsPerScanLine");

static struct boot_info boot;

static const struct guid gop = {
    0x9042a9de, 0x23dc, 0x4a38, {0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a}
};
static const struct guid acpi20 = {
    0x8868e871, 0xe4f1, 0x11d3, {0xbc, 0x80, 0x00, 0xc0, 0x4f, 0xa3, 0x27, 0x88}
};
static const struct guid acpi10 = {
    0xeb9d2d30, 0x2d88, 0x11d3, {0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d}
};
static const struct guid smbios_guid = {
    0xeb9d2d31, 0x2d88, 0x11d3, {0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d}
};
static const struct guid smbios3_guid = {
    0xf2fd1544, 0x9794, 0x4a2c, {0x99, 0x2e, 0xe5, 0xbb, 0xcf, 0x20, 0xe3, 0x94}
};

static int same_guid(const struct guid *a, const struct guid *b) {
    const uint8_t *x = (const uint8_t *)a, *y = (const uint8_t *)b;
    for (unsigned i = 0; i < sizeof(*a); ++i)
        if (x[i] != y[i]) return 0;
    return 1;
}

static void find_tables(const struct system_table *system) {
    if (!system->config_table) return;
    for (uint64_t i = 0; i < system->table_entries; ++i) {
        const struct guid *id = &system->config_table[i].vendor_guid;
        void *table = system->config_table[i].vendor_table;
        if (!table) continue;
        if (same_guid(id, &acpi20) || (same_guid(id, &acpi10) && !boot.acpi_rsdp))
            boot.acpi_rsdp = (uint64_t)(uintptr_t)table;
        else if (same_guid(id, &smbios3_guid) || (same_guid(id, &smbios_guid) && !boot.smbios))
            boot.smbios = (uint64_t)(uintptr_t)table;
    }
}

static int select_screen(struct boot_services *services, void *handle) {
    void *interface = NULL;
    if (!handle || services->handle_protocol(handle, &gop, &interface) != 0 || !interface)
        return 0;
    const struct graphics_mode *mode = ((struct graphics *)interface)->mode;
    if (!mode || !mode->info || mode->info_bytes < sizeof(struct graphics_info))
        return 0;
    const struct graphics_info *info = mode->info;
    if (info->format > 1 || !mode->base || info->width < BOOT_SCREEN_MIN_WIDTH ||
        info->height < BOOT_SCREEN_MIN_HEIGHT || info->width > info->stride ||
        info->height > mode->bytes / 4 / info->stride ||
        mode->base > UINT64_MAX - mode->bytes)
        return 0;
    boot.screen = (struct screen){mode->base, mode->bytes, info->width, info->height, info->stride, info->format};
    return 1;
}

static void find_screen(const struct system_table *system) {
    struct boot_services *services = system->services;
    if (select_screen(services, system->console_out_handle))
        return;
    size_t count = 0;
    void **handles = NULL;
    if (services->locate_handles(2 /* ByProtocol */, &gop, NULL, &count, &handles) != 0)
        return;
    for (size_t i = 0; i < count; ++i)
        if (select_screen(services, handles[i]))
            break;
    services->free_pool(handles);
}

static void firmware_error(const struct system_table *system, status code) {
    struct text_output *out = system->std_error ? system->std_error : system->console_out;
    if (!out)
        return;
    uint16_t message[] = u"SEVER NATIVE: EFI ERROR 0x0000000000000000\r\n";
    const size_t start = sizeof("SEVER NATIVE: EFI ERROR 0x") - 1;
    for (size_t i = 0; i < 16; ++i)
        message[start + i] = (uint16_t)"0123456789abcdef"[(code >> (60 - 4*i)) & 15];
    out->write(out, message);
}

extern char __ImageBase[];
void *memcpy(void *destination, const void *source, size_t count);
status efi_main(void *, struct system_table *);
static int relocated;
static uint64_t old_image_base, old_image_pages;
static int signature_ok;

int kernel_signature_valid(void) { return signature_ok; }

struct zero_region { uint32_t offset, length; };

/* The image carries an Ed25519 signature in its .sig section over the PE
   headers and the raw data of every section, with the 64-byte signature
   field, the ImageBase field (rewritten by the firmware loader) and every PE
   relocation slot zeroed, so the firmware may load and relocate the image
   anywhere. */
static int verify_kernel_signature(void) {
    const uint8_t *base = (const uint8_t *)__ImageBase;
    if (base[0] != 'M' || base[1] != 'Z') return 0;
    uint32_t pe_off = *(const uint32_t *)(base + 0x3c);
    const uint8_t *pe = base + pe_off;
    if (pe[0] != 'P' || pe[1] != 'E') return 0;
    uint16_t nsec = *(const uint16_t *)(pe + 6);
    uint16_t optsize = *(const uint16_t *)(pe + 20);
    const uint8_t *opt = pe + 24;
    uint32_t image_size = *(const uint32_t *)(opt + 56);
    uint32_t headers = *(const uint32_t *)(opt + 60);
    uint32_t reloc_rva = *(const uint32_t *)(opt + 112 + 5 * 8);
    uint32_t reloc_size = *(const uint32_t *)(opt + 112 + 5 * 8 + 4);
    if (headers > image_size || nsec > 16) return 0;
    uint32_t ranges[32][2];
    unsigned nranges = 0;
    ranges[nranges][0] = 0; ranges[nranges][1] = headers; ++nranges;
    const uint8_t *sec = opt + optsize;
    uint32_t sig_va = 0;
    int found = 0;
    for (unsigned i = 0; i < nsec; ++i, sec += 40) {
        uint32_t vsize = *(const uint32_t *)(sec + 8);
        uint32_t va = *(const uint32_t *)(sec + 12);
        uint32_t rsize = *(const uint32_t *)(sec + 16);
        uint32_t size = vsize < rsize ? vsize : rsize;
        if (va > image_size || size > image_size - va) return 0;
        ranges[nranges][0] = va; ranges[nranges][1] = va + size; ++nranges;
        if (sec[0] == '.' && sec[1] == 's' && sec[2] == 'i' && sec[3] == 'g' && !sec[4]) {
            if (vsize < 80) return 0;
            sig_va = va; found = 1;
        }
    }
    if (!found) return 0;
    const uint8_t *sig = base + sig_va;
    static const char magic[16] = "SEVERKERNELSIG";
    for (unsigned k = 0; k < 16; ++k)
        if (sig[k] != (uint8_t)magic[k]) return 0;
    struct zero_region regions[256];
    unsigned count = 0;
    regions[count++] = (struct zero_region){sig_va + 16, 64};
    regions[count++] = (struct zero_region){pe_off + 48, 8}; /* ImageBase */
    if (!reloc_size || reloc_rva > image_size || image_size - reloc_rva < reloc_size) return 0;
    const uint8_t *p = base + reloc_rva;
    const uint8_t *end = p + reloc_size;
    while (p + 8 <= end) {
        uint32_t page_rva = *(const uint32_t *)p;
        uint32_t block = *(const uint32_t *)(p + 4);
        if (block < 8 || p + block > end) break;
        unsigned n = (block - 8) / 2;
        const uint16_t *entries = (const uint16_t *)(p + 8);
        for (unsigned i = 0; i < n; ++i) {
            if ((entries[i] >> 12) != 10) continue;
            uint32_t off = page_rva + (entries[i] & 0xfff);
            if (off + 8 > image_size || count >= 256) return 0;
            regions[count++] = (struct zero_region){off, 8};
        }
        p += block;
    }
    for (unsigned i = 1; i < count; ++i) {
        struct zero_region key = regions[i];
        unsigned j = i;
        while (j > 0 && regions[j-1].offset > key.offset) { regions[j] = regions[j-1]; --j; }
        regions[j] = key;
    }
    for (unsigned i = 1; i < nranges; ++i) {
        uint32_t key0 = ranges[i][0], key1 = ranges[i][1];
        unsigned j = i;
        while (j > 0 && ranges[j-1][0] > key0) {
            ranges[j][0] = ranges[j-1][0]; ranges[j][1] = ranges[j-1][1]; --j;
        }
        ranges[j][0] = key0; ranges[j][1] = key1;
    }
    struct ed25519_part parts[512];
    static const uint8_t zeros[64];
    unsigned used = 0, r = 0;
    for (unsigned i = 0; i < nranges; ++i) {
        uint32_t pos = ranges[i][0], endpos = ranges[i][1];
        while (r < count && regions[r].offset + regions[r].length <= pos) ++r;
        while (r < count && regions[r].offset < endpos) {
            if (regions[r].offset > pos) {
                if (used >= 512) return 0;
                parts[used++] = (struct ed25519_part){base + pos, regions[r].offset - pos};
            }
            if (used >= 512) return 0;
            parts[used++] = (struct ed25519_part){zeros, regions[r].length};
            pos = regions[r].offset + regions[r].length;
            ++r;
        }
        if (pos < endpos) {
            if (used >= 512) return 0;
            parts[used++] = (struct ed25519_part){base + pos, endpos - pos};
        }
    }
    return ed25519_verify_parts(sig + 16, parts, used, sever_app_key);
}

static uint64_t boot_random(void) {
    uint64_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    uint64_t value = ((uint64_t)hi << 32) | lo;
    value ^= value >> 33;
    value *= UINT64_C(0xff51afd7ed558ccd);
    value ^= value >> 33;
    return value;
}

/* Move the image to a random 4 KiB aligned slot inside a 16 MiB window and
   apply the PE base relocations, so the kernel address is not predictable. */
static void relocate_image(void *image, struct system_table *system,
                           struct boot_services *services) {
    uint8_t *base = (uint8_t *)__ImageBase;
    if (base[0] != 'M' || base[1] != 'Z') return;
    uint32_t pe_off = *(const uint32_t *)(base + 0x3c);
    const uint8_t *pe = base + pe_off;
    if (pe[0] != 'P' || pe[1] != 'E') return;
    const uint8_t *opt = pe + 24;
    if (*(const uint16_t *)opt != 0x20b) return;
    uint32_t entry_rva = *(const uint32_t *)(opt + 16);
    uint32_t image_size = *(const uint32_t *)(opt + 56);
    uint32_t reloc_rva = *(const uint32_t *)(opt + 112 + 5 * 8);
    uint32_t reloc_size = *(const uint32_t *)(opt + 112 + 5 * 8 + 4);
    if (!image_size || !reloc_size || !entry_rva) return;
    size_t pages = (image_size + 4095) / 4096;
    uint64_t allocation = 0;
    size_t total = pages + 4096;
    if (services->allocate_pages(0, 2, total, &allocation) != 0) {
        total = pages;
        if (services->allocate_pages(0, 2, total, &allocation) != 0) return;
    }
    uint64_t seed = boot_random();
    struct efi_time now;
    if (system->runtime_services && system->runtime_services->get_time &&
        !system->runtime_services->get_time(&now, NULL))
        seed ^= ((uint64_t)now.second << 32) ^ ((uint64_t)now.nanosecond << 16) ^ now.minute;
    size_t slots = total - pages + 1;
    uint64_t offset = (seed % slots) * 4096;
    uint8_t *target = (uint8_t *)(uintptr_t)(allocation + offset);
    memcpy(target, base, image_size);
    uint64_t delta = (uint64_t)(uintptr_t)target - (uint64_t)(uintptr_t)base;
    uint8_t *p = target + reloc_rva;
    uint8_t *end = p + reloc_size;
    while (p + 8 <= end) {
        uint32_t page_rva = *(const uint32_t *)p;
        uint32_t block = *(const uint32_t *)(p + 4);
        if (block < 8 || p + block > end) break;
        unsigned count = (block - 8) / 2;
        const uint16_t *entries = (const uint16_t *)(p + 8);
        for (unsigned i = 0; i < count; ++i) {
            if ((entries[i] >> 12) == 10) {
                uint64_t *slot = (uint64_t *)(target + page_rva + (entries[i] & 0xfff));
                *slot += delta;
            }
        }
        p += block;
    }
    if (offset) services->free_pages(allocation, offset / 4096);
    size_t tail = total - pages - offset / 4096;
    if (tail) services->free_pages((uint64_t)(uintptr_t)(target + pages * 4096), tail);
    *(uint64_t *)(target + ((uint8_t *)&old_image_base - base)) = (uint64_t)(uintptr_t)base;
    *(uint64_t *)(target + ((uint8_t *)&old_image_pages - base)) = pages;
    *(int *)(target + ((uint8_t *)&relocated - base)) = 1;
    void (*entry)(void *, struct system_table *) =
        (void (*)(void *, struct system_table *))(target + ((uint8_t *)(void *)efi_main - base));
    entry(image, system);
    for (;;) __asm__ volatile("cli; hlt");
}

status efi_main(void *image, struct system_table *system) {
    struct boot_services *services = system->services;
    if (!relocated) {
        if (!verify_kernel_signature()) {
            report_signature_error();
            for (;;) __asm__ volatile("cli; hlt");
        }
        signature_ok = 1;
        relocate_image(image, system, services);
    }
    if (old_image_base) {
        services->free_pages(old_image_base, old_image_pages);
        old_image_base = 0;
    }
    find_screen(system);
    find_tables(system);
    struct efi_time now;
    boot.clock_seconds = UINT32_MAX;
    if (system->runtime_services && system->runtime_services->get_time &&
        !system->runtime_services->get_time(&now, NULL) &&
        now.hour < 24 && now.minute < 60 && now.second < 60)
        boot.clock_seconds = (now.hour * 60u + now.minute) * 60u + now.second;
    void *map = NULL;
    size_t capacity = 0;
    int attempted_exit = 0;
    status result;
    for (;;) {
        size_t size = capacity, key = 0, stride = 0;
        uint32_t version = 0;
        result = services->get_map(&size, map, &key, &stride, &version);
        if (result == BUFFER_TOO_SMALL && size <= SIZE_MAX - 4096) {
            if (map)
                services->free_pool(map);
            map = NULL;
            capacity = size + 4096;
            result = services->allocate_pool(2 /* EfiLoaderData */, capacity, &map);
            if (result == 0)
                continue;
        }
        if (result != 0)
            break;
        if (version != 1 || stride < sizeof(struct memory_range) || !size || size % stride) {
            result = UNSUPPORTED;
            break;
        }
        boot.map = map;
        boot.map_bytes = size;
        boot.descriptor_bytes = stride;
        attempted_exit = 1;
        result = services->exit_services(image, key);
        if (result == 0) {
            __asm__ volatile("cli" ::: "memory");
            kernel_main(&boot);
        }
        if (result != INVALID_PARAMETER)
            break;
        /* The key expired. Obtain the final map again before the next exit. */
    }
    if (attempted_exit) {
        report_boot_error(result);
        for (;;)
            __asm__ volatile("cli; hlt");
    }
    if (map)
        services->free_pool(map);
    firmware_error(system, result);
    return result;
}
