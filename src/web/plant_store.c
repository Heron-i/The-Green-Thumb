/* Reading and writing the plant profile file (see plant_store.h).
 *
 * Purpose: the file I/O around plant_profile.c's text format, done the
 * crash-safe way: write a temporary, fsync, rename, fsync the folder. */
#include "plant_store.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define PATH_MAX_LEN 256
#define TEMP_SUFFIX  ".tmp"

/* "<dir>/<name>" into out. 1 if it fit. */
static int join_path(char out[PATH_MAX_LEN], const char *dir, const char *name)
{
    int written = snprintf(out, PATH_MAX_LEN, "%s/%s", dir, name);
    return written > 0 && written < PATH_MAX_LEN;
}

gt_status gt_plant_store_load(const char *dir, gt_plant_profile *out)
{
    if (dir == NULL || out == NULL) {
        return GT_ERR_INVAL;
    }
    char path[PATH_MAX_LEN];
    if (!join_path(path, dir, GT_PLANT_FILE_NAME)) {
        errno = ENAMETOOLONG;
        return GT_ERR_IO;
    }
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return GT_ERR_IO;
    }
    /* One byte more than any profile, to tell "too big" from "just fits". */
    char text[GT_PLANT_FILE_MAX + 1u];
    size_t length = 0;
    ssize_t got = 0;   /* ssize_t: a signed size, so -1 can mean an error */
    /* Invariant: text[0..length) holds the file's first length bytes. */
    while (length < sizeof text && (got = read(fd, text + length, sizeof text - length)) > 0) {
        length += (size_t)got;
    }
    int saved_errno = errno;
    close(fd);
    if (got < 0) {
        errno = saved_errno;
        return GT_ERR_IO;
    }
    if (length > GT_PLANT_FILE_MAX) {
        return GT_ERR_CORRUPT;
    }
    return gt_plant_profile_parse(text, length, out) == GT_OK ? GT_OK : GT_ERR_CORRUPT;
}

/* Write all `length` bytes of text to fd. 1 on success. */
static int write_all(int fd, const char *text, size_t length)
{
    size_t done = 0;
    /* Invariant: text[0..done) has been written. */
    while (done < length) {
        ssize_t wrote = write(fd, text + done, length - done);
        if (wrote < 0 && errno == EINTR) {
            continue;
        }
        if (wrote <= 0) {
            return 0;
        }
        done += (size_t)wrote;
    }
    return 1;
}

/* fsync the folder, so the rename itself is on disk. 1 on success. */
static int sync_dir(const char *dir)
{
    int fd = open(dir, O_RDONLY);
    if (fd < 0) {
        return 0;
    }
    int ok = fsync(fd) == 0;
    close(fd);
    return ok;
}

gt_status gt_plant_store_save(const char *dir, const gt_plant_profile *profile)
{
    if (dir == NULL || profile == NULL) {
        return GT_ERR_INVAL;
    }
    char text[GT_PLANT_FILE_MAX];
    size_t length = 0;
    if (gt_plant_profile_format(profile, text, sizeof text, &length) != GT_OK) {
        return GT_ERR_INVAL;
    }
    char path[PATH_MAX_LEN];
    char temp_path[PATH_MAX_LEN];
    if (!join_path(path, dir, GT_PLANT_FILE_NAME)
        || !join_path(temp_path, dir, GT_PLANT_FILE_NAME TEMP_SUFFIX)) {
        errno = ENAMETOOLONG;
        return GT_ERR_IO;
    }
    int fd = open(temp_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        return GT_ERR_IO;
    }
    int ok = write_all(fd, text, length) && fsync(fd) == 0;
    int saved_errno = errno;
    if (close(fd) != 0 && ok) {
        ok = 0;
        saved_errno = errno;
    }
    if (ok && rename(temp_path, path) != 0) {
        ok = 0;
        saved_errno = errno;
    }
    if (!ok) {
        unlink(temp_path);
        errno = saved_errno;
        return GT_ERR_IO;
    }
    /* The new file is in place; a failed folder fsync only risks the rename
     * not surviving a power cut, so it is reported but the file is kept. */
    return sync_dir(dir) ? GT_OK : GT_ERR_IO;
}
