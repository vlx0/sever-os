#include "install.h"

/* Native profile: primary IDE master, ATAPI PIO, 2048-byte ISO sectors. */
enum { DATA = 0x1f0, STATUS = 0x1f7, ALT = 0x3f6, BLOCK = 2048 };
static uint8_t block[BLOCK];
static uint32_t volume_blocks, root_block, root_bytes;
static unsigned slave;

static void settle(void) {
    for (unsigned i = 0; i < 4; ++i) (void)in8(ALT);
}

static int ready_status(void) {
    uint64_t until = timer_ticks() + 100;
    for (;;) {
        uint8_t s = in8(STATUS);
        if (!s || s == 0xff) return -1;
        if (!(s & 0x80)) return s;
        if (timer_ticks() >= until) return -1;
        __asm__ volatile("pause");
    }
}

static int read_block(uint32_t lba) {
    uint8_t packet[12] = {0xa8, 0, lba >> 24, lba >> 16, lba >> 8, lba, 0, 0, 0, 1, 0, 0};
    out8(0x1f6, slave ? 0xb0 : 0xa0);
    settle();
    if (ready_status() < 0) return 0;
    out8(0x1f1, 0); out8(0x1f4, 0); out8(0x1f5, 8);
    out8(STATUS, 0xa0);
    settle();
    int s = ready_status();
    if (s < 0 || (s & 0x29) != 8 || (in8(0x1f2) & 3) != 1) return 0;
    for (unsigned i = 0; i < sizeof(packet); i += 2) {
        uint16_t word = packet[i] | ((uint16_t)packet[i+1] << 8);
        __asm__ volatile("outw %0, %1" : : "a"(word), "Nd"((uint16_t)DATA));
    }
    unsigned received = 0;
    for (;;) {
        settle();
        s = ready_status();
        if (s < 0 || (s & 0x21)) return 0;
        if (!(s & 8)) return received == BLOCK;
        unsigned count = in8(0x1f4) | ((unsigned)in8(0x1f5) << 8);
        if ((in8(0x1f2) & 3) != 2 || !count || count > BLOCK - received) return 0;
        for (unsigned i = 0; i < count; i += 2) {
            uint16_t word;
            __asm__ volatile("inw %1, %0" : "=a"(word) : "Nd"((uint16_t)DATA));
            block[received+i] = (uint8_t)word;
            if (i+1 < count) block[received+i+1] = word >> 8;
        }
        received += count;
    }
}

