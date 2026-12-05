/* storage_args: storage_main's command line (see storage_args.h). */
#include <string.h>

#include "parse_num.h"
#include "storage.h"
#include "storage_args.h"
#include "storage_pending.h"

/* Read the optional "-n N", "-t T_SECONDS" and "-c CAP" pairs at the
 * front of argv into *args_out. *arg_base_out is the index of the first
 * argument after them. Returns 1 on success, 0 for a bad or repeated
 * option. */
static int parse_batch_options(int argc, char **argv, gt_storage_args *args_out,
                               int *arg_base_out)
{
    int seen_batch = 0, seen_age = 0, seen_cap = 0;
    int arg_index = 1;
    /* invariant: argv[1 .. arg_index - 1] are whole, valid option pairs */
    while (arg_index + 1 < argc && argv[arg_index][0] == '-') {
        const char *flag = argv[arg_index];
        int ok = 0;   /* stays 0 for an unknown or repeated option */
        if (strcmp(flag, "-n") == 0 && !seen_batch) {
            seen_batch = gt_parse_ulong(argv[arg_index + 1], 1, GT_PENDING_MAX_RECORDS,
                                        &args_out->batch_records);
            ok = seen_batch;
        } else if (strcmp(flag, "-t") == 0 && !seen_age) {
            seen_age = gt_parse_ulong(argv[arg_index + 1], 1, GT_BATCH_AGE_MAX_S,
                                      &args_out->batch_age_s);
            ok = seen_age;
        } else if (strcmp(flag, "-c") == 0 && !seen_cap) {
            seen_cap = gt_parse_ulong(argv[arg_index + 1], 1, GT_PENDING_MAX_RECORDS,
                                      &args_out->pending_capacity);
            ok = seen_cap;
        }
        if (!ok) {
            return 0;
        }
        arg_index += 2;
    }
    *arg_base_out = arg_index;
    return 1;
}

int gt_storage_parse_args(int argc, char **argv, gt_storage_args *args_out)
{
    args_out->batch_records = GT_BATCH_MAX_RECORDS;
    args_out->batch_age_s = GT_BATCH_MAX_AGE_S;
    args_out->pending_capacity = GT_PENDING_MAX_RECORDS;
    int arg_base = 1;
    if (!parse_batch_options(argc, argv, args_out, &arg_base) || argc - arg_base != 2) {
        return 0;
    }
    /* Checked after all options are read, so the order doesn't matter. */
    if (args_out->batch_records > args_out->pending_capacity) {
        return 0;
    }
    args_out->log_dir = argv[arg_base];
    args_out->sock_path = argv[arg_base + 1];
    return 1;
}

void gt_storage_print_usage(FILE *stream, const char *program)
{
    fprintf(stream,
            "usage: %s [-n N] [-t T_SECONDS] [-c CAP] /var/lib/plantpi /run/plantpi/storage.sock\n"
            "  N: flush at N records, 1..%u (default %u)\n"
            "  T: flush once the oldest record is T s old, 1..%u (default %u)\n"
            "  CAP: pending buffer size in records, 1..%u, at least N (default %u)\n",
            program, (unsigned)GT_PENDING_MAX_RECORDS, (unsigned)GT_BATCH_MAX_RECORDS,
            (unsigned)GT_BATCH_AGE_MAX_S, (unsigned)GT_BATCH_MAX_AGE_S,
            (unsigned)GT_PENDING_MAX_RECORDS, (unsigned)GT_PENDING_MAX_RECORDS);
}
