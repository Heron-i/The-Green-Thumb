/* Unit tests for storage_main's command line (src/storage/storage_args.c):
 * gt_storage_parse_args and gt_storage_print_usage.
 *
 * Purpose: prove the rules for "storage_main [-n N] [-t T_SECONDS] LOG_DIR
 * SOCK_PATH": the two paths are required; -n and -t are optional, in
 * either order, each at most once; N runs from 1 to the pending buffer's
 * size and T from 1 s to a day (the (N, T) experiment, PF-11); anything
 * else is refused so main prints the usage and exits 2. Also checks the
 * usage text states those ranges and defaults. Run under make test /
 * asan / memcheck. Implements SAR-01 through SAR-08.
 *
 * SAR-09 through SAR-14 add "-c CAP", the pending buffer's size in
 * records (SoakTargets.md C1: "Storage outage longer than the queue
 * (small test cap)"). It is optional, at most once, in any order with -n
 * and -t, and runs from 1 to the 1 MB default. N may not be larger than
 * CAP, because a batch bigger than the buffer could never fill and
 * storage_main relies on gt_storage_set_batch never failing. */
#include <stdio.h>
#include <string.h>

#include "check.h"
#include "storage.h"
#include "storage_args.h"
#include "storage_pending.h"

#define LOG_DIR   "/var/lib/plantpi"
#define SOCK_PATH "/run/plantpi/storage.sock"

/* sizeof(array) / sizeof(array[0]) is how many elements an array holds;
 * it is argc for a test's argv. */
#define ARG_COUNT(argv) ((int)(sizeof(argv) / sizeof((argv)[0])))

/* ---- SAR-01: two paths alone take the default (N, T) ---- */
static void test_sar01_defaults(void)
{
    char *argv[] = { "storage_main", LOG_DIR, SOCK_PATH };
    gt_storage_args args;
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(argv), argv, &args), 1);
    CHECK_EQ(args.batch_records, GT_BATCH_MAX_RECORDS);
    CHECK_EQ(args.batch_age_s, GT_BATCH_MAX_AGE_S);
    CHECK(strcmp(args.log_dir, LOG_DIR) == 0);
    CHECK(strcmp(args.sock_path, SOCK_PATH) == 0);
}

/* ---- SAR-02: -n and -t are read in either order ---- */
static void test_sar02_both_orders(void)
{
    char *n_first[] = { "storage_main", "-n", "8", "-t", "5", LOG_DIR, SOCK_PATH };
    char *t_first[] = { "storage_main", "-t", "5", "-n", "8", LOG_DIR, SOCK_PATH };
    gt_storage_args args;
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(n_first), n_first, &args), 1);
    CHECK_EQ(args.batch_records, 8);
    CHECK_EQ(args.batch_age_s, 5);
    CHECK(strcmp(args.sock_path, SOCK_PATH) == 0);
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(t_first), t_first, &args), 1);
    CHECK_EQ(args.batch_records, 8);
    CHECK_EQ(args.batch_age_s, 5);
}

/* ---- SAR-03: N runs from 1 to the pending buffer's size ---- */
static void test_sar03_n_range(void)
{
    char max_text[16];
    char over_text[16];
    snprintf(max_text, sizeof max_text, "%u", (unsigned)GT_PENDING_MAX_RECORDS);
    snprintf(over_text, sizeof over_text, "%u", (unsigned)GT_PENDING_MAX_RECORDS + 1u);
    char *one[] = { "storage_main", "-n", "1", LOG_DIR, SOCK_PATH };
    char *max[] = { "storage_main", "-n", max_text, LOG_DIR, SOCK_PATH };
    char *zero[] = { "storage_main", "-n", "0", LOG_DIR, SOCK_PATH };
    char *over[] = { "storage_main", "-n", over_text, LOG_DIR, SOCK_PATH };
    gt_storage_args args;
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(one), one, &args), 1);
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(max), max, &args), 1);
    CHECK_EQ(args.batch_records, GT_PENDING_MAX_RECORDS);
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(zero), zero, &args), 0);
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(over), over, &args), 0);
}

/* ---- SAR-04: T runs from 1 s to a day ---- */
static void test_sar04_t_range(void)
{
    char *day[] = { "storage_main", "-t", "86400", LOG_DIR, SOCK_PATH };
    char *zero[] = { "storage_main", "-t", "0", LOG_DIR, SOCK_PATH };
    char *over[] = { "storage_main", "-t", "86401", LOG_DIR, SOCK_PATH };
    gt_storage_args args;
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(day), day, &args), 1);
    CHECK_EQ(args.batch_age_s, GT_BATCH_AGE_MAX_S);
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(zero), zero, &args), 0);
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(over), over, &args), 0);
}

