/*
 * pg_common.h — PulseGuard shared protocol
 *
 * QNX Global Hackathon 2026 — PulseGuard (QNX SDP 8.0, x86_64)
 *
 * Shared between the PulseGuard resource manager (server) and its
 * client library. All communication goes through devctl() on
 * /dev/pulseguard using the _DCMD_MISC class, the class QNX reserves
 * for non-QNX devctls (devctl.h).
 */
#ifndef PG_COMMON_H
#define PG_COMMON_H

#include <stdint.h>
#include <sys/dcmd_misc.h>   /* _DCMD_MISC */
#include <devctl.h>          /* __DIOT, __DIOF, _DEVCTL_DATA */

#define PG_DEVICE_PATH "/dev/pulseguard"
#define PG_NAME_MAX    32
#define PG_MAX_TASKS   32

/* Overrun policies (chosen per task at registration time). */
#define PG_POLICY_LOG_ONLY 0  /* log the miss, take no action */
#define PG_POLICY_DEMOTE   1  /* log + lower the task's scheduling priority */
#define PG_POLICY_RESTART  2  /* log + SIGTERM the task (respawn is Day-2 work) */

/* Client -> server: task registration request. */
typedef struct {
    char     name[PG_NAME_MAX]; /* human-readable task name */
    uint32_t period_ms;         /* nominal period between heartbeats */
    uint32_t deadline_ms;       /* allowed lateness after last heartbeat */
    uint32_t policy;            /* PG_POLICY_* */
    uint32_t demote_floor;      /* DEMOTE never lowers priority below
                                   this; 0 = built-in floor (1) */
} pg_register_req_t;

/* Server -> client: registration reply (task id assigned by server). */
typedef struct {
    uint32_t id;
    int32_t  ret;               /* 0 on success */
} pg_register_reply_t;

/* Per-task statistics snapshot (returned by HEARTBEAT and STATS). */
typedef struct {
    uint32_t id;
    char     name[PG_NAME_MAX];
    uint32_t period_ms;
    uint32_t deadline_ms;
    uint32_t policy;
    uint64_t hb_count;          /* heartbeats received */
    uint64_t miss_count;        /* deadline misses detected */
    int64_t  max_jitter_us;     /* worst (heartbeat - expected) lateness */
    int64_t  last_jitter_us;    /* jitter of the most recent heartbeat */
    int32_t  missed;            /* 1 = currently past its deadline */
} pg_stats_t;

/* devctl command numbers. The data buffer is used both ways:
 * the client puts the request in it, the server overwrites the
 * start of it with the reply, so the client must pass a buffer
 * at least as large as the bigger of request/reply. */
#define PG_DCMD_REGISTER   __DIOTF(_DCMD_MISC, 1, pg_register_req_t)
#define PG_DCMD_HEARTBEAT  __DIOTF(_DCMD_MISC, 2, pg_stats_t)
#define PG_DCMD_DEREGISTER __DIOT(_DCMD_MISC, 3, uint32_t)
#define PG_DCMD_STATS      __DIOTF(_DCMD_MISC, 4, pg_stats_t)

#endif /* PG_COMMON_H */
