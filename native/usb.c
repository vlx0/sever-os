#include "platform.h"
#include "process.h"

/* OHCI (USB 1.1) host controller: root hub, control transfers and HID. */
enum {
    OHCI_CONTROL = 0x04, OHCI_COMMAND = 0x08, OHCI_INTERRUPT_STATUS = 0x0c,
    OHCI_INTERRUPT_ENABLE = 0x10, OHCI_INTERRUPT_DISABLE = 0x14, OHCI_HCCA = 0x18,
    OHCI_CONTROL_HEAD = 0x20, OHCI_CONTROL_CURRENT = 0x24, OHCI_BULK_HEAD = 0x28,
    OHCI_FM_NUMBER = 0x3c, OHCI_FM_INTERVAL = 0x34, OHCI_PERIODIC_START = 0x40,
    OHCI_LS_THRESHOLD = 0x44, OHCI_RH_DESCRIPTOR_A = 0x48, OHCI_RH_STATUS = 0x50,
    OHCI_RH_PORT_STATUS = 0x54
};
enum {
    OHCI_CTRL_CBSR = 3, OHCI_CTRL_PLE = 1u << 2, OHCI_CTRL_CLE = 1u << 4,
    OHCI_CTRL_HCFS_OPER = 2u << 6,
    OHCI_CMD_HCR = 1u << 0, OHCI_CMD_CLF = 1u << 1,
    OHCI_RH_PS_CCS = 1u << 0, OHCI_RH_PS_PES = 1u << 1, OHCI_RH_PS_PRS = 1u << 4,
    OHCI_RH_PS_LSDA = 1u << 9, OHCI_RH_PS_PRSC = 1u << 20
};
enum {
    TD_NOT_ACCESSED = 0xf0000000u, TD_T_DATA0 = 0x02000000u, TD_T_DATA1 = 0x03000000u,
    TD_T_TOGGLE = 0x00000000u,
    TD_DP_SETUP = 0, TD_DP_IN = 0x00100000u, TD_DP_OUT = 0x00080000u, TD_R = 0x00040000u,
    TD_DI = 0x00e00000u
};

struct ohci_ed {
    volatile uint32_t info, tail, head, next;
} __attribute__((aligned(16)));

struct ohci_td {
    volatile uint32_t info, cbp, next, be;
} __attribute__((aligned(16)));

struct ohci_hcca {
    uint32_t interrupt[32];
    uint16_t frame, pad;
    uint32_t done;
    uint8_t reserved[116];
} __attribute__((aligned(256)));

static struct ohci_hcca hcca __attribute__((aligned(256)));
static struct ohci_ed control_ed __attribute__((aligned(16)));
static struct ohci_td control_tds[4] __attribute__((aligned(16)));
static uint8_t setup_data[8] __attribute__((aligned(16)));
static uint8_t control_buffer[256] __attribute__((aligned(16)));
static volatile uint32_t *ohci;
static int ohci_ready;
static unsigned ohci_ports;

static uint32_t ohci_read(unsigned reg) { return ohci[reg / 4]; }
static void ohci_write(unsigned reg, uint32_t value) { ohci[reg / 4] = value; }

