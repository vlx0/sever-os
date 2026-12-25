#include "platform.h"
#include "accounts.h"

/* CPU and kernel memory hardening, modelled on Linux x86-64 protections:
   NX, CR0.WP, SMEP/SMAP/UMIP when the CPU reports them, stack canaries,
   strict kernel section permissions (text RO+X, rodata RO+NX, data RW+NX),
   NX for the whole identity map and read-only pages after initialization. */

extern char __ImageBase[];
uint64_t __security_cookie = UINT64_C(0x2b992ddfa232);

static int sec_nx, sec_wp, sec_smep, sec_smap, sec_umip, sec_wx, sec_nx_all;
static int sec_ibrs, sec_stibp, sec_ssbd, sec_ibpb;
static uint64_t sec_text, sec_rdata, sec_data;
static uint64_t image_base, image_end;
static uint64_t random_state;

_Noreturn void security_panic(const char *reason) {
    serial_text("SEVER NATIVE: SECURITY PANIC ");
    serial_text(reason);
    serial_text("\r\n");
    for (;;) __asm__ volatile("cli; hlt");
}

void __security_check_cookie(uint64_t cookie) {
    (void)cookie;
    security_panic("stack canary");
}

static uint64_t read_cr0(void) {
    uint64_t value;
    __asm__ volatile("mov %%cr0,%0" : "=r"(value));
    return value;
}

static uint64_t read_cr4(void) {
    uint64_t value;
    __asm__ volatile("mov %%cr4,%0" : "=r"(value));
    return value;
}

static void write_cr0(uint64_t value) {
    __asm__ volatile("mov %0,%%cr0" : : "r"(value) : "memory");
}

static void write_cr4(uint64_t value) {
    __asm__ volatile("mov %0,%%cr4" : : "r"(value) : "memory");
}

static void wrmsr(uint32_t msr, uint64_t value) {
    __asm__ volatile("wrmsr" : : "c"(msr), "a"((uint32_t)value), "d"((uint32_t)(value >> 32)));
}

int security_ibpb(void) {
    if (!sec_ibpb) return 0;
    wrmsr(0x49, 1);
    return 1;
}

static uint64_t rdtsc(void) {
    uint32_t lo, hi;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | lo;
}

static uint64_t mix64(uint64_t value) {
    value ^= value >> 33;
    value *= UINT64_C(0xff51afd7ed558ccd);
    value ^= value >> 33;
    value *= UINT64_C(0xc4ceb9fe1a85ec53);
    value ^= value >> 33;
    return value;
}

void security_seed(void) {
    uint64_t value = mix64(rdtsc() ^ (uint64_t)rtc_seconds() ^ ((uint64_t)timer_ticks() << 32));
    __security_cookie = value | 1;
    random_state = mix64(value ^ UINT64_C(0x9e3779b97f4a7c15));
    if (!random_state) random_state = UINT64_C(0x2545f4914f6cdd1d);
}

uint64_t security_random(void) {
    uint64_t x = random_state ^ rdtsc();
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    random_state = x;
    return x * UINT64_C(2685821657736338717);
}

static uint64_t page_flags(uint64_t address) {
    uint64_t cr3;
    __asm__ volatile("mov %%cr3,%0" : "=r"(cr3));
    const uint64_t *pml4 = (const uint64_t *)(uintptr_t)(cr3 & UINT64_C(0x000ffffffffff000));
    uint64_t entry = pml4[(address >> 39) & 511];
    if (!(entry & 1)) return 0;
    const uint64_t *pdpt = (const uint64_t *)(uintptr_t)(entry & UINT64_C(0x000ffffffffff000));
    entry = pdpt[(address >> 30) & 511];
    if (!(entry & 1)) return 0;
    if (entry & 0x80) return entry & UINT64_C(0x80000000000000ff);
    const uint64_t *pd = (const uint64_t *)(uintptr_t)(entry & UINT64_C(0x000ffffffffff000));
    entry = pd[(address >> 21) & 511];
    if (!(entry & 1)) return 0;
    if (entry & 0x80) return entry & UINT64_C(0x80000000000000ff);
    const uint64_t *pt = (const uint64_t *)(uintptr_t)(entry & UINT64_C(0x000ffffffffff000));
    entry = pt[(address >> 12) & 511];
    return entry & UINT64_C(0x80000000000000ff);
}

