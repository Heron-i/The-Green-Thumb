#ifndef SUPERVISOR_OPTIONS_H
#define SUPERVISOR_OPTIONS_H

/* supervisor_options: what supervisor_main reads from its command line,
 * and every path it builds from that for its children (Mechanism E).
 * Kept out of supervisor_main.c so it can be unit tested: no sockets, no
 * processes, just strings.
 *
 * Usage being parsed:
 *   [-i /dev/i2c-1] [-x light|soil]... [-N NOTIFY_STATE_DIR] [-W PORT]
 *   [-P PLANT_DIR] BIN_DIR LOG_DIR RUN_DIR */

/* Room for one built path ("/run/plantpi/storage.sock" ...), including its
 * ending '\0'. Socket paths must also fit in 108 bytes; bind() and the
 * children check that themselves. */
#define GT_SUP_PATH_MAX 256

/* The command-line choices. The strings point into argv (getopt's optarg
 * is a pointer into argv, not a copy), so argv must outlive this. */
typedef struct {
    const char *i2c_dev;      /* -i, default /dev/i2c-1 */
    int         skip_light;   /* -x light: 1 = don't start light_sensor */
    int         skip_soil;    /* -x soil:  1 = don't start soil_sensor */
    const char *bin_dir;      /* where the child programs are */
    const char *log_dir;      /* storage's log directory */
    const char *run_dir;      /* where the sockets go */
    const char *notify_state_dir; /* -N: plant_notify's own state directory
                                     (e.g. /var/lib/plantpi-notify); NULL =
                                     don't start the notifier */
    const char *web_port;     /* -W: the web dashboard's TCP port as typed
                                 (1..65535, checked); NULL = don't start it */
    const char *plant_dir;    /* -P: the dashboard's own folder for the plant
                                 profile (e.g. /var/lib/plantpi-web); NULL =
                                 the page can't save a plant. Used only with -W */
} gt_sup_options;

/* Every path and program name the children need, built once from the
 * three directories so the socket paths can't disagree. Each is a fixed
 * char array (not a pointer), so the struct owns its text. */
typedef struct {
    char sup_sock[GT_SUP_PATH_MAX];          /* <run>/sup.sock */
    char storage_sock[GT_SUP_PATH_MAX];      /* <run>/storage.sock */
    char hub_sock[GT_SUP_PATH_MAX];          /* <run>/hub.sock */
    char hub_state[GT_SUP_PATH_MAX];         /* <run>/hub.state (step 2, hub_state.h) */
    char storage_program[GT_SUP_PATH_MAX];   /* <bin>/storage_main */
    char hub_program[GT_SUP_PATH_MAX];       /* <bin>/hub_main */
    char light_program[GT_SUP_PATH_MAX];     /* <bin>/light_sensor */
    char soil_program[GT_SUP_PATH_MAX];      /* <bin>/soil_sensor */
    char notify_program[GT_SUP_PATH_MAX];    /* <bin>/plant_notify */
    char web_program[GT_SUP_PATH_MAX];       /* <bin>/web_server */
    char web_dir[GT_SUP_PATH_MAX];           /* <bin>/web: the page's files */
} gt_sup_paths;

/* Read the command line into *options. Resets getopt's position (optind)
 * first, so it can be called more than once (the tests do). getopt may
 * reorder argv. Returns 1 if the options make sense, 0 if not (unknown
 * option, -x with anything but light or soil, -W with anything but a port
 * 1..65535, or not exactly three directories; -N's and -P's directories
 * are not among the three). */
int gt_sup_parse_options(int argc, char **argv, gt_sup_options *options);

/* Fill every path in *paths from options' three directories. Returns 1 if
 * all of them fit in GT_SUP_PATH_MAX, 0 if any directory name is too long. */
int gt_sup_build_paths(const gt_sup_options *options, gt_sup_paths *paths);

#endif