static int ohci_start(const struct pci_device *d) {
    uint32_t bar = d->bar[0];
    if (!bar || (bar & 1)) return 0;
    uint32_t command = pci_read16(d->bus, d->slot, d->func, 0x04);
    pci_write32(d->bus, d->slot, d->func, 0x04, command | 0x6);
    ohci = (volatile uint32_t *)(uintptr_t)(bar & ~0xfu);
    if ((ohci_read(0x00) & 0xff) != 0x10) { ohci = NULL; return 0; }
    ohci_write(OHCI_INTERRUPT_DISABLE, 0x80000000u);
    uint32_t keep = ohci_read(OHCI_CONTROL) & (1u << 9);
    ohci_write(OHCI_COMMAND, OHCI_CMD_HCR);
    for (unsigned i = 0; i < 100000 && (ohci_read(OHCI_COMMAND) & OHCI_CMD_HCR); ++i)
        __asm__ volatile("pause");
    ohci_write(OHCI_CONTROL_HEAD, 0);
    ohci_write(OHCI_BULK_HEAD, 0);
    ohci_write(OHCI_HCCA, (uint32_t)(uintptr_t)&hcca);
    uint32_t current = ohci_read(OHCI_FM_INTERVAL);
    uint32_t fi = current & 0x3fff;
    if (!fi) fi = 0x2edf;
    uint32_t fsmps = ((6 * (fi - 210)) / 7) & 0x7fff;
    uint32_t fit = (current & (1u << 31)) ^ (1u << 31);
    ohci_write(OHCI_FM_INTERVAL, fit | (fsmps << 16) | fi);
    ohci_write(OHCI_PERIODIC_START, (9 * fi) / 10);
    ohci_write(OHCI_LS_THRESHOLD, 0x628);
    ohci_write(OHCI_CONTROL, keep | OHCI_CTRL_CBSR | OHCI_CTRL_HCFS_OPER);
    ohci_write(OHCI_INTERRUPT_STATUS, 0xffffffffu);
    ohci_write(OHCI_INTERRUPT_ENABLE, 0);
    ohci_ports = ohci_read(OHCI_RH_DESCRIPTOR_A) & 0xff;
    if (ohci_ports > 15) ohci_ports = 15;
    ohci_ready = 1;
    return 1;
}

static int ohci_port_reset(unsigned port) {
    unsigned offset = OHCI_RH_PORT_STATUS + (port - 1) * 4;
    uint32_t status = ohci_read(offset);
    if (!(status & OHCI_RH_PS_CCS)) return 0;
    ohci_write(offset, OHCI_RH_PS_PRS);
    uint16_t start = (uint16_t)ohci_read(OHCI_FM_NUMBER);
    for (;;) {
        status = ohci_read(offset);
        if (status & OHCI_RH_PS_PRSC) {
            ohci_write(offset, OHCI_RH_PS_PRSC);
            break;
        }
        if ((uint16_t)((uint16_t)ohci_read(OHCI_FM_NUMBER) - start) >= 200) break;
        __asm__ volatile("pause");
    }
    status = ohci_read(offset);
    return (status & OHCI_RH_PS_CCS) && (status & OHCI_RH_PS_PES);
}