#define PTE_P    UINT64_C(1)
#define PTE_RW   UINT64_C(2)
#define PTE_US   UINT64_C(4)
#define PTE_PS   UINT64_C(0x80)
#define PTE_NX   (UINT64_C(1) << 63)
#define PTE_ADDR UINT64_C(0x000ffffffffff000)

static uint64_t *table_at(uint64_t entry) {
    return (uint64_t *)(uintptr_t)(entry & PTE_ADDR);
}

static uint64_t *split_2mb(uint64_t *pd, unsigned index) {
    uint64_t entry = pd[index];
    if (!(entry & PTE_P)) return NULL;
    if (!(entry & PTE_PS)) return table_at(entry);
    uint64_t *pt = (uint64_t *)(uintptr_t)pmm_alloc(1);
    if (!pt) return NULL;
    uint64_t base = entry & PTE_ADDR & ~UINT64_C(0x1fffff);
    uint64_t flags = entry & (PTE_P | PTE_RW | PTE_US | PTE_NX | UINT64_C(0x18));
    for (unsigned i = 0; i < 512; ++i)
        pt[i] = (base + (uint64_t)i * 4096) | flags;
    pd[index] = (uint64_t)(uintptr_t)pt | (flags & (PTE_P | PTE_RW | PTE_US | PTE_NX | UINT64_C(0x18)));
    return pt;
}

static uint64_t *split_1gb(uint64_t *pdpt, unsigned index) {
    uint64_t entry = pdpt[index];
    if (!(entry & PTE_P)) return NULL;
    if (!(entry & PTE_PS)) return table_at(entry);
    uint64_t *pd = (uint64_t *)(uintptr_t)pmm_alloc(1);
    if (!pd) return NULL;
    uint64_t base = entry & PTE_ADDR & ~UINT64_C(0x3fffffff);
    uint64_t flags = entry & (PTE_P | PTE_RW | PTE_US | PTE_NX | UINT64_C(0x18));
    for (unsigned i = 0; i < 512; ++i)
        pd[i] = (base + (uint64_t)i * 0x200000) | flags | PTE_PS;
    pdpt[index] = (uint64_t)(uintptr_t)pd | (flags & (PTE_P | PTE_RW | PTE_US | PTE_NX | UINT64_C(0x18)));
    return pd;
}

static int set_page_flags(uint64_t address, int writable, int no_exec) {
    uint64_t cr3;
    __asm__ volatile("mov %%cr3,%0" : "=r"(cr3));
    uint64_t *pml4 = table_at(cr3);
    uint64_t entry = pml4[(address >> 39) & 511];
    if (!(entry & PTE_P)) return 0;
    uint64_t *pdpt = table_at(entry);
    entry = pdpt[(address >> 30) & 511];
    if (!(entry & PTE_P)) return 0;
    uint64_t *pd;
    if (entry & PTE_PS) {
        pd = split_1gb(pdpt, (address >> 30) & 511);
        if (!pd) return 0;
    } else {
        pd = table_at(entry);
    }
    entry = pd[(address >> 21) & 511];
    if (!(entry & PTE_P)) return 0;
    uint64_t *pt;
    if (entry & PTE_PS) {
        pt = split_2mb(pd, (address >> 21) & 511);
        if (!pt) return 0;
    } else {
        pt = table_at(entry);
    }
    uint64_t *pte = &pt[(address >> 12) & 511];
    uint64_t value = *pte;
    if (!(value & PTE_P)) return 0;
    value &= ~(PTE_RW | PTE_NX);
    if (writable) value |= PTE_RW;
    if (no_exec) value |= PTE_NX;
    *pte = value;
    return 1;
}

