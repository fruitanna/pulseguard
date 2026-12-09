/*
 * pg_client.c — PulseGuard client library
 *
 * Every operation is one devctl() on the open /dev/pulseguard fd.
 * The data buffer is shared for request and reply (see pg_common.h),
 * so each call passes a buffer sized to the larger of the two.
 */
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include <devctl.h>

#include "pg_client.h"

int pg_open(pg_client_t *c)
{
    if (c == NULL) {
        errno = EINVAL;
        return -1;
    }
    c->fd = open(PG_DEVICE_PATH, O_RDWR);
    if (c->fd == -1)
        return -1;
    c->id = 0;
    return 0;
}

int pg_register(pg_client_t *c, const char *name,
                uint32_t period_ms, uint32_t deadline_ms, uint32_t policy)
{
    return pg_register_ex(c, name, period_ms, deadline_ms, policy, 0);
}

int pg_register_ex(pg_client_t *c, const char *name,
                   uint32_t period_ms, uint32_t deadline_ms,
                   uint32_t policy, uint32_t demote_floor)
{
    pg_register_req_t req;
    pg_register_reply_t rep;
    int rc;

    if (c == NULL || c->fd == -1 || name == NULL) {
        errno = EINVAL;
        return -1;
    }
    memset(&req, 0, sizeof(req));
    strncpy(req.name, name, PG_NAME_MAX - 1);
    req.period_ms   = period_ms;
    req.deadline_ms = deadline_ms;
    req.policy      = policy;
    req.demote_floor = demote_floor;

    /* Reply (8 bytes) is smaller than the request; devctl() overwrites
     * the head of the same buffer with the reply. */
    rc = devctl(c->fd, PG_DCMD_REGISTER, &req, sizeof(req), NULL);
    if (rc == -1)
        return -1;
    memcpy(&rep, &req, sizeof(rep));
    if (rep.ret != 0) {
        errno = rep.ret;
        return -1;
    }
    c->id = rep.id;
    return 0;
}

int pg_heartbeat(pg_client_t *c, pg_stats_t *stats)
{
    pg_stats_t buf;
    int rc;

    if (c == NULL || c->fd == -1 || c->id == 0) {
        errno = EINVAL;
        return -1;
    }
    memset(&buf, 0, sizeof(buf));
    *(uint32_t *)&buf = c->id; /* request: task id in the first word */
    rc = devctl(c->fd, PG_DCMD_HEARTBEAT, &buf, sizeof(buf), NULL);
    if (rc == -1)
        return -1;
    if (stats != NULL)
        *stats = buf;
    return 0;
}

int pg_stats(pg_client_t *c, pg_stats_t *stats)
{
    pg_stats_t buf;
    int rc;

    if (c == NULL || c->fd == -1 || c->id == 0 || stats == NULL) {
        errno = EINVAL;
        return -1;
    }
    memset(&buf, 0, sizeof(buf));
    *(uint32_t *)&buf = c->id;
    rc = devctl(c->fd, PG_DCMD_STATS, &buf, sizeof(buf), NULL);
    if (rc == -1)
        return -1;
    *stats = buf;
    return 0;
}

int pg_deregister(pg_client_t *c)
{
    uint32_t id;
    int rc;

    if (c == NULL || c->fd == -1 || c->id == 0) {
        errno = EINVAL;
        return -1;
    }
    id = c->id;
    rc = devctl(c->fd, PG_DCMD_DEREGISTER, &id, sizeof(id), NULL);
    if (rc == -1)
        return -1;
    c->id = 0;
    return 0;
}

void pg_close(pg_client_t *c)
{
    if (c == NULL)
        return;
    if (c->id != 0)
        pg_deregister(c);
    if (c->fd != -1) {
        close(c->fd);
        c->fd = -1;
    }
}