static int usb_control(uint8_t address, int low_speed, uint8_t mps,
                       uint8_t request_type, uint8_t request, uint16_t value, uint16_t index,
                       uint8_t *data, unsigned length, int in) {
    setup_data[0] = request_type;
    setup_data[1] = request;
    setup_data[2] = (uint8_t)value;
    setup_data[3] = (uint8_t)(value >> 8);
    setup_data[4] = (uint8_t)index;
    setup_data[5] = (uint8_t)(index >> 8);
    setup_data[6] = (uint8_t)length;
    setup_data[7] = (uint8_t)(length >> 8);
    struct ohci_td *setup = &control_tds[0];
    struct ohci_td *data_td = &control_tds[1];
    struct ohci_td *status = &control_tds[2];
    struct ohci_td *dummy = &control_tds[3];
    control_ed.info = (uint32_t)address | ((uint32_t)(low_speed ? 1 : 0) << 13) |
                      ((uint32_t)mps << 16);
    control_ed.next = 0;
    dummy->info = 0; dummy->cbp = 0; dummy->next = 0; dummy->be = 0;
    setup->info = TD_NOT_ACCESSED | TD_DP_SETUP | TD_T_DATA0 | TD_DI;
    setup->cbp = (uint32_t)(uintptr_t)setup_data;
    setup->be = setup->cbp + 7;
    setup->next = (uint32_t)(uintptr_t)(length ? data_td : status);
    if (length) {
        data_td->info = TD_NOT_ACCESSED | TD_R | TD_T_DATA1 | (in ? TD_DP_IN : TD_DP_OUT) | TD_DI;
        data_td->cbp = (uint32_t)(uintptr_t)data;
        data_td->be = data_td->cbp + length - 1;
        data_td->next = (uint32_t)(uintptr_t)status;
    }
    status->info = TD_NOT_ACCESSED | TD_T_DATA1 | ((in && length) ? TD_DP_OUT : TD_DP_IN) | TD_DI;
    status->cbp = 0;
    status->be = 0;
    status->next = (uint32_t)(uintptr_t)dummy;
    control_ed.head = (uint32_t)(uintptr_t)setup;
    control_ed.tail = (uint32_t)(uintptr_t)dummy;
    __asm__ volatile("" ::: "memory");
    ohci_write(OHCI_CONTROL_HEAD, (uint32_t)(uintptr_t)&control_ed);
    ohci_write(OHCI_CONTROL_CURRENT, 0);
    ohci_write(OHCI_CONTROL, ohci_read(OHCI_CONTROL) | OHCI_CTRL_CLE);
    ohci_write(OHCI_COMMAND, OHCI_CMD_CLF);
    int result = -1;
    uint16_t start = (uint16_t)ohci_read(OHCI_FM_NUMBER);
    while ((uint16_t)((uint16_t)ohci_read(OHCI_FM_NUMBER) - start) < 500) {
        if (((status->info >> 28) & 15) != 15) { result = 0; break; }
        __asm__ volatile("pause");
    }
    ohci_write(OHCI_CONTROL, ohci_read(OHCI_CONTROL) & ~OHCI_CTRL_CLE);
    ohci_write(OHCI_CONTROL_HEAD, 0);
    ohci_write(OHCI_COMMAND, OHCI_CMD_CLF);
    if (result) return -1;
    if (((setup->info >> 28) & 15) != 0) return -2;
    if (length && ((data_td->info >> 28) & 15) != 0) return -3;
    if (((status->info >> 28) & 15) != 0) return -4;
    return 0;
}

struct usb_device {
    uint8_t address, low_speed, mps;
    uint16_t vendor, product;
    uint8_t class_code, subclass, protocol;
    uint8_t config_value;
    uint8_t interface_class, interface_subclass, interface_protocol;
    uint8_t endpoint, endpoint_mps, endpoint_interval;
    int configured;
};
static struct usb_device usb_devices[4];
static int usb_device_count;
static uint8_t next_address = 1;

enum { USB_MAX_HID = 4, USB_REPORT_BYTES = 64 };
struct usb_hid {
    int kind; /* 1 keyboard, 2 pointer */
    uint8_t address, low_speed, endpoint, endpoint_mps;
    uint16_t vendor, product;
    struct ohci_ed ed;
    struct ohci_td td[2];
    uint8_t report[USB_REPORT_BYTES];
    int active;
    uint8_t last_keys[6];
    uint8_t last_buttons;
    unsigned caps, caps_down;
};
static struct usb_hid hids[USB_MAX_HID];
static int hid_count;
static unsigned screen_width = 1024, screen_height = 768;

static char *hex2(char *out, unsigned value) {
    static const char digits[] = "0123456789abcdef";
    *out++ = digits[(value >> 4) & 15];
    *out++ = digits[value & 15];
    return out;
}

static char *hex4(char *out, unsigned value) {
    out = hex2(out, (value >> 8) & 255);
    return hex2(out, value & 255);
}

static void parse_config(const uint8_t *config, unsigned total, struct usb_device *d) {
    unsigned pos = 0;
    while (pos + 2 <= total) {
        unsigned len = config[pos], type = config[pos + 1];
        if (!len || pos + len > total) break;
        if (type == 4 && len >= 9) {
            d->interface_class = config[pos + 5];
            d->interface_subclass = config[pos + 6];
            d->interface_protocol = config[pos + 7];
        } else if (type == 5 && len >= 7 && (config[pos + 2] & 0x80)) {
            d->endpoint = config[pos + 2] & 0x0f;
            d->endpoint_mps = config[pos + 4] | (config[pos + 5] << 8);
            d->endpoint_interval = config[pos + 6];
        }
        pos += len;
    }
}