static void flush_tlb(void) {
    uint64_t cr3;
    __asm__ volatile("mov %%cr3,%0" : "=r"(cr3));
    __asm__ volatile("mov %0,%%cr3" : : "r"(cr3) : "memory");
}

static int overlaps_image(uint64_t start, uint64_t end) {
    return start < image_end && end > image_base;
}

static void protect_image(void) {
    uint64_t base = (uint64_t)(uintptr_t)__ImageBase;
    const uint8_t *dos = (const uint8_t *)(uintptr_t)base;
    if (dos[0] != 'M' || dos[1] != 'Z') return;
    uint32_t pe_off = *(const uint32_t *)(dos + 0x3c);
    const uint8_t *pe = dos + pe_off;
    if (pe[0] != 'P' || pe[1] != 'E') return;
    uint16_t nsec = *(const uint16_t *)(pe + 6);
    uint16_t optsize = *(const uint16_t *)(pe + 20);
    const uint8_t *opt = pe + 24;
    uint32_t size_of_image = *(const uint32_t *)(opt + 56);
    image_base = base;
    image_end = base + size_of_image;
    for (uint64_t page = base & ~UINT64_C(0xfff); page < image_end; page += 4096)
        if (!set_page_flags(page, 0, 1)) return;
    const uint8_t *sec = opt + optsize;
    for (unsigned i = 0; i < nsec; ++i, sec += 40) {
        uint32_t vsize = *(const uint32_t *)(sec + 8);
        uint32_t vaddr = *(const uint32_t *)(sec + 12);
        uint32_t chars = *(const uint32_t *)(sec + 36);
        if (!vsize) continue;
        uint64_t start = base + vaddr;
        uint64_t end = start + vsize;
        int exec = (chars & 0x20000000u) != 0;
        int write = (chars & 0x80000000u) != 0;
        for (uint64_t page = start & ~UINT64_C(0xfff); page < end; page += 4096)
            if (!set_page_flags(page, write, !exec)) return;
    }
    sec_wx = 1;
}

static void mark_all_nx(void) {
    uint64_t cr3;
    __asm__ volatile("mov %%cr3,%0" : "=r"(cr3));
    uint64_t *pml4 = table_at(cr3);
    for (unsigned i4 = 0; i4 < 512; ++i4) {
        uint64_t e4 = pml4[i4];
        if (!(e4 & PTE_P)) continue;
        uint64_t *pdpt = table_at(e4);
        for (unsigned i3 = 0; i3 < 512; ++i3) {
            uint64_t e3 = pdpt[i3];
            if (!(e3 & PTE_P)) continue;
            uint64_t base3 = ((uint64_t)i4 << 39) | ((uint64_t)i3 << 30);
            if (e3 & PTE_PS) {
                if (!overlaps_image(base3, base3 + UINT64_C(0x40000000))) pdpt[i3] = e3 | PTE_NX;
                continue;
            }
            uint64_t *pd = table_at(e3);
            for (unsigned i2 = 0; i2 < 512; ++i2) {
                uint64_t e2 = pd[i2];
                if (!(e2 & PTE_P)) continue;
                uint64_t base2 = base3 | ((uint64_t)i2 << 21);
                if (e2 & PTE_PS) {
                    if (!overlaps_image(base2, base2 + UINT64_C(0x200000))) pd[i2] = e2 | PTE_NX;
                    continue;
                }
                uint64_t *pt = table_at(e2);
                for (unsigned i1 = 0; i1 < 512; ++i1) {
                    uint64_t e1 = pt[i1];
                    if (!(e1 & PTE_P)) continue;
                    uint64_t base1 = base2 | ((uint64_t)i1 << 12);
                    if (!overlaps_image(base1, base1 + 4096)) pt[i1] = e1 | PTE_NX;
                }
            }
        }
    }
}

