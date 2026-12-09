#ifndef PLANT_STORE_H
#define PLANT_STORE_H

#include "ipc.h"
#include "plant_profile.h"

/* Reading and writing the plant profile file, <dir>/plant.conf.
 *
 * Purpose: the only file web_server ever writes, kept in a folder of its
 * own (/var/lib/plantpi-web on the Pi, made by systemd's StateDirectory=)
 * and never in storage's log folder. A save writes plant.conf.tmp, fsyncs
 * it, renames it over plant.conf and fsyncs the folder, so after a power
 * cut the file holds either the old plant or the new one, never half of
 * either (rename replaces a file in one step on Linux). */

#define GT_PLANT_FILE_NAME "plant.conf"

/* Read <dir>/plant.conf into *out.
 *   GT_OK           read and valid
 *   GT_ERR_IO       missing (errno ENOENT: no plant set up yet) or
 *                   unreadable; *out untouched
 *   GT_ERR_CORRUPT  bigger than GT_PLANT_FILE_MAX or not a valid profile
 *                   (gt_plant_profile_parse); *out untouched
 *   GT_ERR_INVAL    a NULL argument */
gt_status gt_plant_store_load(const char *dir, gt_plant_profile *out);

/* Replace <dir>/plant.conf with `profile`.
 *   GT_OK         saved and on disk
 *   GT_ERR_IO     a write, fsync or rename failed (errno says why); the old
 *                 file, if any, is still there and the temporary is removed
 *   GT_ERR_INVAL  a NULL argument or a profile that isn't valid */
gt_status gt_plant_store_save(const char *dir, const gt_plant_profile *profile);

#endif
