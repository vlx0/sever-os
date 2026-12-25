#include "accounts.h"
#include "install.h"

/* Local accounts and file ownership, stored in the last sectors of the home
   volume. Passwords are salted and stretched with iterated SHA-512; the
   security_capable and security_file_permission hooks are the only places
   that decide whether the current account may do something. */

struct accounts_block {
    uint8_t magic[8];
    uint32_t version, count;
    struct account accounts[ACCOUNT_MAX];
    uint8_t reserved[1024 - 16 - ACCOUNT_MAX * sizeof(struct account) - 4];
    uint32_t crc;
};
_Static_assert(sizeof(struct accounts_block) == 1024, "accounts block");

struct owners_block {
    uint8_t magic[8];
    uint32_t version, count;
    struct { uint32_t uid; uint16_t mode, reserved; } files[NOTE_FILES];
    uint8_t reserved[512 - 16 - NOTE_FILES * 8 - 4];
    uint32_t crc;
};
_Static_assert(sizeof(struct owners_block) == 512, "owners block");

static const uint8_t accounts_magic[8] = {'S','E','V','E','R','A','C','C'};
static const uint8_t owners_magic[8] = {'S','E','V','E','R','O','W','N'};

static struct account accounts[ACCOUNT_MAX];
static uint32_t file_owner[NOTE_FILES];
static uint16_t file_mode[NOTE_FILES];
static struct account *current;
static uint32_t denied;

static unsigned text_length(const char *s) {
    unsigned n = 0;
    while (s[n]) ++n;
    return n;
}

static void zero_bytes(void *p, unsigned n) {
    for (unsigned i = 0; i < n; ++i) ((uint8_t *)p)[i] = 0;
}

static char *put(char *p, const char *s) {
    while (*s) *p++ = *s++;
    return p;
}

static char *put_number(char *p, uint64_t value) {
    char buf[21];
    const char *s = decimal(value, buf);
    while (*s) *p++ = *s++;
    return p;
}

static int valid_name(const char *name) {
    unsigned n = 0;
    while (name[n]) {
        char c = name[n];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_')) return 0;
        if (++n >= ACCOUNT_NAME) return 0;
    }
    return n > 0;
}

static void hash_password(const uint8_t salt[16], const char *password, uint8_t out[32]) {
    struct sha512 h;
    uint8_t digest[64];
    unsigned length = text_length(password);
    sha512_init(&h);
    sha512_update(&h, salt, 16);
    sha512_update(&h, (const uint8_t *)password, length);
    sha512_final(&h, digest);
    for (unsigned round = 1; round < 4096; ++round) {
        sha512_init(&h);
        sha512_update(&h, digest, 64);
        sha512_update(&h, salt, 16);
        sha512_update(&h, (const uint8_t *)password, length);
        sha512_final(&h, digest);
    }
    for (unsigned i = 0; i < 32; ++i) out[i] = digest[i];
}

static int has_password(const struct account *a) {
    for (unsigned i = 0; i < 32; ++i) if (a->hash[i]) return 1;
    return 0;
}

static void set_password(struct account *a, const char *password) {
    zero_bytes(a->salt, sizeof(a->salt));
    zero_bytes(a->hash, sizeof(a->hash));
    if (!password[0]) return;
    uint64_t r = security_random();
    for (unsigned i = 0; i < 16; ++i) {
        if (i == 8) r = security_random();
        a->salt[i] = (uint8_t)(r >> ((i % 8) * 8));
    }
    hash_password(a->salt, password, a->hash);
}

int accounts_check(const struct account *a, const char *password) {
    if (!a || !a->used) return 0;
    if (!has_password(a)) return password[0] == 0;
    uint8_t candidate[32];
    hash_password(a->salt, password, candidate);
    uint8_t diff = 0;
    for (unsigned i = 0; i < 32; ++i) diff |= (uint8_t)(candidate[i] ^ a->hash[i]);
    return diff == 0;
}

static int accounts_save(void) {
    struct accounts_block block;
    zero_bytes(&block, sizeof(block));
    for (unsigned i = 0; i < 8; ++i) block.magic[i] = accounts_magic[i];
    block.version = 1;
    block.count = ACCOUNT_MAX;
    for (unsigned i = 0; i < ACCOUNT_MAX; ++i) block.accounts[i] = accounts[i];
    block.crc = disk_crc((const uint8_t *)&block, sizeof(block) - 4);
    const uint8_t *bytes = (const uint8_t *)&block;
    return home_meta_write(0, bytes) && home_meta_write(1, bytes + 512);
}