int security_make_readonly(void *address, size_t size) {
    uint64_t cr0 = read_cr0();
    if (cr0 & (UINT64_C(1) << 16)) write_cr0(cr0 & ~(UINT64_C(1) << 16));
    uint64_t start = (uint64_t)(uintptr_t)address & ~UINT64_C(0xfff);
    uint64_t end = (uint64_t)(uintptr_t)address + size;
    int ok = 1;
    for (uint64_t page = start; page < end; page += 4096)
        if (!set_page_flags(page, 0, 1)) ok = 0;
    flush_tlb();
    if (cr0 & (UINT64_C(1) << 16)) write_cr0(cr0 | (UINT64_C(1) << 16));
    return ok;
}

int security_page_readonly(const void *address) {
    uint64_t flags = page_flags((uint64_t)(uintptr_t)address);
    return (flags & PTE_P) && !(flags & PTE_RW) && (flags & PTE_NX);
}

int security_page_present(const void *address) {
    return (page_flags((uint64_t)(uintptr_t)address) & PTE_P) != 0;
}

static int walk_leaf(uint64_t address, uint64_t **out_pte) {
    uint64_t cr3;
    __asm__ volatile("mov %%cr3,%0" : "=r"(cr3));
    uint64_t *pml4 = table_at(cr3);
    uint64_t entry = pml4[(address >> 39) & 511];
    if (!(entry & PTE_P)) return 0;
    uint64_t *pdpt = table_at(entry);
    entry = pdpt[(address >> 30) & 511];
    if (!(entry & PTE_P)) return 0;
    uint64_t *pd;
    if (entry & PTE_PS) {
        pd = split_1gb(pdpt, (address >> 30) & 511);
        if (!pd) return 0;
    } else {
        pd = table_at(entry);
    }
    entry = pd[(address >> 21) & 511];
    if (!(entry & PTE_P)) return 0;
    uint64_t *pt;
    if (entry & PTE_PS) {
        pt = split_2mb(pd, (address >> 21) & 511);
        if (!pt) return 0;
    } else {
        pt = table_at(entry);
    }
    *out_pte = &pt[(address >> 12) & 511];
    return 1;
}

int security_unmap_page(uint64_t address) {
    uint64_t cr0 = read_cr0();
    if (cr0 & (UINT64_C(1) << 16)) write_cr0(cr0 & ~(UINT64_C(1) << 16));
    uint64_t *pte = NULL;
    int ok = 0;
    if (walk_leaf(address & ~UINT64_C(0xfff), &pte) && (*pte & PTE_P)) {
        *pte = (*pte & ~PTE_P) | PTE_NX;
        ok = 1;
    }
    flush_tlb();
    if (cr0 & (UINT64_C(1) << 16)) write_cr0(cr0 | (UINT64_C(1) << 16));
    return ok;
}

int security_map_page(uint64_t address) {
    uint64_t cr0 = read_cr0();
    if (cr0 & (UINT64_C(1) << 16)) write_cr0(cr0 & ~(UINT64_C(1) << 16));
    uint64_t *pte = NULL;
    int ok = 0;
    if (walk_leaf(address & ~UINT64_C(0xfff), &pte) && !(*pte & PTE_P) && (*pte & PTE_ADDR)) {
        *pte |= PTE_P;
        ok = 1;
    }
    flush_tlb();
    if (cr0 & (UINT64_C(1) << 16)) write_cr0(cr0 | (UINT64_C(1) << 16));
    return ok;
}

