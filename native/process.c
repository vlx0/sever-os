#include "process.h"
#include "install.h"

enum { PAGE = PROC_PAGE, HEADER = PROC_HEADER };
#define FRAME_MASK UINT64_C(0x000ffffffffff000)
#define NO_EXEC (UINT64_C(1) << 63)
/* Firmware initially maps RAM at its physical address on this x64 profile.
   Page tables and program pages come from the physical page allocator. */
static struct address_space console_space;
static uint8_t image[HEADER + PAGE];
static uint8_t entry_stack[16384] __attribute__((aligned(4096)));
enum { CONSOLE_KSTACK = 16384, CONSOLE_KSTACK_PAGES = CONSOLE_KSTACK / PAGE };
enum { SYS_EXIT, SYS_PRINT, SYS_NOTE_SAVE, SYS_NOTE_LOAD, SYS_NOTE_SHOW, SYS_NOTE_EVENT,
       SYS_WINDOW_OPEN, SYS_WINDOW_LINE, SYS_WINDOW_CLEAR, SYS_CLOCK, SYS_WAIT, SYS_UPTIME,
       SYS_COUNT };
#define SYS_ALLOW(op) (UINT64_C(1) << (op))
static uint8_t *console_kstack;
static uint64_t console_syscalls;
static uint32_t syscall_denied, syscall_bad_args;
static int same_app(const char *base, const char *target);
static uint64_t app_syscalls(const char *name, int window);

struct process processes[MAX_PROCESSES];

struct task_state {
    uint32_t reserved;
    uint64_t rsp[3], reserved2, ist[7], reserved3;
    uint16_t reserved4, iomap;
} __attribute__((packed));
_Static_assert(sizeof(struct task_state) == 104, "x64 TSS");
static struct task_state tss;
extern uint64_t tss_descriptor[2];
extern int enter_program(uintptr_t root_frame, uintptr_t ip, uintptr_t sp, uintptr_t args);
extern _Noreturn void leave_program(int status);
extern void switch_stack(uintptr_t *save, uintptr_t restore);
extern void process_start(void);
extern uint64_t trampoline_kernel_cr3, trampoline_user_cr3, trampoline_console_rsp;
extern char trampoline_code_start[], trampoline_code_end[];
extern char trampoline_data_start[], trampoline_data_end[];
extern char gdt[], gdt_end[];
extern char __ImageBase[];
static int supported;
static volatile int active, cancelled, interactive;
static void (*print_line)(const char *);
static uintptr_t console_root;
static uintptr_t desktop_ksp;
static struct process *current;
static int next_pid = 1;
static unsigned rr_index;

static uintptr_t current_root(void) {
    uintptr_t root_frame;
    __asm__ volatile("mov %%cr3,%0" : "=r"(root_frame));
    return root_frame;
}

static void load_cr3(uintptr_t root_frame) {
    __asm__ volatile("mov %0,%%cr3" : : "r"(root_frame) : "memory");
}

static void set_console_stack(void) {
    uintptr_t top = console_kstack ? (uintptr_t)(console_kstack + CONSOLE_KSTACK)
                                   : (uintptr_t)(entry_stack + sizeof(entry_stack));
    tss.rsp[0] = top - (uintptr_t)(security_random() & 0xf0);
    trampoline_console_rsp = top;
}

static void randomize_stack_top(void) {
    uintptr_t top = current ? (uintptr_t)(current->kstack + PROC_KSTACK)
                            : (console_kstack ? (uintptr_t)(console_kstack + CONSOLE_KSTACK)
                                              : (uintptr_t)(entry_stack + sizeof(entry_stack)));
    tss.rsp[0] = top - (uintptr_t)(security_random() & 0xf0);
}

void process_init_stack(void) {
    uint8_t *base = (uint8_t *)(uintptr_t)pmm_alloc(CONSOLE_KSTACK_PAGES + 1);
    if (!base) return;
    if (!security_unmap_page((uintptr_t)base)) {
        pmm_free((uintptr_t)base, CONSOLE_KSTACK_PAGES + 1);
        return;
    }
    console_kstack = base + PAGE;
    set_console_stack();
}

int process_guard_active(void) { return console_kstack != NULL; }
uint32_t process_syscall_denied(void) { return syscall_denied; }
uint32_t process_syscall_bad_args(void) { return syscall_bad_args; }

void init_process_entry(void) {
    console_root = current_root();
    trampoline_kernel_cr3 = console_root;
    uintptr_t base = (uintptr_t)&tss;
    tss.rsp[0] = (uintptr_t)(entry_stack + sizeof(entry_stack));
    tss.iomap = sizeof(tss); /* Outside the segment: user I/O is forbidden. */
    tss_descriptor[0] = (sizeof(tss)-1) | ((base & 0xffffff) << 16) |
                        (UINT64_C(0x89) << 40) | (((base >> 24) & 255) << 56);
    tss_descriptor[1] = base >> 32;
    __asm__ volatile("ltr %w0" : : "r"(40) : "memory");
    console_syscalls = app_syscalls("", 0);
    uint64_t cr4;
    __asm__ volatile("mov %%cr4,%0" : "=r"(cr4));
    if (cr4 & (1u << 12)) return; /* This loader implements four paging levels. */
    uint32_t a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "0"(0x80000000u));
    if (a < 0x80000001u) return;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "0"(0x80000001u));
    if (!(d & (1u << 20))) return;
    /* NX is required. ABI 1 uses only its IDT gate for system calls. */
    __asm__ volatile("rdmsr" : "=a"(a), "=d"(d) : "c"(0xc0000080u));
    __asm__ volatile("wrmsr" : : "a"((a | (1u << 11)) & ~1u), "d"(d), "c"(0xc0000080u) : "memory");
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "0"(1));
    if (d & (1u << 11))
        __asm__ volatile("wrmsr" : : "a"(0), "d"(0), "c"(0x174) : "memory");
    supported = 1;
}

