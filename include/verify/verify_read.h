#ifndef VERIFY_READ_H
#define VERIFY_READ_H

#include <stddef.h>
#include <stdint.h>
#include "storage_io.h"

/* Segment reading shared by the two offline readers, log_verify.c and
 * log_dump.c. Lives in log_verify.c; read-only, like both of them. */

/* Read the whole segment `name` into a new malloc'd buffer: *bytes_out is
 * NULL for an empty file, and the caller frees it either way. The file is
 * closed before returning.
 *   GT_OK, GT_ERR_IO (open, size or read failed) or GT_ERR_NOMEM.
 * *bytes_out and *len_out are untouched unless GT_OK. */
gt_status gt_verify_read_segment(const gt_file_ops *ops, void *ctx, const char *name,
                                 uint8_t **bytes_out, size_t *len_out);

#endif
