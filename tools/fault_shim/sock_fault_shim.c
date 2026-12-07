/* sock_fault_shim: cuts a running process's data-socket connection on
 * purpose, without killing anything, for SoakTargets.md C4's "disconnect"
 * injection (DESIGN.md Evaluation plan, Test tooling: the fault injector
 * "closes its socket (disconnect)"). Driven by tools/child_faults.sh
 * disconnect.
 *
 * Purpose: the unit tests (ICR, HSR, HSS) drop connections through the fake
 * socket layer (tests/fake_sock.h); this drops them in the real processes,
 * with no change to their code. Like storage_fault_shim.c it is a shared
 * library (.so) loaded with LD_PRELOAD, so the dynamic linker finds this
 * file's connect / send / recv / close before the C library's. Each wrapper
 * does its check, then passes the call on to the real function, found with
 * dlsym(RTLD_NEXT, ...) ("the next definition after this library").
 *
 * Which connections: only fds this process connect()ed to a socket whose
 * path ends in "hub.sock" (a sensor's link to the hub) or "storage.sock"
 * (the hub's link to storage). Everything else passes straight through:
 * the heartbeat datagrams to sup.sock (sendto, not wrapped), the sockets
 * the hub and storage accept(), files.
 *
 * Which process: the one whose program name (program_invocation_short_name,
 * e.g. "light_sensor", "soil_sensor", "hub_main") has a control file
 * GT_SOCK_FAULT_DIR/<name>. Under the supervisor every child inherits
 * LD_PRELOAD, so the shim is in all of them, but only the target has a
 * control file.
 *
 * The control file holds one line, "ID HOLD_MS" (e.g. "3 30000"). The
 * shim reads it on every send / recv on a watched fd. When ID differs
 * from the last one seen (the one in the file at start counts as seen),
 * that call is the injection:
 *   1. shutdown(fd, SHUT_RDWR) on the connection, then the real send /
 *      recv runs on it: send fails with EPIPE (MSG_NOSIGNAL, so no
 *      SIGPIPE), recv returns 0 ("peer closed"). The process sees exactly
 *      what a vanished peer looks like, and the peer sees end-of-file.
 *   2. For HOLD_MS after that (CLOCK_MONOTONIC), connect() to the same
 *      socket name fails with ECONNREFUSED, as if nobody were listening:
 *      a held outage. HOLD_MS 0 = a plain drop; the process may reconnect
 *      at once.
 * The script writes the file with a rename, so the shim never reads half
 * a line.
 *
 * Environment variables (all optional; with GT_SOCK_FAULT_DIR unset the
 * shim passes every call through):
 *   GT_SOCK_FAULT_DIR=/dir   where the control files are
 *   GT_FAULT_LOG=/path       one line per event, for the script:
 *     "shim_start proc=NAME control=yes|no seen_id=N"
 *     "injected id=N proc=NAME sock=hub.sock fd=F hold_ms=H t_us=W mono_us=M"
 *     "connect_refused id=N proc=NAME sock=hub.sock t_us=W"  (first per hold)
 *   t_us is wall-clock microseconds (the clock of every log line's first
 *   field, so the script can subtract the two); mono_us is CLOCK_MONOTONIC,
 *   which DESIGN.md asks the injector to log.
 *
 * Linux only (LD_PRELOAD, program_invocation_short_name). Single-threaded
 * targets only (the sensors and the hub); storage, which has two threads,
 * is never a target. Not part of make test: build it with `make fault_shim`. */
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

/* Pointer-to-function types for the real calls: each names the arguments
 * and return type of the C library function it will point at. socklen_t is
 * the integer type the socket calls use for address lengths; ssize_t is a
 * signed size, so it can hold a byte count or -1 for an error. */
typedef int (*connect_fn)(int, const struct sockaddr *, socklen_t);
typedef ssize_t (*send_fn)(int, const void *, size_t, int);
typedef ssize_t (*recv_fn)(int, void *, size_t, int);
typedef int (*close_fn)(int);

/* fds at or above this are never watched (the processes use a handful). */
#define WATCH_FD_MAX 1024

