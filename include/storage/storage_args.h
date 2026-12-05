#ifndef STORAGE_ARGS_H
#define STORAGE_ARGS_H

/* storage_args: storage_main's command line,
 *   storage_main [-n N] [-t T_SECONDS] [-c CAP] LOG_DIR SOCK_PATH
 * -n and -t set when a flush is due, so DESIGN.md's (N, T) experiment runs
 * on one build (PF-11). -c shrinks the pending buffer below its 1 MB
 * default, so the "outage longer than the queue (small test cap)" test
 * fills it in seconds instead of hours (SoakTargets.md C1). Nothing here
 * prints except gt_storage_print_usage. */
#include <stdio.h>

/* The largest -t: a day. Longer would only hold records in memory past
 * DESIGN.md's commit-latency target for no gain. */
#define GT_BATCH_AGE_MAX_S 86400u

/* What the command line asked for. The two paths point into argv. */
typedef struct {
    unsigned long batch_records;   /* N: flush at this many records */
    unsigned long batch_age_s;     /* T: flush once the oldest record is this old */
    unsigned long pending_capacity; /* CAP: records the pending buffer holds */
    const char   *log_dir;
    const char   *sock_path;
} gt_storage_args;

/* Read argv into *args_out: optional "-n N", "-t T_SECONDS" and "-c CAP"
 * pairs first, in any order and each at most once (defaults
 * GT_BATCH_MAX_RECORDS, GT_BATCH_MAX_AGE_S and GT_PENDING_MAX_RECORDS),
 * then exactly two paths. N and CAP run from 1 to GT_PENDING_MAX_RECORDS,
 * T from 1 to GT_BATCH_AGE_MAX_S, and N may not be larger than CAP (the
 * default N too: "-c 8" alone is refused), since a batch bigger than the
 * buffer could never fill. Returns 1 on success, 0 for anything else (then
 * print the usage and exit 2). */
int gt_storage_parse_args(int argc, char **argv, gt_storage_args *args_out);

/* Print the usage line and the N and T ranges and defaults to `stream`
 * (FILE is C's buffered file handle; main passes stderr). */
void gt_storage_print_usage(FILE *stream, const char *program);

#endif
