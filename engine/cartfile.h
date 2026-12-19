/*
 * cartfile.h — files on the cartridge storage via the firmware's services table
 */
#ifndef CARTFILE_H
#define CARTFILE_H
#include "a8mpe_abi.h"

#define CF_OK        0
#define CF_ERROR     (-1)
#define CF_RANGE     (-3)
#define CF_NOTFOUND  (-4)
#define CF_EXISTS    (-7)

#define CF_MAXPATH   64

/* 0 if this firmware has no usable services table */
int cf_init(const a8_launch_t *desc);
/* exactly len bytes, len <= 4096; also possible while a file is being written */
int cf_read(const char *path, uint32_t offset, uint8_t *buf, uint32_t len);

/* Creates or replaces a file; the old one survives a failure. Creates missing folders.
 * Only one file at a time: cf_create, cf_append (len <= 4096) until 'size' bytes are
 * written, cf_commit. After an error the file is already cancelled. */
int  cf_create(const char *path, uint32_t size);
int  cf_append(const uint8_t *buf, uint32_t len);
int  cf_commit(void);
void cf_cancel(void);                   /* does nothing if no file is open */
/* all of it for a small file, len <= 4096 */
int  cf_write(const char *path, const uint8_t *buf, uint32_t len);

/* Reads up to max (<= 16) directory entries from entry number 'start' on. Returns their
 * number (less than max = end of the folder) or an error. */
int cf_list(const char *path, uint32_t start, a8_dirent_t *ent, uint32_t max);

#endif
