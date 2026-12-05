/* Shared open and re-init for I2C sensor drivers (see i2c_device.h).
 *
 * Purpose: the soil and light drivers open and re-init the same way and
 * differ only in their chip's init sequence, which they pass in as
 * init_chip. Keeping the ownership rules here (a failed open closes the
 * bus exactly once; a failed reinit never closes it) means they are
 * written and tested once. Like the drivers, it makes no system calls:
 * all bus traffic goes through bus.ops. */
#include "i2c_device.h"

#include <stdlib.h>

/* Order matches the drivers' original open: check ops, allocate, init.
 * The bus is copied into the state before init so init runs on the copy
 * the driver will keep. */
void *gt_i2c_device_open(gt_i2c_bus bus, size_t state_size, gt_i2c_init_fn init_chip)
{
    if (bus.ops == NULL) {
        return NULL;
    }
    if (state_size < sizeof(gt_i2c_bus)) {
        bus.ops->close(bus.ctx);
        return NULL;
    }

    /* The bus is the state's first member, so the start of the state is it.
     * calloc zeroes the rest, so a driver's counters start at 0. */
    gt_i2c_bus *state_bus = calloc(1, state_size);
    if (state_bus == NULL) {
        bus.ops->close(bus.ctx);
        return NULL;
    }
    *state_bus = bus;

    if (init_chip(state_bus) != GT_OK) {
        bus.ops->close(bus.ctx);
        free(state_bus);
        return NULL;
    }
    return state_bus;
}

/* The start of `state` is its bus (first member), so it is used as one. */
gt_status gt_i2c_device_reinit(void *state, gt_i2c_init_fn init_chip)
{
    if (state == NULL) {
        return GT_ERR_INVAL;
    }
    return init_chip(state);
}
