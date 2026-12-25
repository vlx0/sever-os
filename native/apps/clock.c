#include "../note_ui.h"
#include <stddef.h>

/* ABI 1 enters with the command tail in RCX and an aligned, empty user stack. */
__asm__(".section .text.entry,\"ax\"\n.globl _start\n_start:\n"
        "movq %rcx,%rdi\ncallq clock_main\nud2\n.text\n");

static long request(long op, uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d) {
    register uintptr_t arg3 __asm__("r8") = c, arg4 __asm__("r9") = d;
    __asm__ volatile("int $0x80" : "+a"(op) : "c"(a), "d"(b), "r"(arg3), "r"(arg4) : "memory","cc");
    return op;
}

static unsigned length(const char *s) {
    unsigned n = 0;
    while (s[n]) ++n;
    return n;
}

static char *append(char *p, const char *s) {
    while (*s) *p++ = *s++;
    return p;
}

static char *two(char *p, unsigned value) {
    *p++ = (char)('0' + value / 10 % 10);
    *p++ = (char)('0' + value % 10);
    return p;
}

static char *decimal(char *p, unsigned value) {
    char digits[12];
    unsigned n = 0;
    do { digits[n++] = (char)('0' + value % 10); value /= 10; } while (value);
    while (n) *p++ = digits[--n];
    return p;
}

void clock_main(const char *argument) {
    (void)argument;
    if (request(6, (uintptr_t)"Clock", 5, 280, 150) < 0) {
        request(0, 1, 0, 0, 0);
        __builtin_unreachable();
    }
    for (;;) {
        long now = request(9, 0, 0, 0, 0);
        char line[32];
        char *p = line;
        if (now < 0) {
            p = append(p, "Time unavailable");
        } else {
            unsigned seconds = (unsigned)now;
            p = append(p, "Time  ");
            p = two(p, seconds / 3600); *p++ = ':';
            p = two(p, seconds / 60 % 60); *p++ = ':';
            p = two(p, seconds % 60);
        }
        *p = 0;
        char uptime[32];
        p = append(uptime, "Uptime  ");
        p = decimal(p, (unsigned)request(11, 0, 0, 0, 0));
        p = append(p, " s");
        *p = 0;
        const char *hint = "Esc closes this window";
        request(8, 0, 0, 0, 0);
        request(7, 0, 0, (uintptr_t)line, length(line));
        request(7, 1, 0, (uintptr_t)uptime, length(uptime));
        request(7, 3, 0, (uintptr_t)hint, length(hint));
        long key = request(10, 1, 0, 0, 0);
        if (key == 27) break;
    }
    request(0, 0, 0, 0, 0);
    __builtin_unreachable();
}
