/*
 * pg_client.h — PulseGuard client library (public API)
 *
 * Thin wrappers around open()/devctl() on /dev/pulseguard. A periodic
 * task calls pg_heartbeat() once per control-loop iteration to report
 * completion; the server measures jitter and enforces the deadline.
 */
#ifndef PG_CLIENT_H
#define PG_CLIENT_H

#include <stdint.h>
#include "pg_common.h"

typedef struct {
    int      fd;   /* open file descriptor on /dev/pulseguard */
    uint32_t id;   /* task id assigned by the server (0 = unregistered) */
} pg_client_t;

/* Open /dev/pulseguard. Returns 0 on success, -1 on failure (errno set). */
int pg_open(pg_client_t *c);

/* Register this process as a periodic task. On success c->id is set.
 * Returns 0 on success, -1 on failure (errno set). */
int pg_register(pg_client_t *c, const char *name,
                uint32_t period_ms, uint32_t deadline_ms, uint32_t policy);

/* Extended registration: demote_floor bounds the DEMOTE policy — the
 * server never lowers the task's priority below this value
 * (0 = built-in floor of 1). */
int pg_register_ex(pg_client_t *c, const char *name,
                   uint32_t period_ms, uint32_t deadline_ms,
                   uint32_t policy, uint32_t demote_floor);

/* Report one completed period. If stats != NULL it is filled with the
 * server-side snapshot for this task. Returns 0 on success, -1 on
 * failure (errno set). */
int pg_heartbeat(pg_client_t *c, pg_stats_t *stats);

/* Fetch the server-side statistics snapshot for this task. */
int pg_stats(pg_client_t *c, pg_stats_t *stats);

/* Deregister the task (idempotent). Returns 0 on success, -1 on failure. */
int pg_deregister(pg_client_t *c);

/* Deregister (if registered) and close the device. */
void pg_close(pg_client_t *c);

#endif /* PG_CLIENT_H */
