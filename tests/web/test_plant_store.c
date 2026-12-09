/* Unit tests for saving and loading the plant profile file
 * (src/web/plant_store.c), in a fresh temporary folder per test.
 *
 * Purpose: the profile is the only thing web_server writes, so prove it
 * reads back what was saved, a new plant replaces the old one without a
 * temporary file left behind, and a missing, damaged or oversized file is
 * reported (the page then asks for a plant) instead of half read.
 * Implements PLS-01 through PLS-06.
 *
 * What these tests cannot prove: that the file survives a power cut on the
 * Pi's SD card (the save fsyncs and renames, which is the best a program
 * can do). */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "check.h"
#include "plant_store.h"

static char folder[64];   /* this test's temporary folder */

/* Make a fresh empty folder in /tmp. */
static int make_folder(void)
{
    strcpy(folder, "/tmp/gt-plant-store.XXXXXX");
    return mkdtemp(folder) != NULL;   /* mkdtemp fills in the X's */
}

/* "<folder>/<name>" into out. */
static void in_folder(char *out, size_t out_size, const char *name)
{
    snprintf(out, out_size, "%s/%s", folder, name);
}

/* Remove the profile file, its temporary name and the folder. */
static void remove_folder(void)
{
    char path[128];
    in_folder(path, sizeof path, GT_PLANT_FILE_NAME);
    unlink(path);
    in_folder(path, sizeof path, GT_PLANT_FILE_NAME ".tmp");
    unlink(path);
    rmdir(folder);
}

/* Write `text` as the profile file, as if by hand. */
static void write_file(const char *text, size_t length)
{
    char path[128];
    in_folder(path, sizeof path, GT_PLANT_FILE_NAME);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        if (write(fd, text, length) < 0) {
            /* the load check below will fail and say so */
        }
        close(fd);
    }
}

/* 1 if "<folder>/<name>" exists. */
static int exists(const char *name)
{
    char path[128];
    struct stat info;   /* struct stat: a file's size, mode and times */
    in_folder(path, sizeof path, name);
    return stat(path, &info) == 0;
}

static const gt_plant_profile fern = { .name = "Fern", .water_days = 7,
                                       .light = GT_PLANT_LIGHT_INDIRECT,
                                       .set_us = 1728000000000000ull };

/* ---- PLS-01: a saved profile loads back the same ---- */
static void test_pls01_save_then_load(void)
{
    CHECK(make_folder());
    CHECK_EQ(gt_plant_store_save(folder, &fern), GT_OK);
    CHECK(exists(GT_PLANT_FILE_NAME));
    gt_plant_profile loaded;
    memset(&loaded, 0, sizeof loaded);
    CHECK_EQ(gt_plant_store_load(folder, &loaded), GT_OK);
    CHECK(strcmp(loaded.name, "Fern") == 0);
    CHECK_EQ(loaded.water_days, 7);
    CHECK_EQ(loaded.light, GT_PLANT_LIGHT_INDIRECT);
    CHECK_EQ(loaded.set_us, fern.set_us);
    remove_folder();
}

/* ---- PLS-02: no file yet is GT_ERR_IO with ENOENT, *out untouched ---- */
static void test_pls02_missing_file(void)
{
    CHECK(make_folder());
    gt_plant_profile loaded = fern;
    errno = 0;
    CHECK_EQ(gt_plant_store_load(folder, &loaded), GT_ERR_IO);
    CHECK_EQ(errno, ENOENT);
    CHECK(strcmp(loaded.name, "Fern") == 0);
    remove_folder();
}

/* ---- PLS-03: a damaged file is GT_ERR_CORRUPT ---- */
static void test_pls03_damaged_file(void)
{
    CHECK(make_folder());
    const char *damaged = "name=Fern\nwater_days=banana\n";
    write_file(damaged, strlen(damaged));
    gt_plant_profile loaded;
    CHECK_EQ(gt_plant_store_load(folder, &loaded), GT_ERR_CORRUPT);
    remove_folder();
}

/* ---- PLS-04: a new plant replaces the old; no temporary file is left ---- */
static void test_pls04_new_plant_replaces(void)
{
    CHECK(make_folder());
    CHECK_EQ(gt_plant_store_save(folder, &fern), GT_OK);
    gt_plant_profile cactus = { .name = "Cactus", .water_days = 21,
                                .light = GT_PLANT_LIGHT_FULL, .set_us = fern.set_us + 1000u };
    CHECK_EQ(gt_plant_store_save(folder, &cactus), GT_OK);
    CHECK(!exists(GT_PLANT_FILE_NAME ".tmp"));
    gt_plant_profile loaded;
    CHECK_EQ(gt_plant_store_load(folder, &loaded), GT_OK);
    CHECK(strcmp(loaded.name, "Cactus") == 0);
    CHECK_EQ(loaded.water_days, 21);
    CHECK_EQ(loaded.light, GT_PLANT_LIGHT_FULL);
    remove_folder();
}

/* ---- PLS-05: saving into a missing folder fails and creates nothing ---- */
static void test_pls05_missing_folder(void)
{
    CHECK(make_folder());
    char missing[128];
    in_folder(missing, sizeof missing, "not-there");
    CHECK_EQ(gt_plant_store_save(missing, &fern), GT_ERR_IO);
    struct stat info;
    CHECK(stat(missing, &info) != 0);
    CHECK_EQ(gt_plant_store_save(NULL, &fern), GT_ERR_INVAL);
    CHECK_EQ(gt_plant_store_save(folder, NULL), GT_ERR_INVAL);
    CHECK_EQ(gt_plant_store_load(folder, NULL), GT_ERR_INVAL);
    gt_plant_profile bad = fern;
    bad.water_days = 0;
    CHECK_EQ(gt_plant_store_save(folder, &bad), GT_ERR_INVAL);   /* never writes a bad file */
    CHECK(!exists(GT_PLANT_FILE_NAME));
    remove_folder();
}

/* ---- PLS-06: a file bigger than any profile is GT_ERR_CORRUPT ---- */
static void test_pls06_oversized_file(void)
{
    CHECK(make_folder());
    static char big[GT_PLANT_FILE_MAX + 10u];
    memset(big, '#', sizeof big);
    write_file(big, sizeof big);
    gt_plant_profile loaded;
    CHECK_EQ(gt_plant_store_load(folder, &loaded), GT_ERR_CORRUPT);
    remove_folder();
}

static const test_case_t tests[] = {
    {"PLS-01", "a saved profile loads back the same", test_pls01_save_then_load},
    {"PLS-02", "no file yet is IO / ENOENT", test_pls02_missing_file},
    {"PLS-03", "a damaged file is CORRUPT", test_pls03_damaged_file},
    {"PLS-04", "a new plant replaces the old one", test_pls04_new_plant_replaces},
    {"PLS-05", "a missing folder fails, writes nothing", test_pls05_missing_folder},
    {"PLS-06", "an oversized file is CORRUPT", test_pls06_oversized_file},
};

int main(void)
{
    return RUN_TESTS(tests);
}
