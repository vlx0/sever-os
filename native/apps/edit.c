#include "../note_ui.h"
#include <stddef.h>

/* ABI 1 enters with the command tail in RCX and an aligned, empty user stack. */
__asm__(".section .text.entry,\"ax\"\n.globl _start\n_start:\n"
        "movq %rcx,%rdi\ncallq edit\nud2\n.text\n");

static long request(long op, uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d) {
    register uintptr_t arg3 __asm__("r8") = c, arg4 __asm__("r9") = d;
    __asm__ volatile("int $0x80" : "+a"(op) : "c"(a), "d"(b), "r"(arg3), "r"(arg4) : "memory","cc");
    return op;
}

static _Noreturn void finish(const char *message, unsigned status) {
    if (message) {
        unsigned n = 0;
        while (message[n]) ++n;
        request(1, (uintptr_t)message, n, 0, 0);
    }
    request(0, status, 0, 0, 0);
    __builtin_unreachable();
}

static unsigned navigate(const struct note_page *p, int key) {
    unsigned previous = 0, start = 0, next = note_next_line(p->text,p->length,0);
    while (next <= p->caret) {
        previous = start; start = next;
        next = note_next_line(p->text,p->length,start);
    }
    if (key == KEY_HOME) return start;
    if (key == KEY_END) return note_line_end(p->text,p->length,start);
    if ((key == KEY_UP && !start) || (key == KEY_DOWN && next > p->length)) return p->caret;
    unsigned target = key == KEY_UP ? previous : next;
    unsigned pos = target + p->caret-start;
    unsigned end = note_line_end(p->text,p->length,target);
    return pos < end ? pos : end;
}

void edit(const char *argument) {
    struct note_page p;
    unsigned n = 0;
    while (argument[n] && n < sizeof(p.name)-1) {
        char c = argument[n];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '-' || c == '_' || c == '.')) finish("Invalid note name.", 1);
        p.name[n++] = c;
    }
    if (!n || argument[n] || (n <= 2 && p.name[0] == '.' && (n == 1 || p.name[1] == '.')))
        finish("Usage: run edit.app FILENAME", 1);
    p.name[n] = 0; p.name[31] = 0;
    long size = request(3, (uintptr_t)p.name, n, (uintptr_t)p.text, sizeof(p.text));
    if (size < 0 && size != HOME_MISSING) finish("Cannot read note from home disk.", 1);
    p.length = size < 0 ? 0 : (unsigned)size;
    p.caret = p.length;
    p.status = size < 0 ? NOTE_NEW : NOTE_SAVED;
    int dirty = 0;
    for (;;) {
        p.text[p.length] = 0;
        if (request(4, (uintptr_t)&p, 0, 0, 0) < 0)
            finish("The editor requires a graphical desktop and an ASCII note.", 1);
        int key = (int)request(5, 0, 0, 0, 0);
        if (key == KEY_SAVE) {
            int closing = p.status == NOTE_CONFIRM;
            if (request(2, (uintptr_t)p.name, n, (uintptr_t)p.text, p.length) < 0) {
                p.status = NOTE_SAVE_FAILED;
                continue;
            }
            dirty = 0;
            p.status = NOTE_SAVED;
            if (closing) break;
        } else if (p.status == NOTE_CONFIRM) {
            if (key == NOTE_DISCARD || key == 'd' || key == 'D') break;
            p.status = NOTE_CHANGED;
        } else if (key == 27) {
            if (!dirty) break;
            p.status = NOTE_CONFIRM;
        } else if (key == KEY_LEFT || key == KEY_RIGHT) {
            if (key == KEY_LEFT && p.caret) --p.caret;
            if (key == KEY_RIGHT && p.caret < p.length) ++p.caret;
        } else if (key == KEY_UP || key == KEY_DOWN || key == KEY_HOME || key == KEY_END) {
            p.caret = navigate(&p, key);
        } else if (key >= NOTE_CLICK && (unsigned)(key-NOTE_CLICK) <= p.length) {
            p.caret = (unsigned)(key-NOTE_CLICK);
        } else if (key == 8 || key == KEY_DELETE) {
            if ((key == 8 && !p.caret) || (key == KEY_DELETE && p.caret == p.length)) continue;
            if (key == 8) --p.caret;
            for (unsigned i = p.caret; i+1 < p.length; ++i) p.text[i] = p.text[i+1];
            --p.length; dirty = 1; p.status = NOTE_CHANGED;
        } else if (key == 13 || (key >= 32 && key <= 126)) {
            if (p.length == NOTE_BYTES) { p.status = NOTE_FULL; continue; }
            for (unsigned i = p.length; i > p.caret; --i) p.text[i] = p.text[i-1];
            p.text[p.caret++] = key == 13 ? '\n' : (char)key;
            ++p.length; dirty = 1; p.status = NOTE_CHANGED;
        } else if (key < 0) p.status = NOTE_INPUT_LOST;
    }
    finish(NULL, 0);
}
