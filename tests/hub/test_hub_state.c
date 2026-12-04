/* Unit tests for the hub's saved per-sensor state (src/hub/hub_state.c):
 * gt_hub_state_encode / _decode (HSE) and gt_hub_state_write / _read (HSF).
 *
 * Purpose: prove the 56-byte hub.state encoding (hub_state.h) keeps every
 * field a restarted hub needs to judge each sensor's next counter (step 2
 * of SoakTargets.md's lost-reading paths), that a file from another build
 * or a damaged one is refused instead of giving the hub a wrong baseline,
 * and that the file is replaced whole (temp file + rename), never left
 * half written. The HSF tests use their own mkdtemp directory under /tmp
 * and remove it after. Run under make test / asan / memcheck. Implements
 * HSE-01 through HSE-03 and HSF-01 through HSF-04.
 *
 * What these tests cannot prove: that a kill -9 mid-write leaves the old
 * file (rename's guarantee, not something a test can time), or the hub
 * using the file (HAC, HRD). */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "check.h"
#include "hub_state.h"
#include "log_record.h"

/* A state with a different, recognisable value in every field: light known
 * with data, soil known with no DATA yet. */
static gt_hub_state sample_state(void)
{
    gt_hub_state state;
    memset(&state, 0, sizeof state);
    state.sensors[GT_SENSOR_LIGHT] = (gt_hub_sensor_state){
        .known = 1, .expected_counter = 0x01020304u, .has_data = 1,
        .last_data_us = 1700000000000000ull, .last_seen_us = 1700000000500000ull };
    state.sensors[GT_SENSOR_SOIL] = (gt_hub_sensor_state){
        .known = 1, .expected_counter = 61, .has_data = 0,
        .last_data_us = 0, .last_seen_us = 1700000000900000ull };
    return state;
}

/* ---- HSE-01: a state survives encode then decode ----
 * Every field comes back. The bytes follow the layout in hub_state.h:
 * magic and version first, light's flags at 4 (known | has_data = 3) and
 * its counter little-endian at 8, soil's flags at 28 (known only = 1), and
 * the CRC at 52 over bytes 0-51. Index 0 decodes as all zero. */
static void test_hse01_round_trip(void)
{
    const gt_hub_state original = sample_state();
    uint8_t bytes[GT_HUB_STATE_SIZE];
    CHECK_EQ(gt_hub_state_encode(&original, bytes), GT_OK);

    CHECK_EQ(bytes[0], GT_HUB_STATE_MAGIC);
    CHECK_EQ(bytes[1], GT_HUB_STATE_VERSION);
    CHECK_EQ(bytes[4], 3);
    CHECK_EQ(bytes[8], 0x04);
    CHECK_EQ(bytes[11], 0x01);
    CHECK_EQ(bytes[28], 1);
    uint32_t stored_crc = (uint32_t)bytes[52] | (uint32_t)bytes[53] << 8
                        | (uint32_t)bytes[54] << 16 | (uint32_t)bytes[55] << 24;
    CHECK(stored_crc == gt_crc32(bytes, 52));

    gt_hub_state decoded;
    memset(&decoded, 0x5A, sizeof decoded);
    CHECK_EQ(gt_hub_state_decode(bytes, &decoded), GT_OK);
    /* Invariant: sensors[GT_SENSOR_LIGHT..sensor_id-1] matched the original. */
    for (int sensor_id = GT_SENSOR_LIGHT; sensor_id <= GT_SENSOR_SOIL; sensor_id++) {
        const gt_hub_sensor_state *want = &original.sensors[sensor_id];
        const gt_hub_sensor_state *got = &decoded.sensors[sensor_id];
        CHECK_EQ(got->known, want->known);
        CHECK(got->expected_counter == want->expected_counter);
        CHECK_EQ(got->has_data, want->has_data);
        CHECK(got->last_data_us == want->last_data_us);
        CHECK(got->last_seen_us == want->last_seen_us);
    }
    CHECK_EQ(decoded.sensors[GT_SENSOR_ALL].known, 0);
    CHECK(decoded.sensors[GT_SENSOR_ALL].expected_counter == 0);
}

/* ---- HSE-02: a bad magic, version or CRC is refused ----
 * Each damaged copy is GT_ERR_CORRUPT and leaves the state untouched
 * (pre-filled with a pattern, compared with memcmp). */
