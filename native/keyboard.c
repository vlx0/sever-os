#include "platform.h"
#include "process.h"

/* Decode modifier changes in IRQ1 even when a user program owns input. */
enum { QUEUE_SIZE = 128 };
static struct input_event queue[QUEUE_SIZE];
static volatile unsigned head, tail;
static volatile unsigned lost_input;
static int decode(uint8_t code);

static void enqueue(struct input_event event) {
    unsigned next = (head + 1) % QUEUE_SIZE;
    if (!event.key && !event.changed && head != tail) {
        struct input_event *previous = &queue[(head + QUEUE_SIZE - 1) % QUEUE_SIZE];
        if (!previous->key && !previous->changed && previous->buttons == event.buttons &&
            previous->absolute == event.absolute) {
            if (event.absolute) {
                previous->x = event.x;
                previous->y = event.y;
            } else {
                previous->dx += event.dx;
                previous->dy += event.dy;
            }
            return;
        }
    }
    if (next == tail) { lost_input = 1; return; }
    queue[head] = event;
    head = next;
}

void input_enqueue(struct input_event event) { enqueue(event); }

static void mouse_byte(uint8_t byte) {
    static uint8_t packet[3];
    static unsigned pos, last_buttons;
    if (!pos && !(byte & 8)) return;
    packet[pos++] = byte;
    if (pos != 3) return;
    pos = 0;
    unsigned flags = packet[0];
    int dx = (flags & 0x40) ? 0 : packet[1] - (flags & 0x10 ? 256 : 0);
    int dy = (flags & 0x80) ? 0 : packet[2] - (flags & 0x20 ? 256 : 0);
    unsigned buttons = flags & 7;
    enqueue((struct input_event){.key=0, .dx=dx, .dy=-dy, .buttons=buttons, .changed=buttons ^ last_buttons});
    last_buttons = buttons;
}

void keyboard_irq(void) {
    uint8_t status = in8(0x64);
    if (!(status & 1))
        return;
    uint8_t byte = in8(0x60);
    if (status & 0xc0) return;
    if (status & 0x20) { mouse_byte(byte); return; }
    int key = decode(byte);
    if (key && !process_key(key))
        enqueue((struct input_event){.key=key});
}

static int write_port(uint16_t port, uint8_t byte) {
    for (unsigned i = 0; i < 100000; ++i)
        if (!(in8(0x64) & 2)) {
            out8(port, byte);
            return 1;
        }
    return 0;
}

static int response(int aux) {
    for (unsigned i = 0; i < 100000; ++i) {
        uint8_t status = in8(0x64);
        if (status & 1) {
            uint8_t byte = in8(0x60);
            if (!(status & 0xc0) && !!(status & 0x20) == aux)
                return byte;
        }
    }
    return -1;
}

static int device_command(uint8_t command, int aux) {
    for (unsigned retry = 0; retry < 3; ++retry) {
        if ((aux && !write_port(0x64, 0xd4)) || !write_port(0x60, command))
            return 0;
        int result = response(aux);
        if (result != 0xfe) /* Resend */
            return result == 0xfa;
    }
    return 0;
}

int start_keyboard(void) {
    if (!write_port(0x64, 0xad) || !write_port(0x64, 0xa7))
        return 0;
    for (unsigned i = 0; i < 64 && (in8(0x64) & 1); ++i)
        (void)in8(0x60);
    if (!write_port(0x64, 0x20))
        return 0;
    int config = response(0);
    if (config < 0 || !write_port(0x64, 0x60) ||
        !write_port(0x60, (uint8_t)((config | 0x41) & ~0x12)) ||
        !write_port(0x64, 0xae))
        return 0;
    /* Device speaks set 2, the controller translates it to set 1. */
    if (!device_command(0xf5, 0) || !device_command(0xf0, 0) ||
        !device_command(2, 0) || !device_command(0xf4, 0))
        return 0;
    if (write_port(0x64, 0xa8) && write_port(0x64, 0x60) &&
        write_port(0x60, (uint8_t)((config | 0x43) & ~0x30)) &&
        device_command(0xf6, 1) && device_command(0xf4, 1)) {
        out8(0xa1, 0xef);
        out8(0x21, 0xf8); /* Timer, keyboard, slave PIC (mouse on IRQ12). */
        serial_text("SEVER NATIVE: MOUSE READY\r\n");
    } else out8(0x21, 0xfc);
    return 1;
}

