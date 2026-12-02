#ifndef SUPERVISOR_H
#define SUPERVISOR_H

#include <stdint.h>
#include "ipc.h"

/* Restart backoff and the persistently degraded state (Mechanism E, step
 * E2; DESIGN.md Failure-mode table, Supervisor rows "Child fails to
 * start" and "Restart storm"). `failures` is how many times in a row a
 * child has exited or been killed; it goes back to 0 once the child stays
 * healthy for 60 s (step E4). */
#define GT_SUP_BACKOFF_MIN_MS     1000u    /* wait after the 1st failure */
#define GT_SUP_BACKOFF_MAX_MS     30000u   /* the doubling stops here */
#define GT_SUP_DEGRADED_AFTER     10u      /* failures in a row */
#define GT_SUP_DEGRADED_RETRY_MS  300000u  /* 5 min between degraded tries */

/* ms to wait before starting a child that has failed `failures` times in
 * a row: 0 -> 0 (the first start is immediate), then 1000, 2000, 4000 ...
 * capped at 30000; from GT_SUP_DEGRADED_AFTER failures on, 300000. Never
 * overflows, whatever `failures` is. */
uint32_t gt_sup_backoff_ms(uint32_t failures);

/* 1 once a child counts as persistently degraded (failures >=
 * GT_SUP_DEGRADED_AFTER), else 0. The supervisor logs child_degraded
 * once, on the failure that first makes this 1. */
int      gt_sup_is_degraded(uint32_t failures);

typedef struct gt_supervisor gt_supervisor;

gt_supervisor *gt_sup_create(void);
/* Register a child by argv; started in dependency order. */
gt_status      gt_sup_add_child(gt_supervisor *s, const char *name, char *const argv[]);
/* One poll() iteration: reap SIGCHLD, check heartbeats, restart with backoff. */
gt_status      gt_sup_step(gt_supervisor *s, uint64_t now_ms);
void           gt_sup_destroy(gt_supervisor *s);

#endif