static void test_hse02_bad_bytes_refused(void)
{
    const gt_hub_state original = sample_state();
    uint8_t good[GT_HUB_STATE_SIZE];
    CHECK_EQ(gt_hub_state_encode(&original, good), GT_OK);

    uint8_t bad_magic[GT_HUB_STATE_SIZE];
    uint8_t bad_version[GT_HUB_STATE_SIZE];
    uint8_t bad_crc[GT_HUB_STATE_SIZE];
    memcpy(bad_magic, good, sizeof good);
    memcpy(bad_version, good, sizeof good);
    memcpy(bad_crc, good, sizeof good);
    bad_magic[0] = GT_REC_MAGIC;
    bad_version[1] = GT_HUB_STATE_VERSION + 1;
    bad_crc[8] ^= 0x01;   /* light's counter, one bit flipped */

    gt_hub_state decoded;
    gt_hub_state pattern;
    memset(&pattern, 0x5A, sizeof pattern);
    memcpy(&decoded, &pattern, sizeof decoded);
    CHECK_EQ(gt_hub_state_decode(bad_magic, &decoded), GT_ERR_CORRUPT);
    CHECK_EQ(gt_hub_state_decode(bad_version, &decoded), GT_ERR_CORRUPT);
    CHECK_EQ(gt_hub_state_decode(bad_crc, &decoded), GT_ERR_CORRUPT);
    CHECK(memcmp(&decoded, &pattern, sizeof decoded) == 0);
}

/* ---- HSE-03: NULL arguments are rejected ----
 * GT_ERR_INVAL, and encode leaves `out` untouched. */
static void test_hse03_null_args(void)
{
    const gt_hub_state state = sample_state();
    uint8_t bytes[GT_HUB_STATE_SIZE];
    uint8_t pattern[GT_HUB_STATE_SIZE];
    memset(pattern, 0x5A, sizeof pattern);
    memcpy(bytes, pattern, sizeof bytes);
    gt_hub_state decoded;

    CHECK_EQ(gt_hub_state_encode(NULL, bytes), GT_ERR_INVAL);
    CHECK_EQ(gt_hub_state_encode(&state, NULL), GT_ERR_INVAL);
    CHECK(memcmp(bytes, pattern, sizeof bytes) == 0);
    CHECK_EQ(gt_hub_state_decode(NULL, &decoded), GT_ERR_INVAL);
    CHECK_EQ(gt_hub_state_decode(bytes, NULL), GT_ERR_INVAL);
}

/* One file test's directory and the state path in it. */
typedef struct {
    char dir[32];     /* "/tmp/gt-hsf-XXXXXX", the X's filled in by mkdtemp */
    char path[64];    /* dir + "/hub.state" */
    char tmp[72];     /* path + ".tmp", which must never be left behind */
} state_dir;

/* Make a fresh directory. Returns 1 on success. */
static int state_dir_init(state_dir *fixture)
{
    strcpy(fixture->dir, "/tmp/gt-hsf-XXXXXX");
    if (mkdtemp(fixture->dir) == NULL) {
        return 0;
    }
    snprintf(fixture->path, sizeof fixture->path, "%s/hub.state", fixture->dir);
    snprintf(fixture->tmp, sizeof fixture->tmp, "%s.tmp", fixture->path);
    return 1;
}

/* Remove both files (if there) and the directory. */
static void state_dir_remove(const state_dir *fixture)
{
    unlink(fixture->path);
    unlink(fixture->tmp);
    rmdir(fixture->dir);
}

/* ---- HSF-01: a written state reads back ----
 * write then read gives back every field, and the file is exactly
 * GT_HUB_STATE_SIZE bytes. */
static void test_hsf01_write_then_read(void)
{
    state_dir fixture;
    CHECK(state_dir_init(&fixture));
    const gt_hub_state original = sample_state();

    CHECK_EQ(gt_hub_state_write(fixture.path, &original), GT_OK);
    struct stat file_info;
    CHECK_EQ(stat(fixture.path, &file_info), 0);
    CHECK_EQ(file_info.st_size, GT_HUB_STATE_SIZE);
    gt_hub_state loaded;
    CHECK_EQ(gt_hub_state_read(fixture.path, &loaded), GT_OK);
    CHECK(loaded.sensors[GT_SENSOR_LIGHT].expected_counter == 0x01020304u);
    CHECK(loaded.sensors[GT_SENSOR_LIGHT].last_data_us == 1700000000000000ull);
    CHECK_EQ(loaded.sensors[GT_SENSOR_SOIL].known, 1);
    CHECK_EQ(loaded.sensors[GT_SENSOR_SOIL].has_data, 0);

    state_dir_remove(&fixture);
}

/* ---- HSF-02: a second write replaces the first ----
 * The hub writes after every message: the newest state wins, and the
 * temporary file is renamed away each time, never left behind. */
static void test_hsf02_second_write_wins(void)
{
    state_dir fixture;
    CHECK(state_dir_init(&fixture));
    gt_hub_state state = sample_state();

    CHECK_EQ(gt_hub_state_write(fixture.path, &state), GT_OK);
    state.sensors[GT_SENSOR_LIGHT].expected_counter = 77;
    CHECK_EQ(gt_hub_state_write(fixture.path, &state), GT_OK);
    gt_hub_state loaded;
    CHECK_EQ(gt_hub_state_read(fixture.path, &loaded), GT_OK);
    CHECK(loaded.sensors[GT_SENSOR_LIGHT].expected_counter == 77);
    CHECK_EQ(access(fixture.tmp, F_OK), -1);

    state_dir_remove(&fixture);
}

