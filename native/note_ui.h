#ifndef SEVER_NOTE_UI_H
#define SEVER_NOTE_UI_H
#include <stdint.h>

enum { NOTE_BYTES = 460, NOTE_FILES = 16, NOTE_COLUMNS = 48, NOTE_ROWS = 10 };
enum { KEY_START = 128, KEY_UP, KEY_DOWN, KEY_CLOCK, KEY_LEFT, KEY_RIGHT,
       KEY_HOME, KEY_END, KEY_DELETE, KEY_SAVE, KEY_NEW, KEY_ABORT, KEY_SWITCH };
enum { NOTE_SAVED, NOTE_NEW, NOTE_CHANGED, NOTE_FULL, NOTE_SAVE_FAILED, NOTE_CONFIRM, NOTE_INPUT_LOST };
enum { NOTE_CLICK = 1024, NOTE_DISCARD = 2000 };
enum { HOME_UNAVAILABLE = -1, HOME_MISSING = -2, HOME_DAMAGED = -3, HOME_DENIED = -4 };

/* Bounded snapshot passed from the foreground user program to the desktop. */
struct note_page {
    unsigned length, caret, status;
    char name[32];
    char text[NOTE_BYTES + 1];
};

struct note_row { unsigned start, length; char text[NOTE_COLUMNS+1]; };
struct note_state {
    int open, caret_row, caret_col;
    unsigned top, status, length;
    char name[32];
    struct note_row rows[NOTE_ROWS];
};

/* Soft wrap on the next character. A hard newline after exactly one full line
   advances just once. The insertion point at length is always addressable. */
static inline unsigned note_next_line(const char *s, unsigned length, unsigned start) {
    unsigned i = start;
    while (i < length && i-start < NOTE_COLUMNS && s[i] != '\n') ++i;
    if (i < length && s[i] == '\n') return i+1;
    return i-start == NOTE_COLUMNS ? i : length+1;
}

static inline unsigned note_line_end(const char *s, unsigned length, unsigned start) {
    unsigned next = note_next_line(s, length, start);
    if (next > length) return length;
    return next-1; /* newline, or final insertion point before a soft wrap */
}
#endif