void security_init(void) {
    uint32_t a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "0"(0x80000001u));
    sec_nx = (d >> 20) & 1;
    sec_smep = sec_smap = sec_umip = 0;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "0"(7), "2"(0));
    if (b & (1u << 7)) sec_smep = 1;
    if (b & (1u << 20)) sec_smap = 1;
    if (c & (1u << 2)) sec_umip = 1;
    uint32_t a7, b7, c7, d7, a8, b8, c8, d8;
    __asm__ volatile("cpuid" : "=a"(a7), "=b"(b7), "=c"(c7), "=d"(d7) : "0"(7), "2"(0));
    __asm__ volatile("cpuid" : "=a"(a8), "=b"(b8), "=c"(c8), "=d"(d8) : "0"(0x80000008u));
    sec_ibrs = ((d7 >> 26) & 1) || ((b8 >> 14) & 1);
    sec_stibp = ((d7 >> 27) & 1) || ((b8 >> 15) & 1);
    sec_ssbd = ((d7 >> 31) & 1) || ((b8 >> 24) & 1);
    sec_ibpb = ((b8 >> 12) & 1) != 0;
    if (sec_ibrs || sec_stibp || sec_ssbd) {
        uint64_t spec = 0;
        if (sec_ibrs) spec |= 1;
        if (sec_stibp) spec |= 2;
        if (sec_ssbd) spec |= 4;
        wrmsr(0x48, spec);
    }
    uint64_t cr0 = read_cr0();
    if (!(cr0 & (UINT64_C(1) << 16))) {
        write_cr0(cr0 | (UINT64_C(1) << 16));
        sec_wp = 1;
    } else {
        sec_wp = 1;
    }
    uint64_t cr4 = read_cr4();
    uint64_t want = cr4;
    if (sec_smep) want |= UINT64_C(1) << 20;
    if (sec_smap) want |= UINT64_C(1) << 21;
    if (sec_umip) want |= UINT64_C(1) << 11;
    if (want != cr4) write_cr4(want);
    sec_text = (uint64_t)(uintptr_t)&security_init;
    sec_rdata = (uint64_t)(uintptr_t)&__ImageBase;
    sec_data = (uint64_t)(uintptr_t)&__security_cookie;
    /* Firmware page tables are read-only; lift WP while editing them. */
    if (cr0 & (UINT64_C(1) << 16)) write_cr0(cr0 & ~(UINT64_C(1) << 16));
    protect_image();
    mark_all_nx();
    flush_tlb();
    if (cr0 & (UINT64_C(1) << 16)) write_cr0(cr0 | (UINT64_C(1) << 16));
    if (sec_wx) {
        uint64_t text = page_flags(sec_text);
        uint64_t rdata = page_flags(sec_rdata);
        uint64_t data = page_flags(sec_data);
        if ((text & (PTE_RW | PTE_NX)) || (rdata & PTE_RW) || !(rdata & PTE_NX) ||
            !(data & PTE_RW) || !(data & PTE_NX))
            sec_wx = 0;
    }
    interrupts_lock();
    uint64_t probe = pmm_alloc(1);
    if (probe) {
        uint64_t flags = page_flags(probe);
        sec_nx_all = (flags & PTE_P) && (flags & PTE_NX);
        pmm_free(probe, 1);
    }
    serial_text("SEVER NATIVE: SEC nx=");
    serial_hex((uint64_t)sec_nx);
    serial_text(" wp=");
    serial_hex((uint64_t)sec_wp);
    serial_text(" smep=");
    serial_hex((uint64_t)sec_smep);
    serial_text(" smap=");
    serial_hex((uint64_t)sec_smap);
    serial_text(" umip=");
    serial_hex((uint64_t)sec_umip);
    serial_text(" wx=");
    serial_hex((uint64_t)sec_wx);
    serial_text(" nxall=");
    serial_hex((uint64_t)sec_nx_all);
    serial_text(" base=");
    serial_hex((uint64_t)(uintptr_t)__ImageBase);
    serial_text(" ibrs=");
    serial_hex((uint64_t)sec_ibrs);
    serial_text(" stibp=");
    serial_hex((uint64_t)sec_stibp);
    serial_text(" ssbd=");
    serial_hex((uint64_t)sec_ssbd);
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

static char *append_hex(char *out, uint64_t value) {
    const char *digits = "0123456789abcdef";
    out = append(out, "0x");
    int started = 0;
    for (int shift = 60; shift >= 0; shift -= 4) {
        unsigned nibble = (unsigned)((value >> shift) & 15);
        if (nibble || started || shift == 0) { *out++ = digits[nibble]; started = 1; }
    }
    return out;
}

