/* Exercise the loader against fake UEFI services before a real guest boot. */
#define efi_main fixture_loader
#define report_boot_error fixture_error
#define kernel_main fixture_kernel
#define kernel_signature_valid fixture_signature_valid
#include "../native/uefi.c"
#undef efi_main
#undef report_boot_error
#undef kernel_main
#undef kernel_signature_valid

static int raw_serial_calls;
void fixture_error(uint64_t code) { (void)code; ++raw_serial_calls; }
_Noreturn void fixture_kernel(const struct boot_info *info) { (void)info; __builtin_trap(); }

static struct graphics_info rgb = {.width=640, .height=480, .stride=640, .format=1};
static struct graphics_info blt = {.width=640, .height=480, .stride=640, .format=3};
static struct graphics_mode modes[2];
static struct graphics outputs[2];
static void *handles[] = {&outputs[0], &outputs[1]};

static status first_gop(const struct guid *guid, void *key, void **iface) {
    (void)guid; (void)key;
    *iface = handles[0];
    return 0;
}

static status get_gop(void *handle, const struct guid *guid, void **iface) {
    (void)guid;
    if (!handle) return UNSUPPORTED;
    *iface = handle;
    return 0;
}

static status list_gops(uint32_t method, const struct guid *guid, void *key,
                        size_t *count, void ***list) {
    (void)guid; (void)key;
    if (method != 2) return INVALID_PARAMETER;
    *count = 2;
    *list = handles;
    return 0;
}

static status free_list(void *list) {
    return list == handles ? 0 : INVALID_PARAMETER;
}

static status stop_before_handoff(size_t *size, void *map, size_t *key,
                                  size_t *stride, uint32_t *version) {
    (void)size; (void)map; (void)key; (void)stride; (void)version;
    return UNSUPPORTED;
}

/* Slots follow the UEFI x64 ABI, independently of the loader's declarations. */
static union { struct boot_services api; void (*slots[42])(void); } fake_services;
static union { struct system_table api; void *slots[16]; } fake_system;

static int error_writes;
static status check_message(struct text_output *output, const uint16_t *message) {
    static const uint16_t expected[] = u"SEVER NATIVE: EFI ERROR 0x8000000000000003\r\n";
    (void)output;
    for (size_t i = 0; i < sizeof(expected) / sizeof(*expected); ++i)
        if (message[i] != expected[i])
            return INVALID_PARAMETER;
    ++error_writes;
    return 0;
}

static int test_entry(void) {
    static struct text_output console = {.write = check_message};
    relocated = 1;  /* The fixture calls the loader in place, without KASLR. */
    fake_services.slots[3+4] = (void (*)(void))stop_before_handoff;
    fake_services.slots[3+6] = (void (*)(void))free_list;
    fake_services.slots[3+16] = (void (*)(void))get_gop;
    fake_services.slots[3+36] = (void (*)(void))list_gops;
    fake_services.slots[3+37] = (void (*)(void))first_gop;
    fake_system.slots[12] = &fake_services.api;
    for (unsigned i = 0; i < 2; ++i) {
        outputs[i].mode = &modes[i];
        modes[i].info_bytes = sizeof(rgb);
        modes[i].base = 0xc0000000ULL + 0x1000000ULL * i;
        modes[i].bytes = 640 * 480 * 4;
    }
    modes[0].info = &blt;
    modes[1].info = &rgb;
    fake_system.slots[7] = handles[0];
    fake_system.slots[10] = &console;  /* StdErr */
    int result = 0;
    if (fixture_loader(NULL, &fake_system.api) != UNSUPPORTED || boot.screen.address != modes[1].base)
        result |= 1;  /* Skip an unusable console and find a direct framebuffer. */
    boot.screen.address = 0;
    modes[0].info = &rgb;
    fake_system.slots[7] = handles[1];
    fake_system.slots[10] = NULL;
    fake_system.slots[8] = &console;   /* ConOut */
    if (fixture_loader(NULL, &fake_system.api) != UNSUPPORTED || boot.screen.address != modes[1].base)
        result |= 2;  /* Prefer the active console when both devices are usable. */
    if (raw_serial_calls)
        result |= 4;  /* A failed application returns the firmware's UART intact. */
    if (error_writes != 2)
        result |= 8;
    return result;
}

status efi_main(void *, struct system_table *);
void report_boot_error(uint64_t);

status test_boot(void *image, struct system_table *system) {
    int failures = test_entry();
    if (failures) {
        report_boot_error((uint64_t)failures);
        for (;;) __asm__ volatile("cli; hlt");
    }
    return efi_main(image, system);
}