static void free_space(struct address_space *s) {
    if (s->root) pmm_free((uintptr_t)s->root, 1);
    if (s->pdpt) pmm_free((uintptr_t)s->pdpt, 1);
    if (s->pd) pmm_free((uintptr_t)s->pd, 1);
    if (s->pt) pmm_free((uintptr_t)s->pt, 1);
    if (s->code) pmm_free((uintptr_t)s->code, 1);
    if (s->stack) pmm_free((uintptr_t)s->stack, 1);
    if (s->kpdpt) pmm_free((uintptr_t)s->kpdpt, 1);
    if (s->kpd[0]) pmm_free((uintptr_t)s->kpd[0], 1);
    if (s->kpd[1]) pmm_free((uintptr_t)s->kpd[1], 1);
    for (unsigned i = 0; i < KPT_MAX; ++i)
        if (s->kpt[i]) pmm_free((uintptr_t)s->kpt[i], 1);
    s->root = s->pdpt = s->pd = s->pt = NULL;
    s->kpdpt = NULL;
    s->kpd[0] = s->kpd[1] = NULL;
    for (unsigned i = 0; i < KPT_MAX; ++i) s->kpt[i] = NULL;
    s->kpt_used = 0;
    s->code = s->stack = NULL;
    s->user_base = 0;
    s->pages = 0;
}

static int alloc_space(struct address_space *s) {
    s->root = (void *)(uintptr_t)pmm_alloc(1);
    s->pdpt = (void *)(uintptr_t)pmm_alloc(1);
    s->pd = (void *)(uintptr_t)pmm_alloc(1);
    s->pt = (void *)(uintptr_t)pmm_alloc(1);
    s->code = (void *)(uintptr_t)pmm_alloc(1);
    s->stack = (void *)(uintptr_t)pmm_alloc(1);
    s->kpdpt = (void *)(uintptr_t)pmm_alloc(1);
    s->kpd[0] = (void *)(uintptr_t)pmm_alloc(1);
    s->kpd[1] = NULL;
    s->kpt_used = 0;
    for (unsigned i = 0; i < KPT_MAX; ++i) s->kpt[i] = (void *)(uintptr_t)pmm_alloc(1);
    s->user_base = 0;
    s->pages = 8 + KPT_MAX;
    if (!s->root || !s->pdpt || !s->pd || !s->pt || !s->code || !s->stack ||
        !s->kpdpt || !s->kpd[0]) {
        free_space(s);
        return 0;
    }
    for (unsigned i = 0; i < KPT_MAX; ++i)
        if (!s->kpt[i]) { free_space(s); return 0; }
    return 1;
}

/* Map one supervisor page into the low identity region of a user address
   space. Only the KPTI trampoline, IDT, GDT, TSS and kernel stacks are mapped. */
static int kmap_page(struct address_space *s, uint64_t address, uint64_t flags) {
    address &= ~UINT64_C(0xfff);
    unsigned i3 = (unsigned)((address >> 30) & 511);
    if (i3 > 1) return 0;
    if (!s->kpd[i3]) {
        s->kpd[i3] = (void *)(uintptr_t)pmm_alloc(1);
        if (!s->kpd[i3]) return 0;
        ++s->pages;
        s->kpdpt[i3] = (uintptr_t)s->kpd[i3] | 3;
    }
    uint64_t region = address >> 21;
    uint64_t *pt = NULL;
    for (unsigned i = 0; i < s->kpt_used; ++i)
        if (s->kpt_region[i] == region) { pt = s->kpt[i]; break; }
    if (!pt) {
        if (s->kpt_used >= KPT_MAX) return 0;
        pt = s->kpt[s->kpt_used];
        s->kpt_region[s->kpt_used] = region;
        ++s->kpt_used;
        s->kpd[i3][(address >> 21) & 511] = (uintptr_t)pt | 3;
    }
    pt[(address >> 12) & 511] = address | flags;
    return 1;
}

