/*
 * cartfile.h — small files on the cartridge storage via the firmware's services table
 */
#ifndef CARTFILE_H
#define CARTFILE_H
#include "a8mpe_abi.h"

#define CF_OK        0
#define CF_ERROR     (-1)
#define CF_NOTFOUND  (-4)
#define CF_EXISTS    (-7)

#define CF_MAXPATH   64

/* 0 if this firmware has no usable services table */
int cf_init(const a8_launch_t *desc);
/* both: exactly len bytes, len <= 4096 */
int cf_read(const char *path, uint8_t *buf, uint32_t len);
/* creates or replaces the file; the old one survives a failure. Creates missing folders. */
int cf_write(const char *path, const uint8_t *buf, uint32_t len);

#endif