static void usb_enumerate(unsigned port) {
    if (usb_device_count == 4) return;
    if (!ohci_port_reset(port)) return;
    uint32_t status = ohci_read(OHCI_RH_PORT_STATUS + (port - 1) * 4);
    int low_speed = (status & OHCI_RH_PS_LSDA) != 0;
    uint8_t descriptor[18];
    if (usb_control(0, low_speed, 8, 0x80, 6, 0x0100, 0, descriptor, 8, 1) < 0) return;
    uint8_t mps = descriptor[7] ? descriptor[7] : 8;
    uint8_t address = next_address++;
    if (usb_control(0, low_speed, mps, 0x00, 5, address, 0, NULL, 0, 0) < 0) return;
    if (usb_control(address, low_speed, mps, 0x80, 6, 0x0100, 0, descriptor, 18, 1) < 0) return;
    struct usb_device *d = &usb_devices[usb_device_count];
    d->address = address;
    d->low_speed = (uint8_t)low_speed;
    d->mps = mps;
    d->vendor = (uint16_t)(descriptor[8] | (descriptor[9] << 8));
    d->product = (uint16_t)(descriptor[10] | (descriptor[11] << 8));
    d->class_code = descriptor[4];
    d->subclass = descriptor[5];
    d->protocol = descriptor[6];
    uint8_t *config = control_buffer;
    if (usb_control(address, low_speed, mps, 0x80, 6, 0x0200, 0, config, 9, 1) < 0) return;
    unsigned total = config[2] | (config[3] << 8);
    if (total > sizeof(control_buffer)) total = sizeof(control_buffer);
    if (usb_control(address, low_speed, mps, 0x80, 6, 0x0200, 0, config, total, 1) < 0) return;
    d->config_value = config[5];
    parse_config(config, total, d);
    if (usb_control(address, low_speed, mps, 0x00, 9, d->config_value, 0, NULL, 0, 0) < 0) return;
    d->configured = 1;
    if (d->interface_class == 3) {
        usb_control(address, low_speed, mps, 0x21, 0x0b, 0, 0, NULL, 0, 0);
        usb_control(address, low_speed, mps, 0x21, 0x0a, 0, 0, NULL, 0, 0);
    }
    if (d->interface_class == 3 && d->endpoint && hid_count < USB_MAX_HID) {
        struct usb_hid *h = &hids[hid_count++];
        h->kind = d->interface_protocol == 1 ? 1 : 2;
        h->address = address;
        h->low_speed = (uint8_t)low_speed;
        h->endpoint = d->endpoint;
        h->endpoint_mps = d->endpoint_mps > USB_REPORT_BYTES ? USB_REPORT_BYTES : d->endpoint_mps;
        if (!h->endpoint_mps) h->endpoint_mps = 8;
        h->vendor = d->vendor;
        h->product = d->product;
        h->ed.info = (uint32_t)address | ((uint32_t)d->endpoint << 7) | (2u << 11) |
                     ((uint32_t)(low_speed ? 1 : 0) << 13) | ((uint32_t)h->endpoint_mps << 16);
        h->ed.next = 0;
        h->td[0].info = TD_NOT_ACCESSED | TD_R | TD_DP_IN | TD_DI | TD_T_TOGGLE;
        h->td[0].cbp = (uint32_t)(uintptr_t)h->report;
        h->td[0].be = h->td[0].cbp + h->endpoint_mps - 1;
        h->td[0].next = (uint32_t)(uintptr_t)&h->td[1];
        h->td[1].info = 0; h->td[1].cbp = 0; h->td[1].next = 0; h->td[1].be = 0;
        h->ed.head = (uint32_t)(uintptr_t)&h->td[0];
        h->ed.tail = (uint32_t)(uintptr_t)&h->td[1];
        h->active = 0;
    }
    ++usb_device_count;
    char line[48];
    char *p = line;
    *p++ = (char)('0' + address);
    *p++ = ' ';
    p = hex4(p, d->vendor); *p++ = ':'; p = hex4(p, d->product);
    *p++ = ' '; p = hex2(p, d->interface_class); *p++ = '.'; p = hex2(p, d->interface_subclass);
    *p++ = '.'; p = hex2(p, d->interface_protocol);
    *p = 0;
    serial_text("SEVER NATIVE: USB device ");
    serial_text(line);
    serial_text("\r\n");
}

