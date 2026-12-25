#include "install.h"
#include "accounts.h"

/* Secondary IDE master, LBA28, 512-byte sectors. Only an existing Sever
   volume with a valid header is writable. The kernel never formats disks. */
enum { BASE = 0x170, ALT = 0x376, SECTOR = 512, SLOTS = NOTE_FILES, TEXT_BYTES = NOTE_BYTES };
struct record {
    uint8_t tag[4], name_bytes, reserved;
    uint16_t text_bytes;
    uint64_t generation;
    char name[32], text[TEXT_BYTES];
    uint32_t crc;
};
_Static_assert(sizeof(struct record) == SECTOR && offsetof(struct record, crc) == 508, "record layout");
union sector { uint8_t bytes[SECTOR]; uint16_t words[256]; struct record file; };

uint32_t disk_crc(const uint8_t *p, unsigned size) {
    uint32_t value = UINT32_MAX;
    for (unsigned i = 0; i < size; ++i) {
        value ^= p[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            value = (value >> 1) ^ (0xedb88320u & (0u - (value & 1)));
    }
    return ~value;
}

static void settle(void) { for (unsigned i = 0; i < 4; ++i) (void)in8(ALT); }

static int ide_ready(int data_phase) {
    uint64_t until = timer_ticks() + 200;
    do {
        uint8_t s = in8(BASE + 7);
        if (!s || s == 0xff) return 0;
        if (!(s & 0x80)) {
            if (data_phase < 0) return !(s & 8); /* A new command clears old ERR. */
            if (s & 0x21) return 0;
            if (data_phase == !!(s & 8)) return 1;
        }
        __asm__ volatile("pause");
    } while (timer_ticks() < until);
    return 0;
}

static int transfer(unsigned lba, union sector *block, int write) {
    if (lba > 2*SLOTS + APP_SECTORS + ACCOUNT_SECTORS - 1 || (write && !lba)) return 0;
    out8(BASE + 6, 0xe0);
    settle();
    if (!ide_ready(-1)) return 0;
    out8(BASE + 2, 1); out8(BASE + 3, (uint8_t)lba);
    out8(BASE + 4, (uint8_t)(lba >> 8)); out8(BASE + 5, 0);
    out8(BASE + 7, write ? 0x30 : 0x20);
    settle();
    if (!ide_ready(1)) return 0;
    for (unsigned i = 0; i < 256; ++i) {
        if (write)
            __asm__ volatile("outw %0,%1" : : "a"(block->words[i]), "Nd"((uint16_t)BASE));
        else
            __asm__ volatile("inw %1,%0" : "=a"(block->words[i]) : "Nd"((uint16_t)BASE));
    }
    settle();
    if (!ide_ready(0)) return 0;
    if (write) {
        out8(BASE + 7, 0xe7); /* FLUSH CACHE before acknowledging a save */
        settle();
        if (!ide_ready(0)) return 0;
    }
    return 1;
}

static int name_byte(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
}

static int mounted(void) {
    union sector b;
    out8(BASE+6, 0xe0);
    settle();
    if (!ide_ready(-1)) return 0;
    out8(BASE+7, 0xec); /* IDENTIFY DEVICE */
    settle();
    if (!ide_ready(1)) return 0;
    for (unsigned i = 0; i < 256; ++i)
        __asm__ volatile("inw %1,%0" : "=a"(b.words[i]) : "Nd"((uint16_t)BASE));
    settle();
    if (!ide_ready(0) || (b.words[0] & 0x8000) || !(b.words[49] & (1u << 9))) return 0;
    uint32_t sectors = b.words[60] | ((uint32_t)b.words[61] << 16);
    if ((b.words[106] & 0xd000) == 0x5000 &&
        (b.words[117] != 256 || b.words[118])) return 0;
    if (!transfer(0, &b, 0)) return 0;
    static const uint8_t prefix[] = {'S','E','V','E','R','F','S','1',1,0,0,0,SLOTS,0,0,0};
    for (unsigned i = 0; i < sizeof(prefix); ++i) if (b.bytes[i] != prefix[i]) return 0;
    uint32_t declared = b.words[8] | ((uint32_t)b.words[9] << 16);
    return declared >= 1+2*SLOTS && sectors == declared && disk_crc(b.bytes, 508) == b.file.crc
        ? (declared > 0x7fffffffu ? 0x7fffffff : (int)declared) : 0;
}

int app_disk_available(void) { return mounted() >= 1 + 2*SLOTS + APP_SECTORS; }

/* Callers first verify the volume and its capacity with app_disk_available. */
int app_sector(unsigned index, uint8_t bytes[512], int write) {
    union sector data;
    if (index >= APP_SECTORS) return 0;
    if (write) for (unsigned i=0; i<512; ++i) data.bytes[i] = bytes[i];
    if (!transfer(1 + 2*SLOTS + index, &data, write)) return 0;
    if (!write) for (unsigned i=0; i<512; ++i) bytes[i] = data.bytes[i];
    return 1;
}

/* Accounts and file ownership live in the sectors after the application area. */
int home_meta_read(unsigned index, uint8_t bytes[512]) {
    union sector data;
    if (index >= ACCOUNT_SECTORS || !mounted()) return 0;
    if (!transfer(1 + 2*SLOTS + APP_SECTORS + index, &data, 0)) return 0;
    for (unsigned i = 0; i < 512; ++i) bytes[i] = data.bytes[i];
    return 1;
}

int home_meta_write(unsigned index, const uint8_t bytes[512]) {
    union sector data;
    if (index >= ACCOUNT_SECTORS || !mounted()) return 0;
    for (unsigned i = 0; i < 512; ++i) data.bytes[i] = bytes[i];
    return transfer(1 + 2*SLOTS + APP_SECTORS + index, &data, 1);
}

/* 0 is unused, 1 is valid, -1 is damaged. A damaged record never supersedes
   its older valid copy. Report corruption if neither copy is usable. */
static int record_state(const union sector *b) {
    unsigned i = 0;
    while (i < SECTOR && !b->bytes[i]) ++i;
    if (i == SECTOR) return 0;
    const struct record *f = &b->file;
    if (f->tag[0]!='S' || f->tag[1]!='V' || f->tag[2]!='F' || f->tag[3]!='1' ||
        !f->generation || !f->name_bytes || f->name_bytes >= sizeof(f->name) ||
        f->name[f->name_bytes] || f->text_bytes > TEXT_BYTES || disk_crc(b->bytes,508) != f->crc)
        return -1;
    for (i = 0; i < f->name_bytes; ++i) if (!name_byte(f->name[i])) return -1;
    return 1;
}

struct slot { union sector copies[2]; unsigned newest; };
static int read_slot(unsigned index, struct slot *slot) {
    int states[2];
    for (unsigned i = 0; i < 2; ++i) {
        if (!transfer(1 + index*2 + i, &slot->copies[i], 0)) return -1;
        states[i] = record_state(&slot->copies[i]);
    }
    if (states[0] != 1 && states[1] != 1) return (states[0] || states[1]) ? -1 : 0;
    if (states[0] == 1 && states[1] == 1 &&
        slot->copies[0].file.generation == slot->copies[1].file.generation) {
        for (unsigned i = 0; i < SECTOR; ++i)
            if (slot->copies[0].bytes[i] != slot->copies[1].bytes[i]) return -1;
    }
    slot->newest = states[1] == 1 && (states[0] != 1 ||
                   slot->copies[1].file.generation > slot->copies[0].file.generation);
    return 1;
}

static int matches(const char *a, const char *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

int home_save(const char *name, const char *text, unsigned size) {
    unsigned n = 0;
    while (n < 32 && name[n] && name_byte(name[n])) ++n;
    if (!n || n == 32 || name[n] || matches(name,".") || matches(name,"..") ||
        size > TEXT_BYTES || !mounted()) return 0;
    unsigned destination = 0, slot_index = SLOTS;
    uint64_t generation = 1;
    int damaged = 0, existing = 0;
    for (unsigned index = 0; index < SLOTS; ++index) {
        struct slot slot;
        int state = read_slot(index, &slot);
        if (state < 0) { damaged = 1; continue; }
        if (!state) {
            if (!destination) { destination = 1 + 2*index; slot_index = index; }
            continue;
        }
        struct record *old = &slot.copies[slot.newest].file;
        if (matches(name, old->name)) {
            if (old->generation == UINT64_MAX) return 0;
            generation = old->generation + 1;
            destination = 1 + 2*index + (1-slot.newest);
            slot_index = index;
            existing = 1;
            break;
        }
    }
    if (!destination || (damaged && generation == 1)) return 0;
    uint32_t owner = accounts_uid();
    uint16_t mode = FILE_MODE_PRIVATE;
    if (existing) {
        owner = accounts_file_owner(slot_index);
        mode = accounts_file_mode(slot_index);
        if (!security_file_permission(owner, mode, ACCESS_WRITE)) return 0;
    }
    union sector data;
    for (unsigned i = 0; i < SECTOR; ++i) data.bytes[i] = 0;
    struct record *f = &data.file;
    f->tag[0]='S'; f->tag[1]='V'; f->tag[2]='F'; f->tag[3]='1';
    f->generation=generation; f->name_bytes=(uint8_t)n; f->text_bytes=(uint16_t)size;
    for (unsigned i = 0; i < n; ++i) f->name[i]=name[i];
    for (unsigned i = 0; i < size; ++i) f->text[i]=text[i];
    f->crc=disk_crc(data.bytes,508);
    union sector verify;
    if (!transfer(destination,&data,1) || !transfer(destination,&verify,0)) return 0;
    for (unsigned i = 0; i < SECTOR; ++i) if (data.bytes[i] != verify.bytes[i]) return 0;
    if (!existing) accounts_set_file(slot_index, owner, mode);
    return 1;
}

static int scan_directory(const char *name, char *out, void (*entry)(const char *)) {
    if (!mounted()) return HOME_UNAVAILABLE;
    int damaged = 0;
    for (unsigned i = 0; i < SLOTS; ++i) {
        struct slot slot;
        int state = read_slot(i, &slot);
        if (state < 0) { damaged = 1; continue; }
        if (!state) continue;
        struct record *f = &slot.copies[slot.newest].file;
        int readable = security_file_permission(accounts_file_owner(i), accounts_file_mode(i), ACCESS_READ);
        if (!name) { if (readable) entry(f->name); continue; }
        if (matches(name, f->name)) {
            if (!readable) return HOME_DENIED;
            for (unsigned k = 0; k < f->text_bytes; ++k) out[k] = f->text[k];
            out[f->text_bytes] = 0;
            return f->text_bytes;
        }
    }
    if (damaged) return HOME_DAMAGED;
    return name ? HOME_MISSING : 0;
}

int home_load(const char *name, char out[NOTE_BYTES + 1]) { return scan_directory(name, out, NULL); }

static const char *read_error(int result) {
    if (result == HOME_DAMAGED) return "Some home records could not be read.";
    if (result == HOME_DENIED) return "Permission denied.";
    return result == HOME_MISSING ? "File not found." : "Home volume unavailable.";
}

void home_list(void (*entry)(const char *), void (*error)(const char *)) {
    int result = scan_directory(NULL, NULL, entry);
    if (result < 0) error(read_error(result));
    else serial_text("SEVER NATIVE: HOME LIST OK\r\n");
}

void home_list_long(void (*entry)(const char *), void (*error)(const char *)) {
    if (!mounted()) { error("Home volume unavailable."); return; }
    int damaged = 0;
    for (unsigned i = 0; i < SLOTS; ++i) {
        struct slot slot;
        int state = read_slot(i, &slot);
        if (state < 0) { damaged = 1; continue; }
        if (!state) continue;
        struct record *f = &slot.copies[slot.newest].file;
        uint32_t owner = accounts_file_owner(i);
        uint16_t mode = accounts_file_mode(i);
        if (!security_file_permission(owner, mode, ACCESS_READ)) continue;
        char text[64], *p = text;
        *p++ = '-'; *p++ = 'r'; *p++ = 'w';
        *p++ = '-'; *p++ = '-'; *p++ = '-'; *p++ = '-';
        *p++ = (mode & MODE_OTHERS_READ) ? 'r' : '-';
        *p++ = (mode & MODE_OTHERS_WRITE) ? 'w' : '-';
        *p++ = '-';
        *p++ = ' ';
        const char *name = accounts_name(owner);
        while (*name) *p++ = *name++;
        *p++ = ' ';
        for (unsigned k = 0; k < f->name_bytes; ++k) *p++ = f->name[k];
        *p = 0;
        entry(text);
    }
    if (damaged) error("Some home records could not be read.");
    else serial_text("SEVER NATIVE: HOME LIST OK\r\n");
}

void home_read(const char *name, void (*show)(const char *)) {
    if (!name) { home_list(show, show); return; }
    char text[NOTE_BYTES + 1];
    int size = home_load(name, text);
    if (size < 0) { show(read_error(size)); return; }
    serial_text("SEVER NATIVE: HOME READ crc=");
    serial_hex(disk_crc((const uint8_t *)text, size)); serial_text("\r\n");
    char *start = text;
    for (int i = 0; i < size; ++i) {
        if (text[i] == '\n') { text[i] = 0; show(start); start = text+i+1; }
    }
    show(start);
}

void home_fuzz(void (*show)(const char *)) {
    unsigned passed = 0, failed = 0;
    union sector sector;
    for (unsigned round = 0; round < 512; ++round) {
        for (unsigned i = 0; i < SECTOR; ++i) sector.bytes[i] = (uint8_t)security_random();
        if (record_state(&sector) != 1) ++passed; else ++failed;
    }
    for (unsigned round = 0; round < 512; ++round) {
        for (unsigned i = 0; i < SECTOR; ++i) sector.bytes[i] = 0;
        struct record *f = &sector.file;
        f->tag[0]='S'; f->tag[1]='V'; f->tag[2]='F'; f->tag[3]='1';
        f->generation = 1 + round;
        f->name_bytes = 4;
        f->name[0]='t'; f->name[1]='e'; f->name[2]='s'; f->name[3]='t';
        f->text_bytes = 5;
        for (unsigned i = 0; i < 5; ++i) f->text[i] = (char)('a' + i);
        f->crc = disk_crc(sector.bytes, 508);
        if (record_state(&sector) != 1) { ++failed; continue; }
        unsigned flip = (unsigned)(security_random() % 508);
        sector.bytes[flip] ^= (uint8_t)(1u << (security_random() & 7));
        if (record_state(&sector) == 1) ++failed; else ++passed;
    }
    show(failed ? "Disk fuzz: FAIL" : "Disk fuzz: OK");
    serial_text("SEVER NATIVE: FUZZ disk passed=");
    serial_hex(passed);
    serial_text(" failed=");
    serial_hex(failed);
    serial_text("\r\n");
}