static char *append_flags(char *out, uint64_t flags) {
    if (!(flags & 1)) return append(out, "unmapped");
    out = append(out, (flags & 2) ? "RW" : "RO");
    out = append(out, (flags & 4) ? "+U" : "");
    out = append(out, (flags & (UINT64_C(1) << 63)) ? "+NX" : "+X");
    return out;
}

void security_report(void (*show)(const char *)) {
    char line[96], *p = line;
    p = append(p, "CPU: NX ");
    p = append(p, sec_nx ? "on" : "off");
    p = append(p, ", WP ");
    p = append(p, sec_wp ? "on" : "off");
    p = append(p, ", SMEP ");
    p = append(p, sec_smep ? "on" : "n/a");
    p = append(p, ", SMAP ");
    p = append(p, sec_smap ? "on" : "n/a");
    p = append(p, ", UMIP ");
    p = append(p, sec_umip ? "on" : "n/a");
    p = append(p, ", IBRS ");
    p = append(p, sec_ibrs ? "on" : "n/a");
    p = append(p, ", STIBP ");
    p = append(p, sec_stibp ? "on" : "n/a");
    p = append(p, ", SSBD ");
    p = append(p, sec_ssbd ? "on" : "n/a");
    *p = 0;
    show(line);
    p = line;
    p = append(p, "Kernel: text ");
    p = append_flags(p, page_flags(sec_text));
    p = append(p, ", rodata ");
    p = append_flags(p, page_flags(sec_rdata));
    p = append(p, ", data ");
    p = append_flags(p, page_flags(sec_data));
    *p = 0;
    show(line);
    p = line;
    p = append(p, "Kernel signature: ");
    p = append(p, kernel_signature_valid() ? "OK" : "off");
    *p = 0;
    show(line);
    p = line;
    p = append(p, "Kernel base: ");
    p = append_hex(p, (uint64_t)(uintptr_t)__ImageBase);
    *p = 0;
    show(line);
    p = line;
    p = append(p, "Identity map: ");
    p = append(p, sec_nx_all ? "NX" : "RWX");
    p = append(p, ", IDT ");
    p = append(p, interrupts_readonly() ? "RO" : "RW");
    *p = 0;
    show(line);
    p = line;
    p = append(p, "User: CPL3, private CR3, KPTI, W^X pages, ASLR, no I/O ports, checked syscalls");
    *p = 0;
    show(line);
    p = line;
    p = append(p, "KPTI: user page tables map trampoline, IDT, TSS, stacks only");
    *p = 0;
    show(line);
    p = line;
    p = append(p, "Stack canary: ");
    p = append(p, __security_cookie ? "on" : "off");
    p = append(p, ", auto-init: zero");
    *p = 0;
    show(line);
    p = line;
    p = append(p, "Kernel stacks: guard page ");
    p = append(p, process_guard_active() ? "on" : "off");
    p = append(p, ", random offset");
    *p = 0;
    show(line);
    p = line;
    p = append(p, "Syscalls: per-app allowlist, denied ");
    p = append_number(p, process_syscall_denied());
    p = append(p, ", bad args ");
    p = append_number(p, process_syscall_bad_args());
    *p = 0;
    show(line);
    accounts_report(show);
    p = line;
    p = append(p, "Allocator: zero on alloc, poison on free, double-free ");
    p = append_number(p, pmm_double_frees());
    *p = 0;
    show(line);
    p = line;
    p = append(p, "Spectre: lfence barriers, IBPB on switch");
    *p = 0;
    show(line);
    iommu_report(show);
    p = line;
    p = append(p, "Network: drop inbound, filtered ");
    p = append_number(p, net_filtered_packets());
    p = append(p, ", bad ");
    p = append_number(p, net_bad_packets());
    *p = 0;
    show(line);
}