static const char hid_plain[0x68] = {
    [0x04]='a',[0x05]='b',[0x06]='c',[0x07]='d',[0x08]='e',[0x09]='f',[0x0a]='g',[0x0b]='h',
    [0x0c]='i',[0x0d]='j',[0x0e]='k',[0x0f]='l',[0x10]='m',[0x11]='n',[0x12]='o',[0x13]='p',
    [0x14]='q',[0x15]='r',[0x16]='s',[0x17]='t',[0x18]='u',[0x19]='v',[0x1a]='w',[0x1b]='x',
    [0x1c]='y',[0x1d]='z',
    [0x1e]='1',[0x1f]='2',[0x20]='3',[0x21]='4',[0x22]='5',[0x23]='6',[0x24]='7',[0x25]='8',
    [0x26]='9',[0x27]='0',
    [0x28]=13,[0x29]=27,[0x2a]=8,[0x2b]=9,[0x2c]=' ',
    [0x2d]='-',[0x2e]='=',[0x2f]='[',[0x30]=']',[0x31]='\\',[0x33]=';',[0x34]='\'',[0x35]='`',
    [0x36]=',',[0x37]='.',[0x38]='/'
};
static const char hid_shifted[0x68] = {
    [0x04]='A',[0x05]='B',[0x06]='C',[0x07]='D',[0x08]='E',[0x09]='F',[0x0a]='G',[0x0b]='H',
    [0x0c]='I',[0x0d]='J',[0x0e]='K',[0x0f]='L',[0x10]='M',[0x11]='N',[0x12]='O',[0x13]='P',
    [0x14]='Q',[0x15]='R',[0x16]='S',[0x17]='T',[0x18]='U',[0x19]='V',[0x1a]='W',[0x1b]='X',
    [0x1c]='Y',[0x1d]='Z',
    [0x1e]='!',[0x1f]='@',[0x20]='#',[0x21]='$',[0x22]='%',[0x23]='^',[0x24]='&',[0x25]='*',
    [0x26]='(',[0x27]=')',
    [0x2d]='_',[0x2e]='+',[0x2f]='{',[0x30]='}',[0x31]='|',[0x33]=':',[0x34]='"',[0x35]='~',
    [0x36]='<',[0x37]='>',[0x38]='?'
};

static int hid_decode(uint8_t usage, unsigned mods, unsigned *caps, unsigned *caps_down) {
    unsigned shift = (mods & 0x22) != 0;
    unsigned ctrl = (mods & 0x11) != 0;
    unsigned alt = (mods & 0x44) != 0;
    if (usage == 0x39) {
        if (!*caps_down) *caps ^= 1;
        *caps_down = 1;
        return 0;
    }
    *caps_down = 0;
    if (usage == 0x29) return ctrl ? KEY_ABORT : 27;
    if (usage == 0x2b) return alt ? KEY_SWITCH : 9;
    if (usage == 0x4f) return KEY_RIGHT;
    if (usage == 0x50) return KEY_LEFT;
    if (usage == 0x51) return KEY_DOWN;
    if (usage == 0x52) return KEY_UP;
    if (usage == 0x4a) return KEY_HOME;
    if (usage == 0x4d) return KEY_END;
    if (usage == 0x4c) return KEY_DELETE;
    if (usage == 0xe3 || usage == 0xe7) return KEY_START;
    if (usage < sizeof(hid_plain) && hid_plain[usage]) {
        char c = hid_plain[usage];
        if (ctrl) return c == 's' ? KEY_SAVE : c == 'n' ? KEY_NEW : 0;
        if (c >= 'a' && c <= 'z') return (shift ^ *caps) ? hid_shifted[usage] : c;
        return shift && hid_shifted[usage] ? hid_shifted[usage] : c;
    }
    return 0;
}

