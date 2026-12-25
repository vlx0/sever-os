#include "install.h"

/* Each program has two independent banks. Flush the entire new payload before
   committing its header. A previous revision remains usable during an update. */
struct header {
    uint32_t magic, generation, size, crc;
    char name[32];
    uint8_t unused[460];
    uint32_t header_crc;
};
_Static_assert(sizeof(struct header) == 512 && offsetof(struct header, header_crc) == 508, "app header");
enum { APP_MAGIC = 0x31504153 };
static uint8_t offered[APP_LIMIT];

static int equal(const char *a, const char *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

static int normalize(const char *name, char out[32]) {
    unsigned i = 0;
    for (; i < 31 && name[i] && name[i] != '.'; ++i) {
        char c = name[i];
        if (c >= 'A' && c <= 'Z') c += 'a'-'A';
        if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') && c != '_' && c != '-') return 0;
        out[i] = c;
    }
    if (!i || i > 26) return 0;
    const char *ext = ".app";
    for (unsigned k = 0; k < 4; ++k) {
        char c = name[i+k];
        if (c >= 'A' && c <= 'Z') c += 'a'-'A';
        if (c != ext[k]) return 0;
        out[i+k] = c;
    }
    out[i+4] = 0;
    return !name[i+4];
}

static int header_state(struct header *h) {
    uint8_t *p = (uint8_t *)h;
    unsigned i = 0;
    while (i < sizeof(*h) && !p[i]) ++i;
    if (i == sizeof(*h)) return 0;
    char name[32];
    return h->magic == APP_MAGIC && h->generation && h->size > 16 && h->size <= APP_LIMIT &&
           !h->name[31] && normalize(h->name, name) && equal(name, h->name) &&
           disk_crc(p,508) == h->header_crc ? 1 : -1;
}

/* A negative result distinguishes a damaged directory entry from free space. */
static int newest(unsigned first, struct header *current, unsigned *bank) {
    struct header other;
    if (!app_sector(first,(uint8_t *)current,0) ||
        !app_sector(first+APP_BANK_SECTORS,(uint8_t *)&other,0)) return -1;
    int a = header_state(current), b = header_state(&other);
    if (a != 1 && b != 1) return a < 0 || b < 0 ? -1 : 0;
    if (a == 1 && b == 1 && (!equal(current->name,other.name) ||
                               current->generation == other.generation)) return -1;
    if (b == 1 && (a != 1 || other.generation > current->generation)) {
        *bank = first + APP_BANK_SECTORS;
        *current = other;
    } else *bank = first;
    return 1;
}

void installed_list(void (*entry)(const char *), void (*error)(const char *)) {
    if (!app_disk_available()) { error("Program disk unavailable."); return; }
    for (unsigned i=0; i<APP_SECTORS; i+=2*APP_BANK_SECTORS) {
        struct header h;
        unsigned bank;
        int state = newest(i, &h, &bank);
        if (state > 0) entry(h.name);
        if (state < 0) error("Cannot read program directory.");
    }
}

enum cd_result installed_load(const char *name, uint8_t *out, unsigned *size) {
    char canonical[32];
    if (!normalize(name, canonical)) return CD_MISSING;
    if (!app_disk_available()) return CD_ERROR;
    int damaged = 0;
    for (unsigned i=0; i<APP_SECTORS; i+=2*APP_BANK_SECTORS) {
        struct header h;
        unsigned bank;
        int state = newest(i, &h, &bank);
        if (state < 0) damaged = 1;
        if (state != 1 || !equal(canonical,h.name)) continue;
        for (unsigned offset=0; offset<h.size; offset+=512) {
            uint8_t block[512];
            if (!app_sector(bank+1+offset/512, block, 0)) return CD_ERROR;
            for (unsigned k=0; k<512 && offset+k<h.size; ++k) out[offset+k]=block[k];
        }
        if (disk_crc(out,h.size) != h.crc || !valid_app(out,h.size)) return CD_ERROR;
        *size = h.size;
        return CD_OK;
    }
    return damaged ? CD_ERROR : CD_MISSING;
}

static int write_checked(unsigned sector, uint8_t block[512]) {
    uint8_t check[512];
    if (!app_sector(sector,block,1) || !app_sector(sector,check,0)) return 0;
    for (unsigned i=0; i<512; ++i) if (block[i]!=check[i]) return 0;
    return 1;
}

const char *install_app(const char *name, int removable) {
    struct header h = {0};
    unsigned size = 0;
    if (!normalize(name,h.name)) return "Choose a Sever .app file.";
    enum cd_result read = removable ? media_load(name,offered,APP_LIMIT,&size) :
                                      cd_load(name,offered,APP_LIMIT,&size);
    if (read == CD_MISSING || read == CD_ERROR) return "Cannot read the source file.";
    if (read != CD_OK || !valid_app(offered,size)) return "Invalid Sever application.";
    if (!app_disk_available()) return "Program disk unavailable.";
    unsigned dest = APP_SECTORS;
    h.generation = 1;
    int damaged = 0;
    for (unsigned i=0; i<APP_SECTORS; i+=2*APP_BANK_SECTORS) {
        struct header old;
        unsigned bank;
        int state = newest(i, &old, &bank);
        if (state < 0) damaged = 1;
        if (!state && dest == APP_SECTORS) dest = i;
        if (state == 1 && equal(h.name,old.name)) {
            if (old.generation == UINT32_MAX) return "Program revision limit reached.";
            h.generation = old.generation+1;
            dest = bank == i ? i+APP_BANK_SECTORS : i;
            break;
        }
    }
    if (damaged && h.generation == 1) return "Cannot read program directory.";
    if (dest == APP_SECTORS) return "Program disk is full.";
    for (unsigned offset=0; offset<size; offset+=512) {
        uint8_t block[512] = {0};
        for (unsigned k=0; k<512 && offset+k<size; ++k) block[k]=offered[offset+k];
        if (!write_checked(dest+1+offset/512,block)) return "Cannot save program.";
    }
    h.magic = APP_MAGIC; h.size = size; h.crc = disk_crc(offered,size);
    h.header_crc = disk_crc((uint8_t *)&h,508);
    if (!write_checked(dest,(uint8_t *)&h)) return "Cannot commit program.";
    serial_text("SEVER INSTALL: SAVED "); serial_text(h.name); serial_text("\r\n");
    return NULL;
}
