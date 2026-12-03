/* Storage allocation: the memory side of the storage object (see
 * storage_internal.h).
 *
 * Purpose: make the storage object before open touches any file (the
 * pending buffer, the flush buffer, the lock and the "flush is due"
 * condition), and free all of it again, on close or after a failed open.
 * After gt_storage_alloc succeeds, storage owns ctx: freeing storage also
 * destroys it. */
#include "storage_internal.h"

#include <stdlib.h>

/* Declared in storage_internal.h: close and a failed open both use it. */
void gt_storage_free(gt_storage *storage)
{
    if (storage->handle >= 0) {
        storage->ops->close(storage->ctx, storage->handle);
    }
    if (storage->cond_ready) {
        pthread_cond_destroy(&storage->due_cond);
    }
    if (storage->lock_ready) {
        pthread_mutex_destroy(&storage->lock);
    }
    gt_pending_destroy(storage->pending);
    free(storage->flush_buf);
    storage->ops->destroy(storage->ctx);
    free(storage);
}

/* Make the condition variable on WAIT_CLOCK. A pthread_condattr_t holds
 * the options for pthread_cond_init and is only needed until then.
 * Returns 1 on success. */
static int init_due_cond(gt_storage *storage)
{
    pthread_condattr_t options;
    if (pthread_condattr_init(&options) != 0) {
        return 0;
    }
    int ok = 1;
#ifdef __linux__
    ok = pthread_condattr_setclock(&options, WAIT_CLOCK) == 0;
#endif
    ok = ok && pthread_cond_init(&storage->due_cond, &options) == 0;
    pthread_condattr_destroy(&options);
    return ok;
}

/* Declared in storage_internal.h. Done before any file is touched, so
 * running out of memory never leaves a half-made segment. */
gt_status gt_storage_alloc(const gt_file_ops *ops, void *ctx, size_t pending_capacity,
                           gt_storage **storage_out)
{
    gt_storage *storage = calloc(1, sizeof *storage);   /* calloc zeroes the struct */
    if (storage == NULL) {
        return GT_ERR_NOMEM;
    }
    storage->ops = ops;
    storage->ctx = ctx;
    storage->handle = -1;
    storage->capacity = pending_capacity != 0 ? pending_capacity : GT_PENDING_MAX_RECORDS;
    storage->pending = gt_pending_create(storage->capacity);   /* checks capacity * 24 fits */
    if (storage->pending != NULL) {
        storage->flush_buf = malloc(storage->capacity * GT_REC_SIZE);
    }
    if (storage->flush_buf != NULL && pthread_mutex_init(&storage->lock, NULL) == 0) {
        storage->lock_ready = 1;
        storage->cond_ready = init_due_cond(storage);
    }
    if (!storage->lock_ready || !storage->cond_ready) {
        gt_storage_free(storage);   /* also destroys ctx: storage owns it now */
        return GT_ERR_NOMEM;
    }
    *storage_out = storage;
    return GT_OK;
}

void gt_storage_close(gt_storage *storage)
{
    if (storage == NULL) {
        return;
    }
    gt_storage_free(storage);
}