/* The real C library functions. Looked up in shim_init, or on first use if
 * a call arrives before it (another library's constructor may close a file
 * before ours runs). */
static connect_fn real_connect;
static send_fn    real_send;
static recv_fn    real_recv;
static close_fn   real_close;

/* Settings read once from the environment at load time. */
static char        control_path[512];   /* "" = this process is never a target */
static const char *fault_log;           /* GT_FAULT_LOG, or NULL */

/* watched_name[fd]: "hub.sock" or "storage.sock" while fd is a connection
 * this process made to that socket, NULL otherwise. */
static const char *watched_name[WATCH_FD_MAX];

/* The injection state. seen_id: the last control-file ID acted on.
 * hold_until_us / held_name: connect() to held_name is refused until this
 * CLOCK_MONOTONIC time. refused_logged: the current hold's first refusal
 * has been logged. */
static unsigned long seen_id;
static uint64_t      hold_until_us;
static const char   *held_name;
static int           refused_logged;

/* Load the real function `name`, or abort: without it every call would
 * crash later in a much more confusing way. */
static void *real_function(const char *name)
{
    void *found = dlsym(RTLD_NEXT, name);
    if (found == NULL) {
        fprintf(stderr, "sock_fault_shim: no real %s\n", name);
        abort();
    }
    return found;
}

/* Look up any real function not found yet. */
static void resolve_real_functions(void)
{
    if (real_connect == NULL) {
        real_connect = (connect_fn)real_function("connect");
    }
    if (real_send == NULL) {
        real_send = (send_fn)real_function("send");
    }
    if (real_recv == NULL) {
        real_recv = (recv_fn)real_function("recv");
    }
    if (real_close == NULL) {
        real_close = (close_fn)real_function("close");
    }
}

/* Microseconds on clock `clock_id` (CLOCK_REALTIME or CLOCK_MONOTONIC). */
static uint64_t clock_us(clockid_t clock_id)
{
    struct timespec now;
    clock_gettime(clock_id, &now);
    return (uint64_t)now.tv_sec * 1000000u + (uint64_t)now.tv_nsec / 1000u;
}

/* Append one line to GT_FAULT_LOG (if set). Its close goes to the real
 * function directly, so logging never passes through the wrappers. */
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
        /* nothing useful to do: the script will see the line missing */
    }
    real_close(log_fd);
}

/* Read "ID HOLD_MS" from the control file. 1 on success, 0 if there is no
 * file or it doesn't hold two numbers. */
static int read_control(unsigned long *id_out, unsigned long *hold_ms_out)
{
    if (control_path[0] == '\0') {
        return 0;
    }
    int control_fd = open(control_path, O_RDONLY | O_CLOEXEC);
    if (control_fd < 0) {
        return 0;
    }
    char text[64];
    ssize_t text_len = read(control_fd, text, sizeof text - 1);
    real_close(control_fd);
    if (text_len <= 0) {
        return 0;
    }
    text[text_len] = '\0';
    return sscanf(text, "%lu %lu", id_out, hold_ms_out) == 2;
}

/* __attribute__((constructor)) runs this when the library is loaded,
 * before the program's main(). */
__attribute__((constructor)) static void shim_init(void)
{
    resolve_real_functions();
    fault_log = getenv("GT_FAULT_LOG");
    const char *control_dir = getenv("GT_SOCK_FAULT_DIR");
    if (control_dir != NULL && control_dir[0] != '\0') {
        snprintf(control_path, sizeof control_path, "%s/%s", control_dir,
                 program_invocation_short_name);
    }
    /* The ID already in the file counts as seen, so a process started
     * after an injection doesn't repeat it. No file yet: ID 0 (the script
     * numbers injections from 1). */
    unsigned long hold_ms = 0;
    int has_control = read_control(&seen_id, &hold_ms);
    if (!has_control) {
        seen_id = 0;
    }
    char line[256];
    snprintf(line, sizeof line, "shim_start proc=%s control=%s seen_id=%lu\n",
             program_invocation_short_name, has_control ? "yes" : "no", seen_id);
    fault_log_line(line);
}