/* ---- SAR-05: a repeated option is refused ---- */
static void test_sar05_repeated(void)
{
    char *twice[] = { "storage_main", "-n", "8", "-n", "9", LOG_DIR, SOCK_PATH };
    gt_storage_args args;
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(twice), twice, &args), 0);
}

/* ---- SAR-06: an unknown option is refused ---- */
static void test_sar06_unknown(void)
{
    char *unknown[] = { "storage_main", "-x", "8", LOG_DIR, SOCK_PATH };
    gt_storage_args args;
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(unknown), unknown, &args), 0);
}

/* ---- SAR-07: anything but exactly two paths is refused ---- */
static void test_sar07_path_count(void)
{
    char *none[] = { "storage_main" };
    char *one[] = { "storage_main", LOG_DIR };
    char *three[] = { "storage_main", LOG_DIR, SOCK_PATH, "extra" };
    char *dangling[] = { "storage_main", LOG_DIR, SOCK_PATH, "-n" };
    gt_storage_args args;
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(none), none, &args), 0);
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(one), one, &args), 0);
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(three), three, &args), 0);
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(dangling), dangling, &args), 0);
}

/* ---- SAR-08: usage names the program, ranges and defaults ---- */
static void test_sar08_usage_text(void)
{
    /* tmpfile() opens a scratch FILE that is deleted when closed. */
    FILE *scratch = tmpfile();
    CHECK(scratch != NULL);
    if (scratch == NULL) {
        return;
    }
    gt_storage_print_usage(scratch, "storage_main");
    rewind(scratch);
    char text[512] = { 0 };
    size_t text_len = fread(text, 1, sizeof text - 1, scratch);
    fclose(scratch);
    CHECK(text_len > 0);
    CHECK(strstr(text, "usage: storage_main [-n N] [-t T_SECONDS] ") != NULL);
    CHECK(strstr(text, "N: flush at N records, 1..43690 (default 64)") != NULL);
    CHECK(strstr(text, "T: flush once the oldest record is T s old, 1..86400 (default 60)") != NULL);
}

/* ---- SAR-09: -c sets the buffer size; default is 1 MB ---- */
static void test_sar09_cap_default_and_set(void)
{
    char *plain[] = { "storage_main", LOG_DIR, SOCK_PATH };
    char *capped[] = { "storage_main", "-c", "200", LOG_DIR, SOCK_PATH };
    gt_storage_args args;
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(plain), plain, &args), 1);
    CHECK_EQ(args.pending_capacity, GT_PENDING_MAX_RECORDS);
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(capped), capped, &args), 1);
    CHECK_EQ(args.pending_capacity, 200);
    CHECK_EQ(args.batch_records, GT_BATCH_MAX_RECORDS);   /* -c leaves N and T alone */
    CHECK_EQ(args.batch_age_s, GT_BATCH_MAX_AGE_S);
    CHECK(strcmp(args.log_dir, LOG_DIR) == 0);
    CHECK(strcmp(args.sock_path, SOCK_PATH) == 0);
}

/* ---- SAR-10: -c is read in any order with -n and -t ---- */
static void test_sar10_cap_any_order(void)
{
    char *c_first[] = { "storage_main", "-c", "200", "-n", "8", "-t", "5", LOG_DIR, SOCK_PATH };
    char *c_middle[] = { "storage_main", "-n", "8", "-c", "200", "-t", "5", LOG_DIR, SOCK_PATH };
    char *c_last[] = { "storage_main", "-t", "5", "-n", "8", "-c", "200", LOG_DIR, SOCK_PATH };
    gt_storage_args args;
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(c_first), c_first, &args), 1);
    CHECK_EQ(args.pending_capacity, 200);
    CHECK_EQ(args.batch_records, 8);
    CHECK_EQ(args.batch_age_s, 5);
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(c_middle), c_middle, &args), 1);
    CHECK_EQ(args.pending_capacity, 200);
    CHECK_EQ(args.batch_records, 8);
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(c_last), c_last, &args), 1);
    CHECK_EQ(args.pending_capacity, 200);
    CHECK_EQ(args.batch_age_s, 5);
}