static int map_kernel(struct address_space *s, uint8_t *kstack, unsigned kstack_pages) {
    for (uint64_t page = (uintptr_t)trampoline_code_start & ~UINT64_C(0xfff);
         page < (uintptr_t)trampoline_code_end; page += PAGE)
        if (!kmap_page(s, page, 1)) return 0;
    for (uint64_t page = (uintptr_t)trampoline_data_start & ~UINT64_C(0xfff);
         page < (uintptr_t)trampoline_data_end; page += PAGE)
        if (!kmap_page(s, page, 3 | NO_EXEC)) return 0;
    for (uint64_t page = (uintptr_t)gdt & ~UINT64_C(0xfff);
         page < (uintptr_t)gdt_end; page += PAGE)
        if (!kmap_page(s, page, 3 | NO_EXEC)) return 0;
    for (uint64_t page = (uintptr_t)&tss & ~UINT64_C(0xfff);
         page < (uintptr_t)&tss + sizeof(tss); page += PAGE)
        if (!kmap_page(s, page, 3 | NO_EXEC)) return 0;
    if (!kmap_page(s, interrupts_idt(), 3 | NO_EXEC)) return 0;
    if (!kstack) {
        for (uint64_t page = (uintptr_t)entry_stack & ~UINT64_C(0xfff);
             page < (uintptr_t)entry_stack + sizeof(entry_stack); page += PAGE)
            if (!kmap_page(s, page, 3 | NO_EXEC)) return 0;
    }
    for (unsigned i = 0; i < kstack_pages; ++i)
        if (!kmap_page(s, (uintptr_t)kstack + (uint64_t)i * PAGE, 3 | NO_EXEC)) return 0;
    return 1;
}

static int map_space(struct address_space *s, uint8_t *kstack, unsigned kstack_pages) {
    const uint64_t *kernel_root = (const void *)(console_root & FRAME_MASK);
    unsigned first = 128 + (unsigned)(security_random() % 128);
    unsigned slot = 256;
    for (unsigned i = 0; i < 128; ++i) {
        unsigned candidate = 128 + ((first - 128 + i) % 128);
        if (!(kernel_root[candidate] & 1)) { slot = candidate; break; }
    }
    if (slot == 256) return 0;
    s->user_base = (uintptr_t)slot << 39;
    s->root[slot] = (uintptr_t)s->pdpt | 7;
    s->pdpt[0] = (uintptr_t)s->pd | 7;
    s->pd[0] = (uintptr_t)s->pt | 7;
    s->pt[0] = (uintptr_t)s->code | 5;             /* user, read-only, executable */
    s->pt[2] = (uintptr_t)s->stack | 7 | NO_EXEC;  /* guard page below the stack */
    s->root[0] = (uintptr_t)s->kpdpt | 3;
    s->kpdpt[0] = (uintptr_t)s->kpd[0] | 3;
    return map_kernel(s, kstack, kstack_pages);
}

static void free_process_memory(struct process *p) {
    free_space(&p->space);
    if (p->kstack) {
        security_map_page((uintptr_t)p->kstack - PAGE);
        pmm_free((uintptr_t)p->kstack - PAGE, PROC_KSTACK_PAGES + 1);
    }
    p->kstack = NULL;
    p->pages = 0;
}