static uint32_t le32(const uint8_t *p) {
    return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int extent_ok(uint32_t start, uint32_t bytes) {
    uint64_t count = ((uint64_t)bytes + BLOCK - 1) / BLOCK;
    return start <= volume_blocks && count <= volume_blocks - start;
}

static int mount_drive(unsigned device) {
    slave = device;
    root_bytes = 0;
    for (unsigned sector = 16; sector < 32; ++sector) {
        /* The first packet after a medium change can report unit attention. */
        if (!read_block(sector) && !read_block(sector)) return 0;
        if (block[1]!='C' || block[2]!='D' || block[3]!='0' || block[4]!='0' ||
            block[5]!='1' || block[6]!=1 || block[0]==255) return 0;
        if (block[0] != 1) continue;
        if (block[128] != 0 || block[129] != 8 || block[156] < 34 || block[157] ||
            !(block[181] & 2)) return 0;
        volume_blocks = le32(block+80);
        root_block = le32(block+158);
        root_bytes = le32(block+166);
        if (root_bytes && extent_ok(root_block, root_bytes)) return 1;
        root_bytes = 0;
        return 0;
    }
    return 0;
}

int mount_cd(void) { return mount_drive(0); }

static int same_name(const char *input, const char *name) {
    while (*input && *name) {
        char c = *input++;
        if (c >= 'A' && c <= 'Z') c = (char)(c + 'a' - 'A');
        if (c != *name++) return 0;
    }
    return !*input && !*name;
}

/* Iterate the root; if wanted is supplied return its contiguous file extent. */
static int directory(const char *wanted, uint32_t *start, uint32_t *bytes,
                     void (*show)(const char *)) {
    for (uint64_t offset = 0; offset < root_bytes; offset += BLOCK) {
        if (!read_block(root_block + (uint32_t)(offset / BLOCK))) return -1;
        unsigned limit = root_bytes - offset < BLOCK ? (unsigned)(root_bytes - offset) : BLOCK;
        for (unsigned pos = 0; pos < limit;) {
            const uint8_t *p = block + pos;
            unsigned record = p[0];
            if (!record) break;
            if (record > limit-pos || record < 34 || !p[32] || p[32] > record-33) return -1;
            pos += record;
            if (p[32] == 1 && p[33] <= 1) continue;
            char name[256];
            unsigned n = 0;
            while (n < p[32] && p[33+n] != ';') {
                unsigned c = p[33+n];
                name[n++] = (char)(c >= 'A' && c <= 'Z' ? c + 32 : c);
            }
            name[n] = 0;
            if (!wanted) { show(name); continue; }
            if (!same_name(wanted, name)) continue;
            if (p[1] || (p[25] & 0x82) || p[26] || p[27]) return -1;
            *start = le32(p+2); *bytes = le32(p+10);
            return extent_ok(*start, *bytes) ? 1 : -1;
        }
    }
    return wanted ? 0 : 1;
}

void cd_directory(void (*show)(const char *), void (*error)(const char *)) {
    if (!mount_cd() || directory(NULL, NULL, NULL, show) < 0)
        error("Cannot read optical directory.");
}

void cd_list(void (*show)(const char *)) { cd_directory(show, show); }

void media_directory(void (*entry)(const char *), void (*error)(const char *)) {
    if (!mount_drive(1) || directory(NULL, NULL, NULL, entry) < 0)
        error("Open Install-Sever-App in Windows");
}

static enum cd_result load_from(unsigned device, const char *name, uint8_t *out,
                                unsigned capacity, unsigned *size) {
    if (*name == '/') ++name;
    uint32_t start = 0, bytes = 0;
    int found = mount_drive(device) ? directory(name, &start, &bytes, NULL) : -1;
    if (found != 1) return found == 0 ? CD_MISSING : CD_ERROR;
    if (bytes > capacity) return CD_TOO_LARGE;
    for (unsigned off = 0; off < bytes;) {
        if (!read_block(start + off / BLOCK)) return CD_ERROR;
        unsigned count = bytes - off < BLOCK ? bytes - off : BLOCK;
        for (unsigned i = 0; i < count; ++i) out[off + i] = block[i];
        off += count;
    }
    *size = bytes;
    return CD_OK;
}

enum cd_result cd_load(const char *name, uint8_t *out, unsigned capacity, unsigned *size) {
    return load_from(0, name, out, capacity, size);
}

enum cd_result media_load(const char *name, uint8_t *out, unsigned capacity, unsigned *size) {
    return load_from(1, name, out, capacity, size);
}

void cd_cat(const char *name, void (*show)(const char *)) {
    if (*name == '/') ++name;
    uint32_t start = 0, bytes = 0;
    int found = mount_cd() ? directory(name, &start, &bytes, show) : -1;
    if (found < 1) { show(found == 0 ? "File not found." : "Cannot read optical file."); return; }
    char text[96];
    unsigned pos = 0;
    uint32_t hash = 2166136261u;
    for (uint64_t off = 0; off < bytes; off += BLOCK) {
        if (!read_block(start + (uint32_t)(off/BLOCK))) { show("Read error."); return; }
        unsigned size = bytes-off < BLOCK ? (unsigned)(bytes-off) : BLOCK;
        for (unsigned i = 0; i < size; ++i) {
            uint8_t c = block[i];
            hash = (hash ^ c) * 16777619u;
            if (c == '\r') continue;
            if (c == '\n') { text[pos] = 0; show(text); pos = 0; continue; }
            unsigned copies = 1;
            if (c == '\t') { copies = 8 - pos % 8; c = ' '; }
            if (c < 32 || c > 126) { show("ASCII text files only."); return; }
            while (copies--) {
                if (pos == sizeof(text)-1) { text[pos] = 0; show(text); pos = 0; }
                text[pos++] = (char)c;
            }
        }
    }
    if (pos) { text[pos] = 0; show(text); }
    serial_text("SEVER NATIVE: CD FILE bytes="); serial_hex(bytes);
    serial_text(" fnv="); serial_hex(hash); serial_text("\r\n");
}
