/* supervisor_options: the supervisor's command line and the paths built
 * from it (see supervisor_options.h).
 *
 * Purpose: everything supervisor_main needs to know before it touches a
 * socket or starts a child, kept apart so it can be tested without either.
 * Every path is built here once, so the socket paths the children are
 * given can't disagree with each other. */
#include "supervisor_options.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "parse_num.h"

#define PORT_MAX 65535ul

/* optind is getopt's global "next argv index". Setting it to 0 (not 1)
 * makes glibc's getopt fully start over: with 1 it keeps a hidden pointer
 * into the previous argv when the last parse stopped on a bad option, and
 * reads that stale memory on the next call (Valgrind, SUO-09 then SUO-10).
 * optarg is getopt's global pointer to the current option's value. */
int gt_sup_parse_options(int argc, char **argv, gt_sup_options *options)
{
    memset(options, 0, sizeof *options);
    options->i2c_dev = "/dev/i2c-1";
    optind = 0;

    int option;
    unsigned long port = 0;
    /* Invariant: every option before optind has been applied. */
    while ((option = getopt(argc, argv, "i:x:W:P:")) != -1) {
        if (option == 'i') {
            options->i2c_dev = optarg;
        } else if (option == 'P') {
            options->plant_dir = optarg;
        } else if (option == 'W' && gt_parse_ulong(optarg, 1, PORT_MAX, &port)) {
            options->web_port = optarg;   /* kept as text: it goes into the child's argv */
        } else if (option == 'x' && strcmp(optarg, "light") == 0) {
            options->skip_light = 1;
        } else if (option == 'x' && strcmp(optarg, "soil") == 0) {
            options->skip_soil = 1;
        } else {
            return 0;
        }
    }
    if (argc - optind != 3) {
        return 0;
    }
    options->bin_dir = argv[optind];
    options->log_dir = argv[optind + 1];
    options->run_dir = argv[optind + 2];
    return 1;
}

/* Build "<dir>/<name>" into `out`. snprintf returns the length the whole
 * text would have had, so a result of GT_SUP_PATH_MAX or more means it was
 * cut short. Returns 1 if it fit. */
static int join_path(char out[GT_SUP_PATH_MAX], const char *dir, const char *name)
{
    int length = snprintf(out, GT_SUP_PATH_MAX, "%s/%s", dir, name);
    return length > 0 && length < GT_SUP_PATH_MAX;
}

/* One path to build: "<dir>/<name>" written into `out`.
 * `char *` points at text that will be written to (a buffer in
 * gt_sup_paths); `const char *` points at text that is only read. */
typedef struct {
    char       *out;    /* one of the GT_SUP_PATH_MAX buffers in gt_sup_paths */
    const char *dir;    /* options->run_dir or options->bin_dir */
    const char *name;   /* the file name after the slash */
} path_join;

/* Build every path from the table below, in order, and stop at the first
 * that doesn't fit. The table is an array of path_join structs, each
 * written as { out, dir, name }; sizeof(whole array) / sizeof(one row)
 * counts its rows, so adding a row needs no other change. */
int gt_sup_build_paths(const gt_sup_options *options, gt_sup_paths *paths)
{
    const path_join joins[] = {
        { paths->sup_sock,        options->run_dir, "sup.sock" },
        { paths->storage_sock,    options->run_dir, "storage.sock" },
        { paths->hub_sock,        options->run_dir, "hub.sock" },
        { paths->hub_state,       options->run_dir, "hub.state" },
        { paths->storage_program, options->bin_dir, "storage_main" },
        { paths->hub_program,     options->bin_dir, "hub_main" },
        { paths->light_program,   options->bin_dir, "light_sensor" },
        { paths->soil_program,    options->bin_dir, "soil_sensor" },
        { paths->web_program,     options->bin_dir, "web_server" },
        { paths->web_dir,         options->bin_dir, "web" },
    };
    size_t join_count = sizeof joins / sizeof joins[0];
    /* Invariant: joins[0..join_index-1] were all built and fit. */
    for (size_t join_index = 0; join_index < join_count; join_index++) {
        const path_join *join = &joins[join_index];
        if (!join_path(join->out, join->dir, join->name)) {
            return 0;
        }
    }
    return 1;
}