static int accounts_load(void) {
    struct accounts_block block;
    uint8_t *bytes = (uint8_t *)&block;
    if (!home_meta_read(0, bytes) || !home_meta_read(1, bytes + 512)) return 0;
    for (unsigned i = 0; i < 8; ++i) if (block.magic[i] != accounts_magic[i]) return 0;
    if (block.version != 1 || block.count != ACCOUNT_MAX) return 0;
    if (disk_crc(bytes, sizeof(block) - 4) != block.crc) return 0;
    for (unsigned i = 0; i < ACCOUNT_MAX; ++i) accounts[i] = block.accounts[i];
    return 1;
}

static int owners_save(void) {
    struct owners_block block;
    zero_bytes(&block, sizeof(block));
    for (unsigned i = 0; i < 8; ++i) block.magic[i] = owners_magic[i];
    block.version = 1;
    block.count = NOTE_FILES;
    for (unsigned i = 0; i < NOTE_FILES; ++i) {
        block.files[i].uid = file_owner[i];
        block.files[i].mode = file_mode[i];
    }
    block.crc = disk_crc((const uint8_t *)&block, sizeof(block) - 4);
    return home_meta_write(2, (const uint8_t *)&block);
}

static int owners_load(void) {
    struct owners_block block;
    if (!home_meta_read(2, (uint8_t *)&block)) return 0;
    for (unsigned i = 0; i < 8; ++i) if (block.magic[i] != owners_magic[i]) return 0;
    if (block.version != 1 || block.count != NOTE_FILES) return 0;
    if (disk_crc((const uint8_t *)&block, sizeof(block) - 4) != block.crc) return 0;
    for (unsigned i = 0; i < NOTE_FILES; ++i) {
        file_owner[i] = block.files[i].uid;
        file_mode[i] = block.files[i].mode;
    }
    return 1;
}

static void add_builtin(const char *name, uint32_t uid, int admin) {
    for (unsigned i = 0; i < ACCOUNT_MAX; ++i) {
        if (accounts[i].used) continue;
        zero_bytes(&accounts[i], sizeof(accounts[i]));
        for (unsigned k = 0; name[k]; ++k) accounts[i].name[k] = name[k];
        accounts[i].uid = uid;
        accounts[i].admin = admin ? 1 : 0;
        accounts[i].used = 1;
        return;
    }
}

void accounts_init(void) {
    zero_bytes(accounts, sizeof(accounts));
    for (unsigned i = 0; i < NOTE_FILES; ++i) {
        file_owner[i] = 0;
        file_mode[i] = FILE_MODE_PRIVATE;
    }
    add_builtin("admin", 0, 1);
    add_builtin("user", 1000, 0);
    accounts_load();
    owners_load();
    current = &accounts[0];
    for (unsigned i = 0; i < ACCOUNT_MAX; ++i)
        if (accounts[i].used && accounts[i].uid == 0) { current = &accounts[i]; break; }
}

struct account *accounts_current(void) { return current; }

struct account *accounts_find(const char *name) {
    for (unsigned i = 0; i < ACCOUNT_MAX; ++i) {
        if (!accounts[i].used) continue;
        const char *a = accounts[i].name, *b = name;
        while (*a && *a == *b) { ++a; ++b; }
        if (*a == *b) return &accounts[i];
    }
    return 0;
}

struct account *accounts_at(unsigned index) {
    return index < ACCOUNT_MAX && accounts[index].used ? &accounts[index] : 0;
}

unsigned accounts_count(void) {
    unsigned n = 0;
    for (unsigned i = 0; i < ACCOUNT_MAX; ++i) if (accounts[i].used) ++n;
    return n;
}

unsigned accounts_admins(void) {
    unsigned n = 0;
    for (unsigned i = 0; i < ACCOUNT_MAX; ++i) if (accounts[i].used && accounts[i].admin) ++n;
    return n;
}

uint32_t accounts_uid(void) { return current ? current->uid : 0; }
int accounts_is_admin(void) { return current && current->admin; }
uint32_t accounts_denied(void) { return denied; }

int accounts_add(const char *name, const char *password, int admin) {
    if (!valid_name(name) || accounts_find(name)) return 0;
    unsigned slot = ACCOUNT_MAX;
    uint32_t uid = 1000;
    for (unsigned i = 0; i < ACCOUNT_MAX; ++i) {
        if (accounts[i].used) {
            if (accounts[i].uid >= uid) uid = accounts[i].uid + 1;
        } else if (slot == ACCOUNT_MAX) slot = i;
    }
    if (slot == ACCOUNT_MAX) return 0;
    struct account *a = &accounts[slot];
    zero_bytes(a, sizeof(*a));
    for (unsigned i = 0; name[i]; ++i) a->name[i] = name[i];
    a->uid = uid;
    a->admin = admin ? 1 : 0;
    a->used = 1;
    set_password(a, password);
    accounts_save();
    return 1;
}