static const char plain[64] = {
    [2]='1','2','3','4','5','6','7','8','9','0','-','=',
    [14]=8, [16]='q','w','e','r','t','y','u','i','o','p','[',']',
    [28]=13, [30]='a','s','d','f','g','h','j','k','l',';',39,96,
    [43]=92,'z','x','c','v','b','n','m',',','.','/', [57]=' '
};
static const char shifted[64] = {
    [2]='!','@','#','$','%','^','&','*','(',')','_','+',
    [26]='{','}', [39]=':',34,'~', [43]='|', [51]='<','>','?'
};

static int decode(uint8_t code) {
    static unsigned shifts, controls, caps, caps_down, extended, pause_bytes, alt;
    if (pause_bytes) { --pause_bytes; return 0; }
    if (code == 0xe1) { pause_bytes = 5; return 0; }
    if (code == 0xe0) { extended = 1; return 0; }
    if ((code & 0x7f) == 0x1d) {
        unsigned bit = extended ? 2u : 1u;
        controls = code & 0x80 ? controls & ~bit : controls | bit;
        extended = 0;
        return 0;
    }
    if (extended) {
        extended = 0;
        if (code == 0x38) {
            alt = code & 0x80 ? alt & ~2u : alt | 2u;
            return 0;
        }
        if (code == 0x5b || code == 0x5c) return KEY_START;
        if (code == 0x48) return KEY_UP;
        if (code == 0x50) return KEY_DOWN;
        if (code == 0x4b) return KEY_LEFT;
        if (code == 0x4d) return KEY_RIGHT;
        if (code == 0x47) return KEY_HOME;
        if (code == 0x4f) return KEY_END;
        if (code == 0x53) return KEY_DELETE;
        return code == 0x1c ? 13 : 0;
    }
    if (code == 1) return controls ? KEY_ABORT : 27;
    unsigned key = code & 0x7f;
    unsigned released = code & 0x80;
    if (key == 15) {
        if (released) return 0;
        return alt ? KEY_SWITCH : 9;
    }
    if (key == 42 || key == 54) {
        unsigned bit = key == 42 ? 1 : 2;
        shifts = released ? (shifts & ~bit) : (shifts | bit);
    } else if (key == 56) {
        alt = released ? alt & ~1u : alt | 1u;
    } else if (key == 58) {
        if (!released && !caps_down) caps ^= 1;
        caps_down = !released;
    } else if (!released && key < sizeof(plain) && plain[key]) {
        char c = plain[key];
        if (controls) return c == 's' ? KEY_SAVE : c == 'n' ? KEY_NEW : 0;
        if (c >= 'a' && c <= 'z')
            return ((shifts != 0) ^ caps) ? (char)(c - 'a' + 'A') : c;
        return shifts && shifted[key] ? shifted[key] : c;
    }
    return 0;
}

struct input_event read_input(void) {
    static uint64_t last_second;
    for (;;) {
        __asm__ volatile("cli" ::: "memory");
        if (lost_input) {
            tail = head;
            lost_input = 0;
            __asm__ volatile("sti" ::: "memory");
            return (struct input_event){.key=-1};
        }
        if (head == tail) {
            uint64_t now = uptime_seconds();
            if (last_second != now) {
                last_second = now;
                __asm__ volatile("sti" ::: "memory");
                return (struct input_event){.key=KEY_CLOCK};
            }
            __asm__ volatile("sti; hlt" ::: "memory");
            continue;
        }
        struct input_event event = queue[tail];
        tail = (tail + 1) % QUEUE_SIZE;
        __asm__ volatile("sti" ::: "memory");
        return event;
    }
}

int poll_input(struct input_event *event) {
    __asm__ volatile("cli" ::: "memory");
    if (lost_input) {
        tail = head;
        lost_input = 0;
        __asm__ volatile("sti" ::: "memory");
        *event = (struct input_event){.key=-1};
        return 1;
    }
    if (head == tail) {
        __asm__ volatile("sti" ::: "memory");
        return 0;
    }
    *event = queue[tail];
    tail = (tail + 1) % QUEUE_SIZE;
    __asm__ volatile("sti" ::: "memory");
    return 1;
}