/* The watched socket name ("hub.sock" / "storage.sock") that `address`
 * points at, or NULL. struct sockaddr_un is the address of a Unix-domain
 * socket: sun_family (AF_UNIX) and sun_path, the socket file's path. */
static const char *watched_socket(const struct sockaddr *address, socklen_t address_len)
{
    static const char *const names[] = { "hub.sock", "storage.sock" };
    if (address == NULL || address->sa_family != AF_UNIX
        || address_len <= (socklen_t)offsetof(struct sockaddr_un, sun_path)) {
        return NULL;
    }
    const struct sockaddr_un *unix_address = (const struct sockaddr_un *)address;
    size_t path_len = strnlen(unix_address->sun_path, sizeof unix_address->sun_path);
    /* Invariant: no name before name_index ends the path. */
    for (size_t name_index = 0; name_index < sizeof names / sizeof names[0]; name_index++) {
        size_t name_len = strlen(names[name_index]);
        if (path_len >= name_len
            && memcmp(&unix_address->sun_path[path_len - name_len], names[name_index], name_len) == 0
            && (path_len == name_len || unix_address->sun_path[path_len - name_len - 1] == '/')) {
            return names[name_index];
        }
    }
    return NULL;
}

/* Called on every send / recv on a watched fd: if the control file has a
 * new ID, cut this connection and start the hold. */
static void maybe_inject(int fd)
{
    unsigned long control_id = 0;
    unsigned long hold_ms = 0;
    if (!read_control(&control_id, &hold_ms) || control_id == seen_id) {
        return;
    }
    seen_id = control_id;
    shutdown(fd, SHUT_RDWR);
    uint64_t mono_now = clock_us(CLOCK_MONOTONIC);
    hold_until_us = mono_now + (uint64_t)hold_ms * 1000u;
    held_name = watched_name[fd];
    refused_logged = 0;

    char line[256];
    snprintf(line, sizeof line,
             "injected id=%lu proc=%s sock=%s fd=%d hold_ms=%lu t_us=%" PRIu64 " mono_us=%" PRIu64 "\n",
             control_id, program_invocation_short_name, held_name, fd, hold_ms,
             clock_us(CLOCK_REALTIME), mono_now);
    fault_log_line(line);
}

int connect(int fd, const struct sockaddr *address, socklen_t address_len)
{
    resolve_real_functions();
    const char *name = watched_socket(address, address_len);
    if (name != NULL && name == held_name && clock_us(CLOCK_MONOTONIC) < hold_until_us) {
        if (!refused_logged) {
            char line[192];
            snprintf(line, sizeof line, "connect_refused id=%lu proc=%s sock=%s t_us=%" PRIu64 "\n",
                     seen_id, program_invocation_short_name, name, clock_us(CLOCK_REALTIME));
            fault_log_line(line);
            refused_logged = 1;
        }
        errno = ECONNREFUSED;
        return -1;
    }
    int result = real_connect(fd, address, address_len);
    if (result == 0 && name != NULL && fd >= 0 && fd < WATCH_FD_MAX) {
        watched_name[fd] = name;
    }
    return result;
}

ssize_t send(int fd, const void *buf, size_t len, int flags)
{
    resolve_real_functions();
    if (fd >= 0 && fd < WATCH_FD_MAX && watched_name[fd] != NULL) {
        maybe_inject(fd);
    }
    return real_send(fd, buf, len, flags);
}

ssize_t recv(int fd, void *buf, size_t len, int flags)
{
    resolve_real_functions();
    if (fd >= 0 && fd < WATCH_FD_MAX && watched_name[fd] != NULL) {
        maybe_inject(fd);
    }
    return real_recv(fd, buf, len, flags);
}

/* A closed fd number is reused for whatever is opened next (e.g. a socket
 * the hub accepts), so it stops being watched here. */
int close(int fd)
{
    resolve_real_functions();
    if (fd >= 0 && fd < WATCH_FD_MAX) {
        watched_name[fd] = NULL;
    }
    return real_close(fd);
}