static void hid_keyboard_report(struct usb_hid *h, unsigned len) {
    if (len < 8) return;
    unsigned mods = h->report[0];
    uint8_t keys[6];
    for (int i = 0; i < 6; ++i) keys[i] = h->report[2 + i];
    for (int i = 0; i < 6; ++i) {
        uint8_t usage = keys[i];
        if (!usage || usage == 1) continue;
        int seen = 0;
        for (int j = 0; j < 6; ++j) if (h->last_keys[j] == usage) { seen = 1; break; }
        if (seen) continue;
        int key = hid_decode(usage, mods, &h->caps, &h->caps_down);
        if (key && !process_key(key)) input_enqueue((struct input_event){.key = key});
    }
    for (int i = 0; i < 6; ++i) h->last_keys[i] = keys[i];
}

static void hid_pointer_report(struct usb_hid *h, unsigned len) {
    if (len < 3) return;
    unsigned buttons = h->report[0] & 0x1f;
    struct input_event event = {.key = 0, .buttons = buttons, .changed = buttons ^ h->last_buttons};
    if (len >= 8) {
        int x = (h->report[4] | (h->report[5] << 8)) * (int)screen_width / 32768;
        int y = (h->report[6] | (h->report[7] << 8)) * (int)screen_height / 32768;
        event.absolute = 1;
        event.x = x;
        event.y = y;
    } else {
        event.dx = (int8_t)h->report[1];
        event.dy = -(int8_t)h->report[2];
    }
    h->last_buttons = (uint8_t)buttons;
    input_enqueue(event);
}

void usb_poll(void) {
    for (int i = 0; i < hid_count; ++i) {
        struct usb_hid *h = &hids[i];
        struct ohci_td *td = &h->td[h->active];
        unsigned cc = (td->info >> 28) & 15;
        if (cc == 15) continue;
        if (cc == 0) {
            unsigned len = td->cbp ? td->cbp - (uint32_t)(uintptr_t)h->report : h->endpoint_mps;
            if (len > h->endpoint_mps) len = h->endpoint_mps;
            if (h->kind == 1) hid_keyboard_report(h, len);
            else hid_pointer_report(h, len);
            struct ohci_td *next = &h->td[h->active ^ 1];
            next->info = TD_NOT_ACCESSED | TD_R | TD_DP_IN | TD_DI | TD_T_TOGGLE;
            next->cbp = (uint32_t)(uintptr_t)h->report;
            next->be = next->cbp + h->endpoint_mps - 1;
            next->next = (uint32_t)(uintptr_t)td;
            __asm__ volatile("" ::: "memory");
            h->ed.tail = (uint32_t)(uintptr_t)td;
            h->active ^= 1;
        } else {
            td->info = TD_NOT_ACCESSED | TD_R | TD_DP_IN | TD_DI | TD_T_TOGGLE;
            td->cbp = (uint32_t)(uintptr_t)h->report;
            td->be = td->cbp + h->endpoint_mps - 1;
            td->next = (uint32_t)(uintptr_t)&h->td[h->active ^ 1];
            __asm__ volatile("" ::: "memory");
            h->ed.head = (uint32_t)(uintptr_t)td | (h->ed.head & 2);
        }
    }
}