/* Overwrite `path` with `size` bytes copied from `bytes`. Returns 1 on
 * success. */
static int replace_file(const char *path, const uint8_t *bytes, size_t size)
{
    FILE *file = fopen(path, "wb");
    if (file == NULL) {
        return 0;
    }
    size_t written = fwrite(bytes, 1, size, file);
    return fclose(file) == 0 && written == size;
}

/* ---- HSF-03: missing, damaged and short files are refused ----
 * No file (a fresh supervisor run) is GT_ERR_IO with errno ENOENT, so the
 * hub can tell it from a real error. A file with one byte changed, or cut
 * short, is GT_ERR_CORRUPT. *state is untouched every time. */
static void test_hsf03_missing_damaged_short(void)
{
    state_dir fixture;
    CHECK(state_dir_init(&fixture));
    gt_hub_state loaded;
    gt_hub_state pattern;
    memset(&pattern, 0x5A, sizeof pattern);
    memcpy(&loaded, &pattern, sizeof loaded);

    errno = 0;
    CHECK_EQ(gt_hub_state_read(fixture.path, &loaded), GT_ERR_IO);
    CHECK_EQ(errno, ENOENT);

    const gt_hub_state original = sample_state();
    uint8_t bytes[GT_HUB_STATE_SIZE];
    CHECK_EQ(gt_hub_state_encode(&original, bytes), GT_OK);
    bytes[20] ^= 0x10;   /* inside light's block: the CRC no longer matches */
    CHECK(replace_file(fixture.path, bytes, sizeof bytes));
    CHECK_EQ(gt_hub_state_read(fixture.path, &loaded), GT_ERR_CORRUPT);

    CHECK_EQ(gt_hub_state_encode(&original, bytes), GT_OK);
    CHECK(replace_file(fixture.path, bytes, 10));
    CHECK_EQ(gt_hub_state_read(fixture.path, &loaded), GT_ERR_CORRUPT);
    CHECK(memcmp(&loaded, &pattern, sizeof loaded) == 0);

    state_dir_remove(&fixture);
}

/* ---- HSF-04: bad paths and arguments are rejected ----
 * A directory that doesn't exist can't be written: GT_ERR_IO, with no
 * .tmp anywhere. NULL args, an empty path and one over
 * GT_HUB_STATE_PATH_MAX are GT_ERR_INVAL. */
static void test_hsf04_bad_paths(void)
{
    const gt_hub_state state = sample_state();
    gt_hub_state loaded;
    char long_path[GT_HUB_STATE_PATH_MAX + 2];
    memset(long_path, 'a', sizeof long_path - 1);
    long_path[0] = '/';
    long_path[sizeof long_path - 1] = '\0';

    CHECK_EQ(gt_hub_state_write("/tmp/gt-hsf-no-such-dir/hub.state", &state), GT_ERR_IO);
    CHECK_EQ(access("/tmp/gt-hsf-no-such-dir/hub.state.tmp", F_OK), -1);
    CHECK_EQ(gt_hub_state_write(NULL, &state), GT_ERR_INVAL);
    CHECK_EQ(gt_hub_state_write("/tmp/x.state", NULL), GT_ERR_INVAL);
    CHECK_EQ(gt_hub_state_write("", &state), GT_ERR_INVAL);
    CHECK_EQ(gt_hub_state_write(long_path, &state), GT_ERR_INVAL);
    CHECK_EQ(gt_hub_state_read(NULL, &loaded), GT_ERR_INVAL);
    CHECK_EQ(gt_hub_state_read("/tmp/x.state", NULL), GT_ERR_INVAL);
    CHECK_EQ(gt_hub_state_read("", &loaded), GT_ERR_INVAL);
    CHECK_EQ(gt_hub_state_read(long_path, &loaded), GT_ERR_INVAL);
}

static const test_case_t tests[] = {
    {"HSE-01", "a state survives encode then decode", test_hse01_round_trip},
    {"HSE-02", "a bad magic, version or CRC is refused", test_hse02_bad_bytes_refused},
    {"HSE-03", "NULL arguments are rejected", test_hse03_null_args},
    {"HSF-01", "a written state reads back", test_hsf01_write_then_read},
    {"HSF-02", "a second write replaces the first", test_hsf02_second_write_wins},
    {"HSF-03", "missing, damaged and short files refused", test_hsf03_missing_damaged_short},
    {"HSF-04", "bad paths and arguments are rejected", test_hsf04_bad_paths},
};

int main(void)
{
    return RUN_TESTS(tests);
}
