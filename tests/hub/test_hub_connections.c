/* Unit tests for the hub's sensor connection table
 * (src/hub/hub_connections.c).
 *
 * Purpose: prove the table numbers connections without reusing ids, refuses
 * a connection when full, marks only the older duplicates of a sensor,
 * and closes exactly the connections it removes. Each "socket" is an fd
 * opened on /dev/null: the table only stores and closes fds, so it needs
 * no real socket. A closed fd is detected with fcntl(F_GETFD), which fails
 * on an fd that is not open.
 * Implements HCN-01 through HCN-07. */
#include <fcntl.h>
#include <stdbool.h>
#include <unistd.h>

#include "check.h"
#include "hub_connections.h"
#include "ipc.h"

/* A fresh open fd standing in for an accepted socket. */
static int open_fake_socket(void)
{
    return open("/dev/null", O_RDONLY);
}

/* True when file_descriptor is still open. */
static bool fd_is_open(int file_descriptor)
{
    return fcntl(file_descriptor, F_GETFD) != -1;
}

/* Add a fake socket for sensor_id to the table; returns its fd. */
static int add_sensor(gt_hub_conn_table *table, uint8_t sensor_id)
{
    int fake_socket_fd = open_fake_socket();
    CHECK(gt_hub_conns_add(table, fake_socket_fd));
    table->connections[table->count - 1].sensor_id = sensor_id;
    return fake_socket_fd;
}

/* ---- HCN-01: new connections are numbered from 1 ---- */
static void test_hcn01_numbered_from_one(void)
{
    gt_hub_conn_table table;
    gt_hub_conns_init(&table);
    CHECK_EQ(table.count, 0);
    int first_fd = open_fake_socket();
    int second_fd = open_fake_socket();
    CHECK(gt_hub_conns_add(&table, first_fd));
    CHECK(gt_hub_conns_add(&table, second_fd));
    CHECK_EQ(table.count, 2);
    CHECK_EQ(table.connections[0].socket_fd, first_fd);
    CHECK_EQ(table.connections[0].connection_id, 1);
    CHECK_EQ(table.connections[0].sensor_id, 0);
    CHECK(!table.connections[0].marked_for_close);
    CHECK_EQ(table.connections[1].connection_id, 2);
    gt_hub_conns_close_all(&table);
}

/* ---- HCN-02: a full table refuses and leaves the fd open ---- */
static void test_hcn02_full_table_refuses(void)
{
    gt_hub_conn_table table;
    gt_hub_conns_init(&table);
    /* Invariant: table.count == slot (every add so far was taken). */
    for (size_t slot = 0; slot < GT_HUB_MAX_SENSOR_CONNS; slot++) {
        CHECK(gt_hub_conns_add(&table, open_fake_socket()));
    }
    int extra_fd = open_fake_socket();
    CHECK(!gt_hub_conns_add(&table, extra_fd));
    CHECK_EQ(table.count, GT_HUB_MAX_SENSOR_CONNS);
    CHECK(fd_is_open(extra_fd));
    close(extra_fd);
    gt_hub_conns_close_all(&table);
}

/* ---- HCN-03: a removed connection's id is not reused ---- */
static void test_hcn03_ids_not_reused(void)
{
    gt_hub_conn_table table;
    gt_hub_conns_init(&table);
    CHECK(gt_hub_conns_add(&table, open_fake_socket()));
    table.connections[0].marked_for_close = true;
    gt_hub_conns_remove_marked(&table);
    CHECK_EQ(table.count, 0);
    CHECK(gt_hub_conns_add(&table, open_fake_socket()));
    CHECK_EQ(table.connections[0].connection_id, 2);
    gt_hub_conns_close_all(&table);
}

/* ---- HCN-04: only the same sensor's other connections are marked ---- */
static void test_hcn04_marks_older_duplicates(void)
{
    gt_hub_conn_table table;
    gt_hub_conns_init(&table);
    add_sensor(&table, GT_SENSOR_LIGHT);   /* old light: to close */
    add_sensor(&table, GT_SENSOR_SOIL);    /* other sensor: kept */
    add_sensor(&table, GT_SENSOR_LIGHT);   /* newest light: kept */
    CHECK_EQ(gt_hub_conns_mark_older_duplicates(&table, 2), 1);
    CHECK(table.connections[0].marked_for_close);
    CHECK(!table.connections[1].marked_for_close);
    CHECK(!table.connections[2].marked_for_close);
    gt_hub_conns_close_all(&table);
}

/* ---- HCN-05: an already-marked duplicate is not counted again ---- */
static void test_hcn05_marked_not_counted(void)
{
    gt_hub_conn_table table;
    gt_hub_conns_init(&table);
    add_sensor(&table, GT_SENSOR_SOIL);
    add_sensor(&table, GT_SENSOR_SOIL);
    table.connections[0].marked_for_close = true;
    CHECK_EQ(gt_hub_conns_mark_older_duplicates(&table, 1), 0);
    gt_hub_conns_close_all(&table);
}

/* ---- HCN-06: remove closes only the marked, none skipped ---- */
static void test_hcn06_remove_closes_marked(void)
{
    gt_hub_conn_table table;
    gt_hub_conns_init(&table);
    int first_fd = add_sensor(&table, GT_SENSOR_LIGHT);
    int middle_fd = add_sensor(&table, GT_SENSOR_SOIL);
    int last_fd = add_sensor(&table, GT_SENSOR_LIGHT);
    /* Marking the first and the last makes the last (also marked) move
     * into the first's slot, so that slot must be checked again. */
    table.connections[0].marked_for_close = true;
    table.connections[2].marked_for_close = true;
    gt_hub_conns_remove_marked(&table);
    CHECK_EQ(table.count, 1);
    CHECK_EQ(table.connections[0].socket_fd, middle_fd);
    CHECK(!fd_is_open(first_fd));
    CHECK(!fd_is_open(last_fd));
    CHECK(fd_is_open(middle_fd));
    gt_hub_conns_close_all(&table);
}

/* ---- HCN-07: close_all closes every fd and empties the table ---- */
static void test_hcn07_close_all(void)
{
    gt_hub_conn_table table;
    gt_hub_conns_init(&table);
    int light_fd = add_sensor(&table, GT_SENSOR_LIGHT);
    int soil_fd = add_sensor(&table, GT_SENSOR_SOIL);
    gt_hub_conns_close_all(&table);
    CHECK_EQ(table.count, 0);
    CHECK(!fd_is_open(light_fd));
    CHECK(!fd_is_open(soil_fd));
}

static const test_case_t tests[] = {
    { "HCN-01", "new connections are numbered from 1",      test_hcn01_numbered_from_one },
    { "HCN-02", "a full table refuses, fd left open",       test_hcn02_full_table_refuses },
    { "HCN-03", "a removed connection's id is not reused",  test_hcn03_ids_not_reused },
    { "HCN-04", "only the same sensor's others are marked", test_hcn04_marks_older_duplicates },
    { "HCN-05", "an already-marked duplicate isn't counted", test_hcn05_marked_not_counted },
    { "HCN-06", "remove closes only the marked, none skipped", test_hcn06_remove_closes_marked },
    { "HCN-07", "close_all closes every fd, empties table", test_hcn07_close_all },
};

int main(void)
{
    return RUN_TESTS(tests);
}
