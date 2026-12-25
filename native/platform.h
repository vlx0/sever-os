#ifndef SEVER_PLATFORM_H
#define SEVER_PLATFORM_H
#include "boot.h"
#include "note_ui.h"

static inline void out8(uint16_t port, uint8_t value) {
    __asm__ volatile("outb %0, %1" : : "a"(value), "Nd"(port));
}
static inline uint8_t in8(uint16_t port) {
    uint8_t value;
    __asm__ volatile("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}
static inline void out16(uint16_t port, uint16_t value) {
    __asm__ volatile("outw %0, %1" : : "a"(value), "Nd"(port));
}
static inline uint16_t in16(uint16_t port) {
    uint16_t value;
    __asm__ volatile("inw %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}
static inline void out32(uint16_t port, uint32_t value) {
    __asm__ volatile("outl %0, %1" : : "a"(value), "Nd"(port));
}
static inline uint32_t in32(uint16_t port) {
    uint32_t value;
    __asm__ volatile("inl %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}
static inline void spectre_barrier(void) { __asm__ volatile("lfence" ::: "memory"); }

void serial_text(const char *);
void serial_hex(uint64_t);
void install_interrupts(void);
void start_timer(void);
uint64_t timer_ticks(void);
int start_keyboard(void);
void keyboard_irq(void);
struct input_event { int key, dx, dy; unsigned buttons, changed; int x, y, absolute; };
struct input_event read_input(void);
int poll_input(struct input_event *event);
void input_enqueue(struct input_event event);
void console_message(const char *message);
/* A command selected in Files, or an empty string for the interactive terminal. */
const char *open_desktop(const struct screen *);
int terminal_mouse(const struct input_event *);
void terminal_pointer(int show);
void draw_terminal_frame(const struct screen *);
void desktop_fuzz(void (*show)(const char *));
extern uint32_t boot_clock_seconds;
void draw_text(const struct screen *, const char *, unsigned, unsigned, unsigned, uint32_t);
_Noreturn void run_console(const struct screen *);
int mount_cd(void);
void cd_list(void (*show)(const char *));
void cd_directory(void (*entry)(const char *), void (*error)(const char *));
void cd_cat(const char *name, void (*show)(const char *));
enum cd_result { CD_OK, CD_MISSING, CD_ERROR, CD_TOO_LARGE };
enum cd_result cd_load(const char *name, uint8_t *out, unsigned capacity, unsigned *size);
int home_save(const char *name, const char *text, unsigned size);
void home_read(const char *name, void (*show)(const char *));
void home_list(void (*entry)(const char *), void (*error)(const char *));
void home_list_long(void (*entry)(const char *), void (*error)(const char *));
void home_fuzz(void (*show)(const char *));
int home_load(const char *name, char out[NOTE_BYTES + 1]);
struct process;
int show_note_page(const struct note_page *);
int note_event(void);
int dismiss_note_window(void);
int open_text_window(const char *title, unsigned width, unsigned height);
int text_window_line(unsigned row, unsigned col, const char *text);
int text_window_clear(void);
void window_close(struct process *p);
int desktop_take_refresh(void);
void desktop_return_to_terminal(void);
void start_tasks(void);
uint64_t uptime_seconds(void);
void schedule_tick(uint64_t tick);
void list_tasks(void (*show)(const char *));
void list_processes(void (*show)(const char *));
void pmm_init(const struct boot_info *);
uint64_t pmm_alloc(unsigned pages);
void pmm_free(uint64_t address, unsigned pages);
uint64_t pmm_total_pages(void);
uint64_t pmm_free_pages(void);
uint64_t pmm_used_pages(void);
uint32_t pmm_double_frees(void);
void process_selftest(void (*show)(const char *));
void process_kpti_selftest(void (*show)(const char *));
void cpu_init(void);
void cpu_report(void (*show)(const char *));
uint64_t cpu_features(void);
uint64_t cpu_tsc_mhz(void);
struct pci_device {
    uint8_t bus, slot, func, class_code, subclass, progif, header, irq;
    uint16_t vendor, device;
    uint32_t bar[6];
};
void pci_init(void);
void pci_report(void (*show)(const char *));
int pci_count(void);
const struct pci_device *pci_device(int index);
const struct pci_device *pci_find(uint16_t vendor, uint16_t device);
const struct pci_device *pci_find_class(uint8_t class_code, uint8_t subclass);
uint32_t pci_read32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);
void pci_write32(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset, uint32_t value);
uint16_t pci_read16(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);
uint8_t pci_read8(uint8_t bus, uint8_t slot, uint8_t func, uint8_t offset);
void usb_init(unsigned width, unsigned height);
void usb_poll(void);
void usb_report(void (*show)(const char *));
void usb_fuzz(void (*show)(const char *));
void gpu_init(void);
void gpu_report(void (*show)(const char *));
void acpi_init(uint64_t rsdp_hint);
void acpi_report(void (*show)(const char *));
int acpi_iommu_kind(void);
void iommu_init(void);
void iommu_report(void (*show)(const char *));
void iommu_selftest(void (*show)(const char *));
uint32_t iommu_allowed(void);
uint32_t iommu_blocked(void);
void acpi_poweroff(void);
void acpi_reboot(void);
uint32_t rtc_seconds(void);
uint32_t rtc_epoch_seconds(void);
void rtc_report(void (*show)(const char *));
void smbios_init(uint64_t hint);
void smbios_report(void (*show)(const char *));
void battery_report(void (*show)(const char *));
void net_init(void);
void net_report(void (*show)(const char *));
void net_dhcp(void (*show)(const char *));
void net_ping(const char *address, void (*show)(const char *));
void net_dns(const char *name, void (*show)(const char *));
uint32_t net_filtered_packets(void);
uint32_t net_bad_packets(void);
void security_seed(void);
void security_init(void);
void security_report(void (*show)(const char *));
uint64_t security_random(void);
int security_make_readonly(void *address, size_t size);
int security_page_readonly(const void *address);
_Noreturn void security_panic(const char *reason);
void interrupts_lock(void);
int interrupts_readonly(void);
uintptr_t interrupts_idt(void);
void net_selftest(void (*show)(const char *));
int net_ip_send(uint32_t dst_ip, uint8_t proto, const uint8_t *payload, unsigned length);
int net_poll_packets(uint64_t deadline);
uint32_t net_local_ip(void);
int net_link_up(void);
void net_tcp_command(const char *args, void (*show)(const char *));
int tcp_input(const uint8_t *ip, unsigned total);
int tcp_connect(uint32_t ip, uint16_t port);
int tcp_write(const uint8_t *data, unsigned length);
int tcp_read(uint8_t *buffer, unsigned capacity, uint32_t timeout_ticks);
void tcp_close(void);
int tcp_connected(void);
void net_https_command(const char *args, void (*show)(const char *));
int tls_connect(uint32_t ip, uint16_t port, const char *host);
int tls_write(const uint8_t *data, unsigned length);
int tls_read(uint8_t *buffer, unsigned capacity);
void tls_close(void);
void tls_selftest(void (*show)(const char *));
int security_unmap_page(uint64_t address);
int security_map_page(uint64_t address);
int security_page_present(const void *address);
int security_ibpb(void);
int ed25519_verify(const uint8_t signature[64], const uint8_t *message, size_t length,
                   const uint8_t public_key[32]);
int ed25519_verify2(const uint8_t signature[64], const uint8_t *part1, size_t len1,
                    const uint8_t *part2, size_t len2, const uint8_t public_key[32]);
int ed25519_verify3(const uint8_t signature[64], const uint8_t *part1, size_t len1,
                    const uint8_t *part2, size_t len2, const uint8_t *part3, size_t len3,
                    const uint8_t public_key[32]);
struct ed25519_part { const uint8_t *data; size_t length; };
int ed25519_verify_parts(const uint8_t signature[64], const struct ed25519_part *parts,
                         unsigned count, const uint8_t public_key[32]);
int ed25519_selftest(void);
struct sha512 {
    uint64_t h[8];
    uint64_t bytes;
    uint8_t buffer[128];
    unsigned used;
};
void sha512_init(struct sha512 *c);
void sha512_update(struct sha512 *c, const uint8_t *data, size_t length);
void sha512_final(struct sha512 *c, uint8_t out[64]);
extern const uint8_t sever_app_key[32];
void process_init_stack(void);
int process_guard_active(void);
uint32_t process_syscall_denied(void);
uint32_t process_syscall_bad_args(void);
void *memcpy(void *destination, const void *source, size_t count);
void *memset(void *destination, int byte, size_t count);
char *decimal(uint64_t value, char buf[21]);
#endif
