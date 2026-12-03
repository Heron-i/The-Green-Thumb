/* Storage active segment: opening or durably creating the segment new
 * records go to (see storage_internal.h).
 *
 * Purpose: open uses it for the active segment (steps 4 and 5 of
 * gt_storage_open_ops), and rollover uses gt_storage_create_segment for
 * each new day's. A new segment gets its header, then fsync, then
 * fsync_dir, so it can't vanish in a power cut. All file access goes
 * through the gt_file_ops seam (storage_io.h), so tests run on
 * tests/fake_file.h. */
#include "storage_internal.h"

#include <string.h>

/* Declared in storage_internal.h: open and rollover both use it. On GT_OK
 * *handle_out is the open segment; on failure no handle is left open, so
 * a caller's current segment is never disturbed. If a file of that name
 * is already there (a half-made one from an earlier failure), it is
 * reused and its header rewritten. */
gt_status gt_storage_create_segment(const gt_file_ops *ops, void *ctx, const char *name,
                                    uint64_t now_us, int *handle_out)
{
    int handle = -1;
    if (ops->open(ctx, name, GT_FILE_CREATE, &handle) != GT_OK) {
        return GT_ERR_IO;
    }
    const gt_seg_header header = { .created_at_us = now_us };
    uint8_t header_bytes[GT_SEG_HEADER_SZ];
    if (gt_seg_header_encode(&header, header_bytes) != GT_OK
        || ops->pwrite(ctx, handle, 0, header_bytes, sizeof header_bytes) != GT_OK
        || ops->fsync(ctx, handle) != GT_OK
        || ops->fsync_dir(ctx) != GT_OK) {
        ops->close(ctx, handle);
        return GT_ERR_IO;
    }
    *handle_out = handle;
    return GT_OK;
}

/* Open the existing segment `name`; *size_out is its length, where the
 * next append goes. On failure no handle is left open. */
static gt_status open_existing(const gt_file_ops *ops, void *ctx, const char *name,
                               int *handle_out, uint64_t *size_out)
{
    int handle = -1;
    if (ops->open(ctx, name, 0, &handle) != GT_OK) {
        return GT_ERR_IO;
    }
    if (ops->size(ctx, handle, size_out) != GT_OK) {
        ops->close(ctx, handle);
        return GT_ERR_IO;
    }
    *handle_out = handle;
    return GT_OK;
}

/* Declared in storage_internal.h. An existing segment is appended to at
 * its end; a new one is made with gt_storage_create_segment and appended
 * to after its header. */
gt_status gt_storage_open_active(gt_storage *storage, const char *name, int create,
                                 uint64_t now_us)
{
    int handle = -1;
    gt_status status = create
        ? gt_storage_create_segment(storage->ops, storage->ctx, name, now_us, &handle)
        : open_existing(storage->ops, storage->ctx, name, &handle, &storage->committed_offset);
    if (status != GT_OK) {
        return GT_ERR_IO;
    }
    if (create) {
        storage->committed_offset = GT_SEG_HEADER_SZ;
    }
    storage->handle = handle;
    memcpy(storage->active_name, name, GT_FILE_NAME_MAX);
    return GT_OK;
}