static uint32_t read32(const uint8_t *p) {
    return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

int valid_app(const uint8_t *image, unsigned size) {
    const char magic[] = "SEVERAPP";
    if (size <= HEADER || size > HEADER + PAGE) return 0;
    for (unsigned i = 0; i < 8; ++i) if (image[i] != magic[i]) return 0;
    if (read32(image + 8) != 1 || read32(image + 12) != size - HEADER) return 0;
    /* The Ed25519 signature covers the 16-byte header and the code. */
    return ed25519_verify2(image + 16, image, 16, image + HEADER, size - HEADER, sever_app_key);
}

static enum cd_result load_app(const char *name, uint8_t *out, unsigned capacity, unsigned *size) {
    /* Built-in desktop tools always use the boot medium. Installed programs
       have their own namespace, even when a disc has a file of the same name. */
    const char *prefix = "/apps/";
    unsigned pos = 0;
    while (prefix[pos] && name[pos] == prefix[pos]) ++pos;
    return !prefix[pos] ? installed_load(name+pos, out, size) :
                          cd_load(name, out, capacity, size);
}

void run_program(const char *name, const char *arguments, void (*output)(const char *)) {
    if (!*name) { output("Usage: run FILE.APP"); return; }
    if (!supported) { output("User mode unavailable on this CPU."); return; }
    unsigned size = 0;
    enum cd_result result = load_app(name, image, sizeof(image), &size);
    if (result != CD_OK || !valid_app(image, size)) {
        if (result == CD_MISSING) output("Program not found.");
        else if (result == CD_ERROR) output("Cannot read program.");
        else output("Invalid program image.");
        serial_text(result == CD_MISSING ? "APP MISSING\r\n" : "APP REJECTED\r\n");
        return;
    }
    if (!alloc_space(&console_space)) { output("Not enough memory."); return; }
    if (!map_space(&console_space, console_kstack, console_kstack ? CONSOLE_KSTACK_PAGES : 0)) {
        free_space(&console_space);
        output("No free user address range.");
        return;
    }
    for (unsigned i = 0; i < size - HEADER; ++i) console_space.code[i] = image[HEADER+i];
    for (unsigned i = 0; arguments[i] && i < 95; ++i) console_space.stack[i] = (uint8_t)arguments[i];
    print_line = output;
    cancelled = 0;
    interactive = 0;
    active = 1;
    serial_text("SEVER NATIVE: APP ENTER\r\n");
    console_syscalls = app_syscalls(name, 0);
    set_console_stack();
    uintptr_t stack_top = console_space.user_base + 3*PAGE - (uintptr_t)(security_random() % 16) * 16;
    int status = enter_program((uintptr_t)console_space.root, console_space.user_base,
                               stack_top, console_space.user_base + 2*PAGE);
    free_space(&console_space);
    interactive = 0;
    print_line = NULL;
    if (status < 0) output(status == -257 ? "Program cancelled." : "Program stopped on a CPU exception.");
    else if (status) {
        char buf[21];
        output("Program exit code:");
        output(decimal((unsigned)status, buf));
    }
    serial_text("SEVER NATIVE: APP RETURN status=");
    serial_hex((uint64_t)(int64_t)status);
    serial_text(current_root() == console_root ? " root=restored\r\n" : " root=mismatch\r\n");
}

static int same_app(const char *base, const char *target) {
    unsigned i = 0;
    for (; target[i]; ++i) {
        char c = base[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c + 'a' - 'A');
        if (c != target[i]) return 0;
    }
    return base[i] == 0;
}

static uint64_t app_syscalls(const char *name, int window) {
    const char *prefix = "/apps/";
    unsigned pos = 0;
    while (prefix[pos] && name[pos] == prefix[pos]) ++pos;
    const char *base = name + pos;
    if (!window)
        return SYS_ALLOW(SYS_EXIT) | SYS_ALLOW(SYS_PRINT) | SYS_ALLOW(SYS_NOTE_SAVE) |
               SYS_ALLOW(SYS_NOTE_LOAD) | SYS_ALLOW(SYS_CLOCK) | SYS_ALLOW(SYS_UPTIME);
    if (same_app(base, "edit.app"))
        return SYS_ALLOW(SYS_EXIT) | SYS_ALLOW(SYS_PRINT) | SYS_ALLOW(SYS_NOTE_SAVE) |
               SYS_ALLOW(SYS_NOTE_LOAD) | SYS_ALLOW(SYS_NOTE_SHOW) | SYS_ALLOW(SYS_NOTE_EVENT);
    return SYS_ALLOW(SYS_EXIT) | SYS_ALLOW(SYS_PRINT) | SYS_ALLOW(SYS_WINDOW_OPEN) |
           SYS_ALLOW(SYS_WINDOW_LINE) | SYS_ALLOW(SYS_WINDOW_CLEAR) | SYS_ALLOW(SYS_CLOCK) |
           SYS_ALLOW(SYS_WAIT) | SYS_ALLOW(SYS_UPTIME);
}

int is_window_app(const char *name) {
    const char *prefix = "/apps/";
    unsigned pos = 0;
    while (prefix[pos] && name[pos] == prefix[pos]) ++pos;
    const char *base = name + pos;
    return same_app(base, "edit.app") || same_app(base, "clock.app");
}

int spawn_program(const char *name, const char *arguments) {
    if (!*name) return -1;
    if (!supported) return -1;
    struct process *p = NULL;
    for (int i = 0; i < MAX_PROCESSES; ++i)
        if (processes[i].state == PROC_FREE) { p = &processes[i]; break; }
    if (!p) return -2;
    unsigned size = 0;
    enum cd_result result = load_app(name, image, sizeof(image), &size);
    if (result != CD_OK || !valid_app(image, size)) {
        if (result == CD_MISSING) return -3;
        if (result == CD_ERROR) return -4;
        return -5;
    }
    if (!alloc_space(&p->space)) return -7;
    uint8_t *kbase = (uint8_t *)(uintptr_t)pmm_alloc(PROC_KSTACK_PAGES + 1);
    if (!kbase) { free_space(&p->space); return -7; }
    if (!security_unmap_page((uintptr_t)kbase)) {
        pmm_free((uintptr_t)kbase, PROC_KSTACK_PAGES + 1);
        free_space(&p->space);
        return -7;
    }
    p->kstack = kbase + PAGE;
    p->pages = p->space.pages + PROC_KSTACK_PAGES + 1;
    if (!map_space(&p->space, p->kstack, PROC_KSTACK_PAGES)) { free_process_memory(p); return -6; }
    for (unsigned i = 0; i < size - HEADER; ++i) p->space.code[i] = image[HEADER+i];
    for (unsigned i = 0; arguments[i] && i < 95; ++i) p->space.stack[i] = (uint8_t)arguments[i];
    unsigned n = 0;
    while (name[n] && n < sizeof(p->name)-1) { p->name[n] = name[n]; ++n; }
    p->name[n] = 0;
    n = 0;
    while (arguments[n] && n < sizeof(p->args)-1) { p->args[n] = arguments[n]; ++n; }
    p->args[n] = 0;
    p->syscalls = app_syscalls(name, 1);
    p->pid = next_pid++;
    p->state = PROC_READY;
    p->cancelled = 0;
    p->exit_status = 0;
    p->window = 0;
    p->wake_at = 0;
    p->ev_head = p->ev_tail = 0;
    uintptr_t *sp = (uintptr_t *)(p->kstack + PROC_KSTACK);
    *--sp = (uintptr_t)process_start;
    *--sp = 0;
    *--sp = 0;
    *--sp = (uintptr_t)(p->space.user_base + 2*PAGE);
    *--sp = (uintptr_t)p->space.user_base;
    *--sp = 0;
    *--sp = 0;
    *--sp = 0;
    *--sp = 0;
    p->ksp = (uintptr_t)sp;
    serial_text("SEVER NATIVE: APP ENTER\r\n");
    return p->pid;
}

struct process *current_process(void) { return current; }

struct process *process_by_pid(int pid) {
    for (int i = 0; i < MAX_PROCESSES; ++i)
        if (processes[i].state != PROC_FREE && processes[i].pid == pid) return &processes[i];
    return NULL;
}

int process_pop_event(struct process *p, struct input_event *event) {
    if (p->ev_head == p->ev_tail) return 0;
    *event = p->events[p->ev_tail];
    p->ev_tail = (p->ev_tail + 1) % 32;
    return 1;
}

void process_deliver(struct process *p, struct input_event event) {
    unsigned next = (p->ev_head + 1) % 32;
    if (next != p->ev_tail) {
        p->events[p->ev_head] = event;
        p->ev_head = next;
    }
    if (p->state == PROC_BLOCKED) { p->state = PROC_READY; p->wake_at = 0; }
}

void process_wake(struct process *p) {
    if (p->state == PROC_BLOCKED) { p->state = PROC_READY; p->wake_at = 0; }
}

void process_block(struct process *p) {
    p->state = PROC_BLOCKED;
    __asm__ volatile("cli" ::: "memory");
    load_cr3(console_root);
    switch_stack(&p->ksp, desktop_ksp);
    p->state = PROC_RUNNING;
}

void wake_sleepers(void) {
    unsigned now = (unsigned)uptime_seconds();
    for (int i = 0; i < MAX_PROCESSES; ++i) {
        struct process *p = &processes[i];
        if (p->state == PROC_BLOCKED && p->wake_at && now >= p->wake_at) {
            p->wake_at = 0;
            p->state = PROC_READY;
        }
    }
}

int run_ready_process(void) {
    struct process *p = NULL;
    for (unsigned i = 0; i < MAX_PROCESSES; ++i) {
        unsigned idx = (rr_index + i) % MAX_PROCESSES;
        if (processes[idx].state == PROC_READY) {
            p = &processes[idx];
            rr_index = (idx + 1) % MAX_PROCESSES;
            break;
        }
    }
    if (!p) return 0;
    p->state = PROC_RUNNING;
    current = p;
    __asm__ volatile("cli" ::: "memory");
    __asm__ volatile("movw $0x23,%%ax\n\tmovw %%ax,%%ds\n\tmovw %%ax,%%es" ::: "rax", "memory");
    load_cr3(console_root);
    trampoline_user_cr3 = (uintptr_t)p->space.root;
    security_ibpb();
    tss.rsp[0] = (uintptr_t)(p->kstack + PROC_KSTACK) - (uintptr_t)(security_random() & 0xf0);
    switch_stack(&desktop_ksp, p->ksp);
    set_console_stack();
    current = NULL;
    if (p->state == PROC_EXITED) {
        free_process_memory(p);
        p->state = PROC_FREE;
        p->pid = 0;
        p->window = 0;
        p->cancelled = 0;
        p->ev_head = p->ev_tail = 0;
        p->wake_at = 0;
    }
    return 1;
}

void process_tick(void) {
    if (!current || current->state != PROC_RUNNING) return;
    current->state = PROC_READY;
    __asm__ volatile("cli" ::: "memory");
    load_cr3(console_root);
    switch_stack(&current->ksp, desktop_ksp);
    current->state = PROC_RUNNING;
}

static _Noreturn void finish_process(int status) {
    struct process *p = current;
    p->exit_status = status;
    p->state = PROC_EXITED;
    window_close(p);
    serial_text("SEVER NATIVE: APP RETURN status=");
    serial_hex((uint64_t)(int64_t)status);
    serial_text(" root=restored\r\n");
    __asm__ volatile("cli" ::: "memory");
    load_cr3(console_root);
    switch_stack(&p->ksp, desktop_ksp);
    for (;;) __asm__ volatile("hlt");
}

int process_key(int key) {
    if (active) {
        if (key == KEY_ABORT) cancelled = 1;
        if (interactive) return 0; /* Wake a blocked input call, including on forced close. */
        if (key == 27) cancelled = 1;
        return 1;
    }
    return 0;
}

int process_cancelled(void) {
    if (current) return current->cancelled;
    return cancelled;
}

_Noreturn void user_fault(unsigned vector) {
    if (current) {
        serial_text("SEVER NATIVE: APP STOP vector="); serial_hex(vector); serial_text("\r\n");
        finish_process(-1 - (int)vector);
    }
    active = 0;
    serial_text("SEVER NATIVE: APP STOP vector="); serial_hex(vector); serial_text("\r\n");
    leave_program(-1 - (int)vector);
}

static uint8_t *stack_buffer_from(uintptr_t base, uint8_t *stack_page, uint64_t address, uint64_t length) {
    uint64_t offset = address - (base + 2*PAGE);
    if (offset >= PAGE || length > PAGE - offset) return NULL;
    spectre_barrier();
    return stack_page + offset;
}

static uint8_t *stack_buffer(uint64_t address, uint64_t length) {
    uintptr_t base = current ? current->space.user_base : console_space.user_base;
    uint8_t *buffer = current ? current->space.stack : console_space.stack;
    return stack_buffer_from(base, buffer, address, length);
}

static int on_kernel_stack(const void *address, size_t size) {
    uintptr_t sp;
    __asm__ volatile("mov %%rsp,%0" : "=r"(sp));
    uintptr_t start = (uintptr_t)address;
    return size <= 65536 && start >= sp && start - sp <= 65536 - size;
}

static int copy_from(uintptr_t base, const uint8_t *code_page, const uint8_t *stack_page,
                     uint64_t address, uint64_t length, char *text, unsigned capacity, int multiline) {
    if (length >= capacity || !on_kernel_stack(text, capacity)) return 0;
    uintptr_t offset = address - base;
    const uint8_t *src;
    if (offset < PAGE) src = code_page;
    else if (offset >= 2*PAGE && offset < 3*PAGE) { offset -= 2*PAGE; src = stack_page; }
    else return 0;
    if (length > PAGE-offset) return 0;
    spectre_barrier();
    for (unsigned i = 0; i < length; ++i) {
        uint8_t ch = src[offset+i];
        if ((ch < 32 || ch > 126) && !(multiline && ch == '\n')) return 0;
        text[i] = (char)ch;
    }
    text[length] = 0;
    return 1;
}

static int copy_text(uint64_t address, uint64_t length, char *text, unsigned capacity, int multiline) {
    uintptr_t base = current ? current->space.user_base : console_space.user_base;
    const uint8_t *code_page = current ? current->space.code : console_space.code;
    const uint8_t *stack_page = current ? current->space.stack : console_space.stack;
    return copy_from(base, code_page, stack_page, address, length, text, capacity, multiline);
}

void process_selftest(void (*show)(const char *)) {
    static uint8_t code[PAGE], stack[PAGE];
    static char outside[96];
    for (unsigned i = 0; i < PAGE; ++i) {
        code[i] = (uint8_t)('A' + i % 26);
        stack[i] = (uint8_t)('a' + i % 26);
    }
    uintptr_t base = (uintptr_t)0x0000100000000000ull;
    unsigned passed = 0, failed = 0;
    char text[96];
    for (unsigned i = 0; i < 512; ++i) {
        uint64_t address = security_random();
        uint64_t length = security_random() % 200;
        if (!copy_from(base, code, stack, address, length, text, sizeof(text), 0)) ++passed; else ++failed;
        if (!stack_buffer_from(base, stack, address, length)) ++passed; else ++failed;
    }
    if (copy_from(base, code, stack, base, 8, text, sizeof(text), 0) && text[0] == 'A') ++passed; else ++failed;
    if (copy_from(base, code, stack, base + 2*PAGE, 8, text, sizeof(text), 0) && text[0] == 'a') ++passed; else ++failed;
    if (!copy_from(base, code, stack, base + PAGE, 1, text, sizeof(text), 0)) ++passed; else ++failed;
    if (!copy_from(base, code, stack, base + 3*PAGE, 1, text, sizeof(text), 0)) ++passed; else ++failed;
    if (!copy_from(base, code, stack, base, PAGE + 1, text, sizeof(text), 0)) ++passed; else ++failed;
    if (!copy_from(base, code, stack, base - 1, 1, text, sizeof(text), 0)) ++passed; else ++failed;
    if (!copy_from(base, code, stack, base, 8, text, 8, 0)) ++passed; else ++failed;
    if (!copy_from(base, code, stack, base, 8, outside, sizeof(outside), 0)) ++passed; else ++failed;
    if (stack_buffer_from(base, stack, base + 2*PAGE, PAGE) &&
        !stack_buffer_from(base, stack, base + 2*PAGE, PAGE + 1)) ++passed; else ++failed;
    if (!stack_buffer_from(base, stack, base + PAGE, 1)) ++passed; else ++failed;
    show(failed ? "Systest: FAIL" : "Systest: OK");
    serial_text("SEVER NATIVE: SYSTEST passed=");
    serial_hex(passed);
    serial_text(" failed=");
    serial_hex(failed);
    serial_text("\r\n");
}

static int root_has(const uint64_t *root, uint64_t address, uint64_t *flags) {
    uint64_t e = root[(address >> 39) & 511];
    if (!(e & 1)) return 0;
    const uint64_t *pdpt = (const void *)(uintptr_t)(e & FRAME_MASK);
    e = pdpt[(address >> 30) & 511];
    if (!(e & 1)) return 0;
    const uint64_t *pd = (const void *)(uintptr_t)(e & FRAME_MASK);
    e = pd[(address >> 21) & 511];
    if (!(e & 1)) return 0;
    const uint64_t *pt = (const void *)(uintptr_t)(e & FRAME_MASK);
    e = pt[(address >> 12) & 511];
    if (flags) *flags = e;
    return (e & 1) != 0;
}

void process_kpti_selftest(void (*show)(const char *)) {
    unsigned passed = 0, failed = 0;
    struct address_space space;
    for (unsigned i = 0; i < sizeof(space); ++i) ((uint8_t *)&space)[i] = 0;
    if (!alloc_space(&space) || !map_space(&space, NULL, 0)) {
        free_space(&space);
        show("KPTI: FAIL");
        return;
    }
    uint64_t flags = 0;
    if (!root_has(space.root, (uint64_t)(uintptr_t)__ImageBase, &flags)) ++passed; else ++failed;
    if (!root_has(space.root, (uint64_t)(uintptr_t)&run_program, &flags)) ++passed; else ++failed;
    if (root_has(space.root, (uint64_t)(uintptr_t)trampoline_code_start, &flags) && !(flags & 4)) ++passed; else ++failed;
    if (root_has(space.root, (uint64_t)(uintptr_t)&trampoline_kernel_cr3, &flags) &&
        !(flags & 4) && (flags & 2)) ++passed; else ++failed;
    if (root_has(space.root, interrupts_idt(), &flags) && !(flags & 4)) ++passed; else ++failed;
    if (root_has(space.root, (uint64_t)(uintptr_t)&tss, &flags) && !(flags & 4)) ++passed; else ++failed;
    if (root_has(space.root, (uint64_t)(uintptr_t)gdt, &flags) && !(flags & 4)) ++passed; else ++failed;
    if (root_has(space.root, space.user_base, &flags) && (flags & 4) && !(flags & 2)) ++passed; else ++failed;
    if (root_has(space.root, space.user_base + 2*PAGE, &flags) && (flags & 4) && (flags & NO_EXEC)) ++passed; else ++failed;
    if (!root_has(space.root, space.user_base + PAGE, &flags)) ++passed; else ++failed;
    free_space(&space);
    show(failed ? "KPTI: FAIL" : "KPTI: OK");
    serial_text("SEVER NATIVE: KPTI passed=");
    serial_hex(passed);
    serial_text(" failed=");
    serial_hex(failed);
    serial_text("\r\n");
}

static int user_range(uint64_t address, uint64_t length) {
    uintptr_t base = current ? current->space.user_base : console_space.user_base;
    uint64_t offset = address - base;
    if (offset < PAGE) return length <= PAGE - offset;
    if (offset >= 2*PAGE && offset < 3*PAGE) return length <= 3*PAGE - offset;
    return 0;
}

/* seccomp-style argument filter: every allowed operation also has to pass
   its own bounds before the handler runs. */
static int syscall_args_ok(uint64_t operation, const struct interrupt_frame *f) {
    switch (operation) {
    case SYS_EXIT:
    case SYS_NOTE_EVENT:
    case SYS_WINDOW_CLEAR:
    case SYS_CLOCK:
    case SYS_UPTIME:
        return 1;
    case SYS_PRINT:
        return f->rdx <= 95 && user_range(f->rcx, f->rdx);
    case SYS_NOTE_SAVE:
        return f->rdx > 0 && f->rdx < 32 && user_range(f->rcx, f->rdx) &&
               f->r9 <= NOTE_BYTES && user_range(f->r8, f->r9);
    case SYS_NOTE_LOAD:
        return f->rdx > 0 && f->rdx < 32 && user_range(f->rcx, f->rdx) &&
               f->r9 >= NOTE_BYTES + 1 && user_range(f->r8, NOTE_BYTES + 1);
    case SYS_NOTE_SHOW:
        return user_range(f->rcx, sizeof(struct note_page));
    case SYS_WINDOW_OPEN:
        return f->rdx > 0 && f->rdx < 32 && user_range(f->rcx, f->rdx) &&
               f->r8 >= 120 && f->r8 <= 512 && f->r9 >= 80 && f->r9 <= 400;
    case SYS_WINDOW_LINE:
        return f->r9 < 64 && user_range(f->r8, f->r9) && f->rcx < 12 && f->rdx < 48;
    case SYS_WAIT:
        return f->rcx <= 60;
    default:
        return 0;
    }
}

void user_call(struct interrupt_frame *f) {
    struct process *p = current;
    randomize_stack_top();
    if (!f->rax) {
        if (p) {
            serial_text("SEVER NATIVE: APP EXIT cpl="); serial_hex(f->cs & 3);
            serial_text(trampoline_user_cr3 == (uintptr_t)p->space.root && trampoline_user_cr3 != console_root
                        ? " root=private\r\n" : " root=mismatch\r\n");
            finish_process((uint8_t)f->rcx);
        }
        active = 0;
        serial_text("SEVER NATIVE: APP EXIT cpl="); serial_hex(f->cs & 3);
        serial_text(trampoline_user_cr3 == (uintptr_t)console_space.root && trampoline_user_cr3 != console_root
                    ? " root=private\r\n" : " root=mismatch\r\n");
        leave_program((uint8_t)f->rcx);
    }
    uint64_t operation = f->rax;
    f->rax = UINT64_MAX;
    uint64_t allowed = p ? p->syscalls : console_syscalls;
    if (operation >= SYS_COUNT || !(allowed & SYS_ALLOW(operation))) {
        ++syscall_denied;
        serial_text("SEVER NATIVE: SYSCALL DENIED op=");
        serial_hex(operation);
        serial_text("\r\n");
        return;
    }
    if (!syscall_args_ok(operation, f)) {
        ++syscall_bad_args;
        serial_text("SEVER NATIVE: SYSCALL BADARGS op=");
        serial_hex(operation);
        serial_text("\r\n");
        return;
    }
    if (operation == 2 || operation == 3) {
        char name[32], content[NOTE_BYTES+1];
        if (!f->rdx || !copy_text(f->rcx, f->rdx, name, sizeof(name), 0)) return;
        if (operation == 3) {
            uint8_t *destination = stack_buffer(f->r8, NOTE_BYTES+1);
            if (!destination || f->r9 < NOTE_BYTES+1) return;
            __asm__ volatile("sti" ::: "memory");
            int size = home_load(name, content);
            __asm__ volatile("cli" ::: "memory");
            if (size >= 0)
                for (int i = 0; i <= size; ++i) destination[i] = (uint8_t)content[i];
            f->rax = (uint64_t)(int64_t)size;
            return;
        }
        if (!copy_text(f->r8, f->r9, content, sizeof(content), 1)) return;
        __asm__ volatile("sti" ::: "memory");
        int saved = home_save(name, content, (unsigned)f->r9);
        __asm__ volatile("cli" ::: "memory");
        if (saved) f->rax = 0;
        return;
    }
    if (operation == 4) {
        if (!p) return;
        const uint8_t *source = stack_buffer(f->rcx, sizeof(struct note_page));
        if (!source) return;
        struct note_page page;
        for (unsigned i = 0; i < sizeof(page); ++i) ((uint8_t *)&page)[i] = source[i];
        if (page.length > NOTE_BYTES || page.caret > page.length ||
            page.status > NOTE_INPUT_LOST || page.name[31]) return;
        for (unsigned i = 0; i < page.length; ++i)
            if ((page.text[i] < 32 || page.text[i] > 126) && page.text[i] != '\n') return;
        page.text[page.length] = 0;
        if (show_note_page(&page)) f->rax = 0;
        return;
    }
    if (operation == 5) {
        if (!p) return;
        int key = note_event();
        if (p->cancelled) user_fault(256);
        f->rax = (uint64_t)(int64_t)key;
        return;
    }
    if (operation == 6) {
        if (!p) return;
        char title[32];
        if (!copy_text(f->rcx, f->rdx, title, sizeof(title), 0)) return;
        unsigned w = (unsigned)f->r8, h = (unsigned)f->r9;
        if (w < 120 || w > 512 || h < 80 || h > 400) return;
        if (open_text_window(title, w, h)) f->rax = 0;
        return;
    }
    if (operation == 7) {
        if (!p) return;
        char text[64];
        if (!copy_text(f->r8, f->r9, text, sizeof(text), 0)) return;
        if (text_window_line((unsigned)f->rcx, (unsigned)f->rdx, text)) f->rax = 0;
        return;
    }
    if (operation == 8) {
        if (!p) return;
        if (text_window_clear()) f->rax = 0;
        return;
    }
    if (operation == 9) {
        if (boot_clock_seconds == UINT32_MAX) return;
        f->rax = (boot_clock_seconds + uptime_seconds()) % 86400;
        return;
    }
    if (operation == 10) {
        if (!p) return;
        unsigned seconds = (unsigned)f->rcx;
        if (!seconds) seconds = 1;
        if (seconds > 60) seconds = 60;
        p->wake_at = (unsigned)uptime_seconds() + seconds;
        process_block(p);
        if (p->cancelled) user_fault(256);
        struct input_event event;
        if (process_pop_event(p, &event)) f->rax = (uint64_t)(int64_t)event.key;
        else f->rax = 0;
        return;
    }
    if (operation == 11) {
        f->rax = uptime_seconds();
        return;
    }
    char text[96];
    if (operation != 1 || !f->rdx || !copy_text(f->rcx, f->rdx, text, sizeof(text), 0)) return;
    if (p) {
        console_message(text);
        f->rax = f->rdx;
        return;
    }
    /* The bounded copy is on our entry stack. Allow timer and keyboard IRQs
       while rendering it; the console thread can safely be preempted here. */
    __asm__ volatile("sti" ::: "memory");
    print_line(text);
    __asm__ volatile("cli" ::: "memory");
    f->rax = f->rdx;
}

static const char *process_state(int state) {
    switch (state) {
    case PROC_READY: return "ready";
    case PROC_RUNNING: return "running";
    case PROC_BLOCKED: return "blocked";
    case PROC_EXITED: return "exited";
    default: return "free";
    }
}

void list_processes(void (*show)(const char *)) {
    show("PID  Program        State    Pages");
    unsigned count = 0, pages = 0;
    for (int i = 0; i < MAX_PROCESSES; ++i) {
        struct process *p = &processes[i];
        if (p->state == PROC_FREE) continue;
        ++count;
        pages += p->pages;
        char line[64], number[21];
        char *out = line;
        const char *pid = decimal((uint64_t)p->pid, number);
        unsigned digits = 0;
        while (pid[digits]) ++digits;
        for (unsigned k = digits; k < 3; ++k) *out++ = ' ';
        while (*pid) *out++ = *pid++;
        *out++ = ' '; *out++ = ' ';
        const char *base = p->name;
        for (const char *c = p->name; *c; ++c) if (*c == '/') base = c + 1;
        unsigned n = 0;
        while (base[n] && n < 14) { *out++ = base[n++]; }
        while (n < 14) { *out++ = ' '; ++n; }
        *out++ = ' ';
        const char *state = process_state(p->state);
        n = 0;
        while (state[n] && n < 8) { *out++ = state[n++]; }
        while (n < 8) { *out++ = ' '; ++n; }
        *out++ = ' ';
        const char *page_count = decimal(p->pages, number);
        while (*page_count) *out++ = *page_count++;
        *out = 0;
        show(line);
    }
    serial_text("SEVER NATIVE: PROCS count="); serial_hex(count);
    serial_text(" pages="); serial_hex(pages); serial_text("\r\n");
}
