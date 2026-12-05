/* storage_fault_shim: makes the real storage_main's write() / fsync() fail
 * on purpose, for SoakTargets.md C1: "Injected write() / fsync() errors:
 * 100% logged (storage_write_error / fsync_error + storage_degraded), 0
 * silent losses", and the storage outage that fills a small test cap.
 *
 * Purpose: the unit tests (SFE, SBL) inject failures through the fake file
 * layer; this injects them into the real process, with no change to
 * storage's code. It is a shared library (.so) loaded with LD_PRELOAD:
 * the dynamic linker then finds this file's pwrite / pwrite64 / fsync
 * before the C library's (pwrite64 too, because a 32-bit build with
 * 64-bit file offsets calls that name instead), so storage's calls come here first. Each wrapper
 * either fails the call with EIO or passes it on to the real function,
 * which it looks up with dlsym(RTLD_NEXT, ...) ("the next definition after
 * this library", i.e. the C library's).
 *
 * Only segment files are touched: a call fails only when its fd's path
 * (read from /proc/self/fd/N) ends in ".bin". The socket, the locks, the
 * clean_shutdown marker and the directory fsync always pass through.
 *
 * Controlled by environment variables (all optional; with none set the
 * shim passes every call through, which is the negative control):
 *   GT_FAULT_MODE=write|fsync  which call the counter below applies to
 *   GT_FAULT_EVERY=K           fail every Kth such call on a segment
 *                              (K >= 2 keeps a retry pass from failing
 *                              too, so one injected failure = one error
 *                              line; call 1, the new segment's header,
 *                              then never fails)
 *   GT_FAULT_TORN=1            write mode: write the first half of the
 *                              bytes before failing (a torn write, which
 *                              storage must cut back on its next pass)
 *   GT_FAULT_FILE=/path        while this file exists, every segment
 *                              pwrite fails (the storage outage switch)
 *   GT_FAULT_LOG=/path         one line per injected failure, e.g.
 *                              "injected op=write n=12", plus a
 *                              "shim_start ..." line, so a script can
 *                              count what was injected
 *
 * Linux only (/proc, LD_PRELOAD). Not part of make test: build it with
 * `make fault_shim`, then run e.g.
 *   GT_FAULT_MODE=fsync GT_FAULT_EVERY=3 GT_FAULT_LOG=/tmp/x/faults.log \
 *   LD_PRELOAD=build/storage_fault_shim.so build/storage_main DIR SOCK */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

/* Pointer-to-function types for the real calls: each names the arguments
 * and return type of the C library function it will point at. */
typedef ssize_t (*pwrite_fn)(int, const void *, size_t, off_t);
typedef ssize_t (*pwrite64_fn)(int, const void *, size_t, off64_t);
typedef int (*fsync_fn)(int);

typedef enum { FAULT_NONE, FAULT_WRITE, FAULT_FSYNC } fault_mode;

/* Settings read once from the environment at load time. */
static fault_mode  mode = FAULT_NONE;
static unsigned long fail_every;        /* K; 0 = the counter never fails */
static int         torn_writes;
static const char *outage_file;          /* GT_FAULT_FILE, or NULL */
static const char *fault_log;            /* GT_FAULT_LOG, or NULL */

/* The real C library functions, looked up once in shim_init (before
 * main, so before storage starts its second thread). */
static pwrite_fn   real_pwrite;
static pwrite64_fn real_pwrite64;
static fsync_fn    real_fsync;

/* Calls of the chosen kind on segment files so far. atomic_ulong: safe to
 * count from storage's two threads at once. */
static atomic_ulong counted_calls;

/* Load the real function `name`, or abort: without it every call would
 * crash later in a much more confusing way. */
static void *real_function(const char *name)
{
    void *found = dlsym(RTLD_NEXT, name);
    if (found == NULL) {
        fprintf(stderr, "storage_fault_shim: no real %s\n", name);
        abort();
    }
    return found;
}

/* Append one line to GT_FAULT_LOG (if set). Uses open / write, which this
 * file doesn't wrap. */
