#ifndef PK_ZIP_H
#define PK_ZIP_H
#include <stdint.h>
int pk_zip_open(const char *path, int64_t *offset, int64_t *size);
int pk_zip_list(const char *path, void (*add)(const char *, unsigned char, void *), void *opaque);
#endif
