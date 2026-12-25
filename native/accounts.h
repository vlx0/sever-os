#ifndef SEVER_ACCOUNTS_H
#define SEVER_ACCOUNTS_H
#include "platform.h"

enum { ACCOUNT_MAX = 12, ACCOUNT_NAME = 16, ACCOUNT_SECTORS = 4 };
enum { ACCESS_READ = 1, ACCESS_WRITE = 2 };
enum { CAP_ADMIN = 1 };
enum { MODE_OTHERS_READ = 4, MODE_OTHERS_WRITE = 2 };
enum { FILE_MODE_PRIVATE = 0600, FILE_MODE_PUBLIC = 0644 };

struct account {
    char name[ACCOUNT_NAME];
    uint32_t uid;
    uint8_t admin, used;
    uint8_t salt[16];
    uint8_t hash[32];
};

void accounts_init(void);
struct account *accounts_current(void);
struct account *accounts_find(const char *name);
struct account *accounts_at(unsigned index);
unsigned accounts_count(void);
unsigned accounts_admins(void);
uint32_t accounts_uid(void);
int accounts_is_admin(void);
int accounts_add(const char *name, const char *password, int admin);
int accounts_login(const char *name, const char *password);
void accounts_logout(void);
int accounts_set_password(const char *old_password, const char *new_password);
int accounts_check(const struct account *account, const char *password);
int security_capable(int capability);
int security_file_permission(uint32_t owner, uint16_t mode, int want);
uint32_t accounts_denied(void);
uint32_t accounts_file_owner(unsigned slot);
uint16_t accounts_file_mode(unsigned slot);
void accounts_set_file(unsigned slot, uint32_t owner, uint16_t mode);
const char *accounts_name(uint32_t uid);
void accounts_report(void (*show)(const char *));
void accounts_selftest(void (*show)(const char *));
#endif
