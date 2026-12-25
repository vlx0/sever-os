#ifndef SEVER_PROCESS_H
#define SEVER_PROCESS_H
#include "platform.h"

/* Matches the software saves and the x86-64 interrupt frame in entry.S. */
struct interrupt_frame {
    uint64_t rbx, r11, r10, r9, r8, rdx, rcx, rax;
    uint64_t vector, error, rip, cs, flags, rsp, ss;
};
_Static_assert(offsetof(struct interrupt_frame, vector) == 64, "interrupt frame");

enum { MAX_PROCESSES = 4, PROC_PAGE = 4096, PROC_HEADER = 80, PROC_KSTACK = 8192 };
enum { PROC_KSTACK_PAGES = PROC_KSTACK / PROC_PAGE };
enum { PROC_FREE, PROC_READY, PROC_RUNNING, PROC_BLOCKED, PROC_EXITED };

enum { KPT_MAX = 6 };
struct address_space {
    uint64_t *root, *pdpt, *pd, *pt;
    uint64_t *kpdpt, *kpd[2], *kpt[KPT_MAX];
    uint64_t kpt_region[KPT_MAX];
    unsigned kpt_used;
    uint8_t *code, *stack;
    uintptr_t user_base;
    unsigned pages;
};

struct process {
    int state, pid;
    struct address_space space;
    uint8_t *kstack;
    uintptr_t ksp;
    uint64_t syscalls;
    char name[32], args[96];
    int window, cancelled, exit_status;
    unsigned wake_at, pages;
    struct input_event events[32];
    unsigned ev_head, ev_tail;
};
extern struct process processes[MAX_PROCESSES];

void init_process_entry(void);
void process_init_stack(void);
void run_program(const char *name, const char *arguments, void (*output)(const char *));
void user_call(struct interrupt_frame *frame);
_Noreturn void user_fault(unsigned vector);
int process_key(int key);
int process_cancelled(void);
int is_window_app(const char *name);
int spawn_program(const char *name, const char *arguments);
struct process *current_process(void);
struct process *process_by_pid(int pid);
int process_pop_event(struct process *p, struct input_event *event);
void process_deliver(struct process *p, struct input_event event);
void process_wake(struct process *p);
void process_block(struct process *p);
int run_ready_process(void);
void process_tick(void);
void wake_sleepers(void);
#endif