static void fault_log_line(const char *line)
{
    if (fault_log == NULL) {
        return;
    }
    int log_fd = open(fault_log, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
    if (log_fd < 0) {
        return;
    }
    if (write(log_fd, line, strlen(line)) < 0) {
        /* nothing useful to do: the script will see a short count */
    }
    close(log_fd);
}

/* __attribute__((constructor)) runs this when the library is loaded,
 * before storage_main's main(). */
__attribute__((constructor)) static void shim_init(void)
{
    real_pwrite = (pwrite_fn)real_function("pwrite");
    real_pwrite64 = (pwrite64_fn)real_function("pwrite64");
    real_fsync = (fsync_fn)real_function("fsync");
    const char *mode_text = getenv("GT_FAULT_MODE");
    if (mode_text != NULL && strcmp(mode_text, "write") == 0) {
        mode = FAULT_WRITE;
    } else if (mode_text != NULL && strcmp(mode_text, "fsync") == 0) {
        mode = FAULT_FSYNC;
    }
    const char *every_text = getenv("GT_FAULT_EVERY");
    fail_every = every_text != NULL ? strtoul(every_text, NULL, 10) : 0;
    const char *torn_text = getenv("GT_FAULT_TORN");
    torn_writes = torn_text != NULL && strcmp(torn_text, "1") == 0;
    outage_file = getenv("GT_FAULT_FILE");
    fault_log = getenv("GT_FAULT_LOG");

    char line[256];
    snprintf(line, sizeof line, "shim_start mode=%s every=%lu torn=%d outage_file=%s\n",
             mode == FAULT_WRITE ? "write" : mode == FAULT_FSYNC ? "fsync" : "none",
             fail_every, torn_writes, outage_file != NULL ? outage_file : "none");
    fault_log_line(line);
}

/* 1 if fd is an open segment file (its path ends in ".bin"). */
static int is_segment(int fd)
{
    char link_path[64];
    char target[512];
    snprintf(link_path, sizeof link_path, "/proc/self/fd/%d", fd);
    ssize_t target_len = readlink(link_path, target, sizeof target - 1);
    if (target_len < 4) {
        return 0;
    }
    target[target_len] = '\0';
    return strcmp(&target[target_len - 4], ".bin") == 0;
}

/* 1 if GT_FAULT_FILE is set and that file exists right now. */
static int outage_on(void)
{
    struct stat file_info;
    return outage_file != NULL && stat(outage_file, &file_info) == 0;
}

/* Count one call of kind `call_mode` on a segment; 1 if the counter says
 * this one fails (every fail_every-th, when the mode matches). */
static int counter_says_fail(fault_mode call_mode, unsigned long *call_number_out)
{
    if (mode != call_mode || fail_every == 0) {
        return 0;
    }
    unsigned long call_number = atomic_fetch_add(&counted_calls, 1) + 1;
    *call_number_out = call_number;
    return call_number % fail_every == 0;
}

/* Log one injected failure and set errno to EIO, as a failing disk does. */
static void inject(const char *op, unsigned long call_number)
{
    char line[96];
    snprintf(line, sizeof line, "injected op=%s n=%lu\n", op, call_number);
    fault_log_line(line);
    errno = EIO;
}

/* Shared decision of pwrite / pwrite64: 1 if this write fails, with
 * *op_out naming why ("write_outage" while GT_FAULT_FILE exists, else
 * "write") and *call_number_out its count (0 for an outage). */
static int write_should_fail(int fd, unsigned long *call_number_out, const char **op_out)
{
    if (!is_segment(fd)) {
        return 0;
    }
    if (outage_on()) {
        *call_number_out = 0;
        *op_out = "write_outage";
        return 1;
    }
    *op_out = "write";
    return counter_says_fail(FAULT_WRITE, call_number_out);
}

ssize_t pwrite(int fd, const void *buf, size_t count, off_t offset)
{
    unsigned long call_number = 0;
    const char *op = "write";
    if (write_should_fail(fd, &call_number, &op)) {
        if (torn_writes && count > 1 && call_number != 0) {
            real_pwrite(fd, buf, count / 2, offset);   /* the torn half */
        }
        inject(op, call_number);
        return -1;
    }
    return real_pwrite(fd, buf, count, offset);
}

ssize_t pwrite64(int fd, const void *buf, size_t count, off64_t offset)
{
    unsigned long call_number = 0;
    const char *op = "write";
    if (write_should_fail(fd, &call_number, &op)) {
        if (torn_writes && count > 1 && call_number != 0) {
            real_pwrite64(fd, buf, count / 2, offset);   /* the torn half */
        }
        inject(op, call_number);
        return -1;
    }
    return real_pwrite64(fd, buf, count, offset);
}

int fsync(int fd)
{
    unsigned long call_number = 0;
    if (is_segment(fd) && counter_says_fail(FAULT_FSYNC, &call_number)) {
        inject("fsync", call_number);
        return -1;
    }
    return real_fsync(fd);
}