int accounts_login(const char *name, const char *password) {
    struct account *a = accounts_find(name);
    if (!a || !accounts_check(a, password)) { ++denied; return 0; }
    current = a;
    return 1;
}

void accounts_logout(void) {
    for (unsigned i = 0; i < ACCOUNT_MAX; ++i)
        if (accounts[i].used && accounts[i].uid == 0) { current = &accounts[i]; return; }
    current = &accounts[0];
}

int accounts_set_password(const char *old_password, const char *new_password) {
    if (!current || !new_password[0]) return 0;
    if (!accounts_check(current, old_password)) { ++denied; return 0; }
    set_password(current, new_password);
    accounts_save();
    return 1;
}

int security_capable(int capability) {
    if (capability == CAP_ADMIN && current && current->admin) return 1;
    ++denied;
    return 0;
}

static int access_for(const struct account *a, uint32_t owner, uint16_t mode, int want) {
    if (!a) return 0;
    if (a->admin) return 1;
    if (a->uid == owner) return 1;
    if ((want & ACCESS_READ) && (mode & MODE_OTHERS_READ)) return 1;
    if ((want & ACCESS_WRITE) && (mode & MODE_OTHERS_WRITE)) return 1;
    return 0;
}

int security_file_permission(uint32_t owner, uint16_t mode, int want) {
    if (access_for(current, owner, mode, want)) return 1;
    ++denied;
    return 0;
}

uint32_t accounts_file_owner(unsigned slot) { return slot < NOTE_FILES ? file_owner[slot] : 0; }
uint16_t accounts_file_mode(unsigned slot) { return slot < NOTE_FILES ? file_mode[slot] : 0; }

void accounts_set_file(unsigned slot, uint32_t owner, uint16_t mode) {
    if (slot >= NOTE_FILES) return;
    if (file_owner[slot] == owner && file_mode[slot] == mode) return;
    file_owner[slot] = owner;
    file_mode[slot] = mode;
    owners_save();
}

const char *accounts_name(uint32_t uid) {
    for (unsigned i = 0; i < ACCOUNT_MAX; ++i)
        if (accounts[i].used && accounts[i].uid == uid) return accounts[i].name;
    return "?";
}

void accounts_report(void (*show)(const char *)) {
    char line[96], *p = line;
    p = put(p, "Accounts: ");
    p = put_number(p, accounts_count());
    p = put(p, " accounts, ");
    p = put_number(p, accounts_admins());
    p = put(p, " admin, salted SHA-512, denied ");
    p = put_number(p, denied);
    *p = 0;
    show(line);
}

void accounts_selftest(void (*show)(const char *)) {
    unsigned passed = 0, failed = 0;
    struct account probe;
    zero_bytes(&probe, sizeof(probe));
    probe.uid = 4242;
    probe.used = 1;
    for (unsigned i = 0; i < 16; ++i) probe.salt[i] = (uint8_t)(i * 7 + 3);
    hash_password(probe.salt, "secret", probe.hash);
    if (accounts_check(&probe, "secret")) ++passed; else ++failed;
    if (!accounts_check(&probe, "wrong")) ++passed; else ++failed;
    if (!accounts_check(&probe, "")) ++passed; else ++failed;
    struct account regular, admin;
    zero_bytes(&regular, sizeof(regular));
    zero_bytes(&admin, sizeof(admin));
    regular.uid = 1000; regular.used = 1;
    admin.uid = 0; admin.admin = 1; admin.used = 1;
    if (access_for(&regular, 1000, FILE_MODE_PRIVATE, ACCESS_WRITE)) ++passed; else ++failed;
    if (!access_for(&regular, 0, FILE_MODE_PRIVATE, ACCESS_READ)) ++passed; else ++failed;
    if (access_for(&regular, 0, FILE_MODE_PUBLIC, ACCESS_READ)) ++passed; else ++failed;
    if (!access_for(&regular, 0, FILE_MODE_PUBLIC, ACCESS_WRITE)) ++passed; else ++failed;
    if (access_for(&admin, 1000, FILE_MODE_PRIVATE, ACCESS_WRITE)) ++passed; else ++failed;
    if (!access_for(0, 1000, FILE_MODE_PRIVATE, ACCESS_READ)) ++passed; else ++failed;
    show(failed ? "Accounts: FAIL" : "Accounts: OK");
    serial_text("SEVER NATIVE: ACCOUNTS passed=");
    serial_hex(passed);
    serial_text(" failed=");
    serial_hex(failed);
    serial_text("\r\n");
}
