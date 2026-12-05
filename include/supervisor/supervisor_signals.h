#ifndef SUPERVISOR_SIGNALS_H
#define SUPERVISOR_SIGNALS_H

/* supervisor_signals: the supervisor's signal handlers (Mechanism E, the
 * "self-pipe" wake-ups for supervisor_main's poll() loop).
 *
 * A signal handler may run at any moment, in the middle of other code, so
 * it does almost nothing: it writes one byte down a wake pipe
 * (supervisor_startup.h, step 4) and returns. The loop sees the byte and
 * does the real work: reaping (gt_sup_step) or starting the shutdown.
 *   SIGCHLD           -> child-exit pipe (a child exited or stopped)
 *   SIGTERM / SIGINT  -> stop pipe (systemctl stop, Ctrl-C)
 *   SIGPIPE           -> ignored, so a stray one can't kill the supervisor
 * Kept out of supervisor_main.c so tests/supervisor/test_sup_signals.c
 * can check them. Linux / POSIX only. */

/* Point the handlers at the two pipes' write ends and install them. No
 * SA_RESTART, so a signal makes poll() return at once with EINTR. Both
 * fds must stay open until gt_sup_clear_signal_fds. A negative fd makes
 * that handler write nothing. */
void gt_sup_install_signals(int child_exit_write_fd, int stop_write_fd);

/* Forget both write ends (set them to -1), so a late signal writes
 * nothing once the pipes are closed. The handlers stay installed. */
void gt_sup_clear_signal_fds(void);

#endif
