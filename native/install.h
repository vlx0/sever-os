#ifndef SEVER_INSTALL_H
#define SEVER_INSTALL_H
#include "platform.h"

enum { APP_LIMIT = 4176, APP_SLOTS = 16, APP_BANK_SECTORS = 10,
       APP_SECTORS = APP_SLOTS * 2 * APP_BANK_SECTORS };
uint32_t disk_crc(const uint8_t *bytes, unsigned size);
int app_disk_available(void);
int app_sector(unsigned index, uint8_t bytes[512], int write);
int home_meta_read(unsigned index, uint8_t bytes[512]);
int home_meta_write(unsigned index, const uint8_t bytes[512]);
int valid_app(const uint8_t *image, unsigned size);
const char *install_app(const char *name, int removable);
void installed_list(void (*entry)(const char *), void (*error)(const char *));
enum cd_result installed_load(const char *name, uint8_t *out, unsigned *size);
void media_directory(void (*entry)(const char *), void (*error)(const char *));
enum cd_result media_load(const char *name, uint8_t *out, unsigned capacity, unsigned *size);
#endif