/* ---- SAR-11: CAP runs from 1 to the 1 MB default ---- */
static void test_sar11_cap_range(void)
{
    char max_text[16];
    char over_text[16];
    snprintf(max_text, sizeof max_text, "%u", (unsigned)GT_PENDING_MAX_RECORDS);
    snprintf(over_text, sizeof over_text, "%u", (unsigned)GT_PENDING_MAX_RECORDS + 1u);
    /* -n 1 so the smallest CAP isn't refused for being below the default N. */
    char *one[] = { "storage_main", "-n", "1", "-c", "1", LOG_DIR, SOCK_PATH };
    char *max[] = { "storage_main", "-c", max_text, LOG_DIR, SOCK_PATH };
    char *zero[] = { "storage_main", "-n", "1", "-c", "0", LOG_DIR, SOCK_PATH };
    char *over[] = { "storage_main", "-c", over_text, LOG_DIR, SOCK_PATH };
    char *not_number[] = { "storage_main", "-c", "lots", LOG_DIR, SOCK_PATH };
    gt_storage_args args;
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(one), one, &args), 1);
    CHECK_EQ(args.pending_capacity, 1);
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(max), max, &args), 1);
    CHECK_EQ(args.pending_capacity, GT_PENDING_MAX_RECORDS);
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(zero), zero, &args), 0);
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(over), over, &args), 0);
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(not_number), not_number, &args), 0);
}

/* ---- SAR-12: a repeated -c is refused ---- */
static void test_sar12_cap_repeated(void)
{
    char *twice[] = { "storage_main", "-c", "200", "-c", "300", LOG_DIR, SOCK_PATH };
    gt_storage_args args;
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(twice), twice, &args), 0);
}

/* ---- SAR-13: N larger than CAP is refused ---- */
static void test_sar13_batch_over_cap(void)
{
    char *equal[] = { "storage_main", "-n", "8", "-c", "8", LOG_DIR, SOCK_PATH };
    char *n_first[] = { "storage_main", "-n", "9", "-c", "8", LOG_DIR, SOCK_PATH };
    char *c_first[] = { "storage_main", "-c", "8", "-n", "9", LOG_DIR, SOCK_PATH };
    /* No -n: the default N (64) is larger than this CAP, so it is refused
     * too, rather than quietly shrinking N. */
    char *default_n[] = { "storage_main", "-c", "8", LOG_DIR, SOCK_PATH };
    gt_storage_args args;
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(equal), equal, &args), 1);
    CHECK_EQ(args.batch_records, 8);
    CHECK_EQ(args.pending_capacity, 8);
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(n_first), n_first, &args), 0);
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(c_first), c_first, &args), 0);
    CHECK_EQ(gt_storage_parse_args(ARG_COUNT(default_n), default_n, &args), 0);
}

/* ---- SAR-14: usage names -c, its range and default ---- */
static void test_sar14_usage_cap(void)
{
    FILE *scratch = tmpfile();
    CHECK(scratch != NULL);
    if (scratch == NULL) {
        return;
    }
    gt_storage_print_usage(scratch, "storage_main");
    rewind(scratch);
    char text[512] = { 0 };
    size_t text_len = fread(text, 1, sizeof text - 1, scratch);
    fclose(scratch);
    CHECK(text_len > 0);
    CHECK(strstr(text, "usage: storage_main [-n N] [-t T_SECONDS] [-c CAP] ") != NULL);
    CHECK(strstr(text, "CAP: pending buffer size in records, 1..43690, at least N (default 43690)") != NULL);
}

static const test_case_t tests[] = {
    { "SAR-01", "two paths alone take the default (N, T)", test_sar01_defaults },
    { "SAR-02", "-n and -t are read in either order", test_sar02_both_orders },
    { "SAR-03", "N runs from 1 to the buffer's size", test_sar03_n_range },
    { "SAR-04", "T runs from 1 s to a day", test_sar04_t_range },
    { "SAR-05", "a repeated option is refused", test_sar05_repeated },
    { "SAR-06", "an unknown option is refused", test_sar06_unknown },
    { "SAR-07", "anything but exactly two paths refused", test_sar07_path_count },
    { "SAR-08", "usage names program, ranges, defaults", test_sar08_usage_text },
    { "SAR-09", "-c sets the buffer size; default is 1 MB", test_sar09_cap_default_and_set },
    { "SAR-10", "-c is read in any order with -n and -t", test_sar10_cap_any_order },
    { "SAR-11", "CAP runs from 1 to the 1 MB default", test_sar11_cap_range },
    { "SAR-12", "a repeated -c is refused", test_sar12_cap_repeated },
    { "SAR-13", "N larger than CAP is refused", test_sar13_batch_over_cap },
    { "SAR-14", "usage names -c, its range and default", test_sar14_usage_cap },
};

int main(void) { return RUN_TESTS(tests); }
