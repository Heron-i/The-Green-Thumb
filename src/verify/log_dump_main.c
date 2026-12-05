/* log_dump: print a storage log directory as CSV, one line per record
 * (SoakTargets.md L3: the PF-23 check on the Pi reads the stored times).
 *
 * Purpose: show what log_verify only counts. The work is gt_dump_dir_ops
 * (src/verify/log_dump.c, tested by tests/verify/test_log_dump.c); this
 * file only opens the directory, prints each line and says where the dump
 * stopped. It only reads, so it can't change the evidence.
 *
 * Output on stdout: a header line, then one line per record, oldest first:
 *   segment,seq,type,sensor,timestamp_us,value
 *   log-20261205.bin,0,DATA,light,1764892800123456,412
 * and on stderr a summary, e.g. "log_dump: segments=1 records=250". Run it
 * with storage stopped for a whole log: while storage writes, the newest
 * segment may end in a half-written record, which stops the dump there
 * (every record before it is still printed) and adds a line like
 *   log_dump: stopped at partial_tail segment=log-20261205.bin offset=6016
 * Exit status: 0 the whole log was printed, 1 the dump stopped early,
 * 2 the directory could not be read or the arguments are wrong.
 *
 * Usage: log_dump /var/lib/plantpi */
#include <stdio.h>

#include "log_dump.h"
#include "storage_io.h"

/* The emit callback: one line on stdout. */
static void print_line(void *emit_ctx, const char *line)
{
    (void)emit_ctx;
    printf("%s\n", line);
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s /var/lib/plantpi   (run with storage stopped for a whole log)\n",
                argv[0]);
        return 2;
    }
    const char *log_dir = argv[1];
    const gt_file_ops *ops = NULL;
    void *ctx = NULL;
    if (gt_file_ops_linux(log_dir, &ops, &ctx) != GT_OK) {
        fprintf(stderr, "log_dump: can't open %s\n", log_dir);
        return 2;
    }
    printf("%s\n", GT_DUMP_CSV_HEADER);
    gt_dump_report report;
    gt_status status = gt_dump_dir_ops(ops, ctx, print_line, NULL, &report);
    ops->destroy(ctx);
    if (status != GT_OK) {
        fprintf(stderr, "log_dump: can't read %s (status %d)\n", log_dir, (int)status);
        return 2;
    }
    fprintf(stderr, "log_dump: segments=%lu records=%llu\n", (unsigned long)report.segments,
            (unsigned long long)report.records);
    if (report.failure != NULL) {
        fprintf(stderr, "log_dump: stopped at %s segment=%s offset=%llu\n", report.failure,
                report.failed_segment, (unsigned long long)report.failed_offset);
        return 1;
    }
    return 0;
}