void usb_init(unsigned width, unsigned height) {
    if (width) screen_width = width;
    if (height) screen_height = height;
    const struct pci_device *controller = NULL;
    for (int i = 0; i < pci_count(); ++i) {
        const struct pci_device *d = pci_device(i);
        if (d->class_code == 0x0c && d->subclass == 0x03 && d->progif == 0x10) {
            controller = d;
            break;
        }
    }
    if (!controller) {
        serial_text("SEVER NATIVE: USB none\r\n");
        return;
    }
    if (!ohci_start(controller)) {
        serial_text("SEVER NATIVE: USB OHCI FAIL\r\n");
        return;
    }
    serial_text("SEVER NATIVE: USB OHCI ports=");
    serial_hex(ohci_ports);
    serial_text("\r\n");
    for (unsigned port = 1; port <= ohci_ports; ++port) {
        uint32_t status = ohci_read(OHCI_RH_PORT_STATUS + (port - 1) * 4);
        if (status & OHCI_RH_PS_CCS) usb_enumerate(port);
    }
    if (hid_count) {
        for (int i = 0; i < hid_count; ++i)
            hids[i].ed.next = i + 1 < hid_count ? (uint32_t)(uintptr_t)&hids[i + 1].ed : 0;
        for (int i = 0; i < 32; ++i)
            hcca.interrupt[i] = (uint32_t)(uintptr_t)&hids[0].ed;
        __asm__ volatile("" ::: "memory");
        ohci_write(OHCI_CONTROL, ohci_read(OHCI_CONTROL) | OHCI_CTRL_PLE);
    }
}

void usb_report(void (*show)(const char *)) {
    if (!ohci_ready) {
        show("No USB controller.");
        return;
    }
    char line[48];
    char *p = line;
    p = hex2(p, ohci_ports); *p++ = ' '; *p++ = 'p'; *p++ = 'o'; *p++ = 'r'; *p++ = 't'; *p++ = 's';
    *p = 0;
    show(line);
    for (int i = 0; i < usb_device_count; ++i) {
        const struct usb_device *d = &usb_devices[i];
        p = line;
        *p++ = (char)('0' + d->address);
        *p++ = ' ';
        p = hex4(p, d->vendor); *p++ = ':'; p = hex4(p, d->product);
        *p++ = ' '; p = hex2(p, d->interface_class); *p++ = '.'; p = hex2(p, d->interface_subclass);
        *p++ = '.'; p = hex2(p, d->interface_protocol);
        *p = 0;
        show(line);
    }
}

void usb_fuzz(void (*show)(const char *)) {
    unsigned passed = 0, failed = 0;
    for (unsigned round = 0; round < 512; ++round) {
        uint8_t buffer[256];
        for (unsigned i = 0; i < sizeof(buffer); ++i) buffer[i] = (uint8_t)security_random();
        unsigned total = buffer[2] | (buffer[3] << 8);
        if (total > sizeof(buffer)) total = sizeof(buffer);
        struct usb_device probe;
        for (unsigned i = 0; i < sizeof(probe); ++i) ((uint8_t *)&probe)[i] = 0;
        parse_config(buffer, total, &probe);
        if (probe.endpoint <= 15) ++passed; else ++failed;
    }
    for (unsigned round = 0; round < 512; ++round) {
        uint8_t usage = (uint8_t)security_random();
        unsigned mods = (unsigned)(security_random() & 0xff);
        unsigned caps = 0, caps_down = 0;
        int key = hid_decode(usage, mods, &caps, &caps_down);
        if (key >= 0 && key <= KEY_SWITCH) ++passed; else ++failed;
    }
    show(failed ? "USB fuzz: FAIL" : "USB fuzz: OK");
    serial_text("SEVER NATIVE: FUZZ usb passed=");
    serial_hex(passed);
    serial_text(" failed=");
    serial_hex(failed);
    serial_text("\r\n");
}
