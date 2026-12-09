/*
 * pulseguard.c — PulseGuard deadline-guardian resource manager (server)
 *
 * QNX Global Hackathon 2026 — PulseGuard (QNX SDP 8.0, x86_64)
 *
 * A QNX resource manager registered at /dev/pulseguard. Periodic
 * tasks register (period / deadline / overrun policy) with a native
 * devctl() — i.e. a MsgSend() under the hood — and report one
 * heartbeat per completed control-loop iteration. A monitor thread
 * runs a 1 ms CLOCK_MONOTONIC timer that delivers a pulse into its
 * own channel; on every pulse it scans the task table and flags any
 * task whose deadline has passed since its last heartbeat. A miss is
 * detected within one period of the deadline passing (tick = 1 ms)
 * and handled per the task's policy: log only, demote priority, or
 * restart (SIGTERM; automatic respawn is Day-2 work).
 *
 * API sources (all verified against the installed SDP 8.0 headers and
 * library reference in /home/hatch/qnx800/target/qnx):
 *   resmgr_attach / resmgr_context_alloc / resmgr_block /
 *   resmgr_handler — sys/dispatch.h + lib_ref resmgr_attach example
 *   iofunc_func_init / iofunc_attr_init / iofunc_devctl_default
 *   devctl() / _IO_INPUT_PAYLOAD / _IO_OUTPUT_PAYLOAD /
 *   SETIOV / _RESMGR_NPARTS — getting-started "simple device control
 *   I/O function handler" example (reply = _io_devctl_reply header +
 *   payload in ctp->msg, single iov part)
 *   timer_create / timer_settime / SIGEV_PULSE_INIT / MsgReceive
 *   sched_getparam / sched_setparam (POSIX, for DEMOTE)
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <sched.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/neutrino.h>
#include <sys/resmgr.h>
#include <devctl.h>

#include "pg_common.h"

#define PG_MONITOR_TICK_NS   1000000ull   /* 1 ms monitor tick */
#define PG_MONITOR_PULSE_CODE 0x10
#define PG_DEMOTE_STEP       5            /* priority points per demote */
#define PG_MIN_PRIO          1
#define PG_SERVER_PRIO       21           /* guardian runs above the
                                             tasks it guards (10/9), so
                                             a busy faulting task can
                                             never starve the monitor */

typedef struct {
    int      used;
    uint32_t id;
    char     name[PG_NAME_MAX];
    pid_t    pid;
    uint32_t period_ms;
    uint32_t deadline_ms;
    uint32_t policy;
    uint32_t demote_floor;     /* DEMOTE clamp (0 -> PG_MIN_PRIO) */
    int      armed;            /* 0 until the first heartbeat starts
                                  the deadline clock (Day-2 fix: the
                                  register->first-heartbeat interval
                                  includes client startup, so arming at
                                  registration caused a spurious miss
                                  on almost every task) */
    uint64_t last_hb_ns;       /* monotonic time of last heartbeat */
    uint64_t next_deadline_ns; /* last_hb_ns + deadline */
    uint64_t hb_count;
    uint64_t miss_count;
    int64_t  max_jitter_us;
    int64_t  last_jitter_us;
    int      missed;           /* 1 = currently past deadline, not yet recovered */
} pg_task_t;

static pg_task_t       g_tasks[PG_MAX_TASKS];
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t        g_next_id = 1;

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static const char *policy_name(uint32_t policy)
{
    switch (policy) {
    case PG_POLICY_LOG_ONLY: return "LOG_ONLY";
    case PG_POLICY_DEMOTE:   return "DEMOTE";
    case PG_POLICY_RESTART:  return "RESTART";
    default:                 return "UNKNOWN";
    }
}

static pg_task_t *find_task_locked(uint32_t id)
{
    int i;
    for (i = 0; i < PG_MAX_TASKS; i++)
        if (g_tasks[i].used && g_tasks[i].id == id)
            return &g_tasks[i];
    return NULL;
}

static void fill_stats(const pg_task_t *t, pg_stats_t *s)
{
    memset(s, 0, sizeof(*s));
    s->id            = t->id;
    strncpy(s->name, t->name, PG_NAME_MAX - 1);
    s->period_ms     = t->period_ms;
    s->deadline_ms   = t->deadline_ms;
    s->policy        = t->policy;
    s->hb_count      = t->hb_count;
    s->miss_count    = t->miss_count;
    s->max_jitter_us = t->max_jitter_us;
    s->last_jitter_us = t->last_jitter_us;
    s->missed        = t->missed;
}

/* --- overrun handling (called with g_lock held) ----------------------- */
static void handle_miss_locked(pg_task_t *t, uint64_t now)
{
    int64_t overrun_us = (int64_t)((now - t->next_deadline_ns) / 1000ull);
    t->miss_count++;
    t->missed = 1;

    printf("PULSEGUARD: DEADLINE MISS id=%u name=%s pid=%d "
           "overrun_us=%lld hb=%llu policy=%s\n",
           t->id, t->name, (int)t->pid, (long long)overrun_us,
           (unsigned long long)t->hb_count, policy_name(t->policy));

    if (t->policy == PG_POLICY_DEMOTE) {
        struct sched_param sp;
        int floor = (t->demote_floor > PG_MIN_PRIO)
                        ? (int)t->demote_floor : PG_MIN_PRIO;
        if (sched_getparam(t->pid, &sp) == 0) {
            int old = sp.sched_priority;
            if (old <= floor) {
                printf("PULSEGUARD: DEMOTE SKIPPED id=%u pid=%d "
                       "prio %d already at floor %d\n",
                       t->id, (int)t->pid, old, floor);
                fflush(stdout);
                return;
            }
            sp.sched_priority -= PG_DEMOTE_STEP;
            if (sp.sched_priority < floor)
                sp.sched_priority = floor;
            if (sched_setparam(t->pid, &sp) == 0) {
                printf("PULSEGUARD: DEMOTE id=%u pid=%d prio %d -> %d\n",
                       t->id, (int)t->pid, old, sp.sched_priority);
            } else {
                printf("PULSEGUARD: DEMOTE FAILED id=%u pid=%d errno=%d (%s)\n",
                       t->id, (int)t->pid, errno, strerror(errno));
            }
        } else {
            printf("PULSEGUARD: DEMOTE FAILED (getparam) id=%u pid=%d "
                   "errno=%d (%s)\n",
                   t->id, (int)t->pid, errno, strerror(errno));
        }
    } else if (t->policy == PG_POLICY_RESTART) {
        /* Day-1: terminate the overrunning task; automatic respawn
         * is Day-2 work (see DESIGN.md). */
        if (kill(t->pid, SIGTERM) == 0) {
            printf("PULSEGUARD: RESTART id=%u pid=%d SIGTERM sent "
                   "(respawn: Day-2)\n", t->id, (int)t->pid);
        } else {
            printf("PULSEGUARD: RESTART FAILED id=%u pid=%d errno=%d (%s)\n",
                   t->id, (int)t->pid, errno, strerror(errno));
        }
    }
    fflush(stdout);
}

/* --- monitor thread: 1 ms timer + pulse, deadline scan ----------------- */
static void check_deadlines(void)
{
    uint64_t now = now_ns();
    int i;

    pthread_mutex_lock(&g_lock);
    for (i = 0; i < PG_MAX_TASKS; i++) {
        pg_task_t *t = &g_tasks[i];
        if (!t->used || t->missed || !t->armed)
            continue;
        if (now > t->next_deadline_ns)
            handle_miss_locked(t, now);
    }
    pthread_mutex_unlock(&g_lock);
}

static void *monitor_thread(void *arg)
{
    int chid;
    int coid;
    timer_t timerid;
    struct sigevent ev;
    struct itimerspec its;

    (void)arg;
    chid = ChannelCreate(0);
    if (chid == -1) {
        perror("PULSEGUARD: ChannelCreate");
        return NULL;
    }
    /* A SIGEV_PULSE event needs a *connection* to the channel, not
     * the channel id itself (timer_create lib_ref example). Passing
     * the raw chid silently drops every pulse: the monitor thread
     * then never wakes and no deadline is ever checked. */
    coid = ConnectAttach(ND_LOCAL_NODE, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) {
        perror("PULSEGUARD: ConnectAttach");
        return NULL;
    }
    SIGEV_PULSE_INIT(&ev, coid, SIGEV_PULSE_PRIO_INHERIT,
                     PG_MONITOR_PULSE_CODE, 0);
    if (timer_create(CLOCK_MONOTONIC, &ev, &timerid) == -1) {
        perror("PULSEGUARD: timer_create");
        return NULL;
    }
    its.it_value.tv_sec = 0;
    its.it_value.tv_nsec = (long)PG_MONITOR_TICK_NS;
    its.it_interval.tv_sec = 0;
    its.it_interval.tv_nsec = (long)PG_MONITOR_TICK_NS;
    if (timer_settime(timerid, 0, &its, NULL) == -1) {
        perror("PULSEGUARD: timer_settime");
        return NULL;
    }
    printf("PULSEGUARD: monitor thread up (1 ms timer+pulse)\n");
    fflush(stdout);

    for (;;) {
        struct _pulse pulse;
        int rcvid = MsgReceive(chid, &pulse, sizeof(pulse), NULL);
        if (rcvid == 0 && pulse.code == PG_MONITOR_PULSE_CODE)
            check_deadlines();
    }
    return NULL;
}

/* --- devctl handler ---------------------------------------------------- */
/*
 * Reply protocol (per the official "simple device control I/O function
 * handler" example in the SDP getting-started guide):
 * the reply is built at the start of ctp->msg as a struct
 * _io_devctl_reply (16 bytes, zeroed, ret_val = EOK) with the payload
 * immediately after it (_IO_OUTPUT_PAYLOAD), then sent as a single iov
 * part with _RESMGR_NPARTS(1). Input is read through
 * _IO_INPUT_PAYLOAD(msg) and must be copied out before the reply is
 * written, because the reply aliases the receive buffer.
 * Errors are returned as bare errno values; the framework replies
 * with that status and the client's devctl() turns it into errno.
 */
static int pg_io_devctl(resmgr_context_t *ctp, io_devctl_t *msg,
                        RESMGR_OCB_T *ocb)
{
    int status;
    struct _io_devctl_reply *reply =
        (struct _io_devctl_reply *)ctp->msg;
    size_t payload_size = ctp->size - sizeof(msg->i);
    unsigned nbytes = 0; /* reply payload bytes */

    /* Standard devctls (e.g. DCMD_ALL_GETFLAGS) go to the default. */
    if ((status = iofunc_devctl_default(ctp, msg, ocb)) != _RESMGR_DEFAULT)
        return status;

    switch (msg->i.dcmd) {
    case PG_DCMD_REGISTER: {
        pg_register_req_t req; /* local copy: reply aliases recv buffer */
        pg_register_reply_t *rep;
        pg_task_t *slot = NULL;
        uint64_t now;
        int i;

        if (payload_size < sizeof(pg_register_req_t)) {
            printf("PG_DBG: REGISTER rejected: payload %u < %u\n",
                   (unsigned)payload_size,
                   (unsigned)sizeof(pg_register_req_t));
            fflush(stdout);
            return EINVAL;
        }
        memcpy(&req, _IO_INPUT_PAYLOAD(msg), sizeof(req));
        if (req.period_ms == 0 || req.deadline_ms == 0 ||
            req.policy > PG_POLICY_RESTART)
            return EINVAL;
        if ((size_t)ctp->info.dstmsglen < sizeof(*reply) + sizeof(*rep)) {
            printf("PG_DBG: REGISTER rejected: dstmsglen %u < %u\n",
                   (unsigned)ctp->info.dstmsglen,
                   (unsigned)(sizeof(*reply) + sizeof(*rep)));
            fflush(stdout);
            return EINVAL;
        }

        pthread_mutex_lock(&g_lock);
        for (i = 0; i < PG_MAX_TASKS; i++) {
            if (!g_tasks[i].used) {
                slot = &g_tasks[i];
                break;
            }
        }
        if (slot == NULL) {
            pthread_mutex_unlock(&g_lock);
            return ENOSPC;
        }
        now = now_ns();
        memset(slot, 0, sizeof(*slot));
        slot->used            = 1;
        slot->id              = g_next_id++;
        memcpy(slot->name, req.name, PG_NAME_MAX - 1);
        slot->name[PG_NAME_MAX - 1] = '\0';
        slot->pid             = ctp->info.pid;
        slot->period_ms       = req.period_ms;
        slot->deadline_ms     = req.deadline_ms;
        slot->policy          = req.policy;
        slot->demote_floor    = req.demote_floor;
        slot->armed           = 0; /* deadline clock starts at the
                                      first heartbeat (Day-2 fix) */
        slot->last_hb_ns      = now;
        slot->next_deadline_ns = now + (uint64_t)req.deadline_ms * 1000000ull;
        pthread_mutex_unlock(&g_lock);

        printf("PULSEGUARD: REGISTER id=%u name=%s pid=%d period=%ums "
               "deadline=%ums policy=%s demote_floor=%u\n",
               slot->id, slot->name, (int)slot->pid, slot->period_ms,
               slot->deadline_ms, policy_name(slot->policy),
               slot->demote_floor);
        fflush(stdout);

        rep = (pg_register_reply_t *)_IO_OUTPUT_PAYLOAD(msg);
        rep->id  = slot->id;
        rep->ret = 0;
        nbytes = sizeof(*rep);
        break;
    }

    case PG_DCMD_HEARTBEAT: {
        uint32_t id;
        pg_stats_t *out;
        pg_task_t *t;
        uint64_t now;

        if (payload_size < sizeof(uint32_t))
            return EINVAL;
        memcpy(&id, _IO_INPUT_PAYLOAD(msg), sizeof(id));
        if ((size_t)ctp->info.dstmsglen < sizeof(*reply) + sizeof(pg_stats_t))
            return EINVAL;

        pthread_mutex_lock(&g_lock);
        t = find_task_locked(id);
        if (t == NULL) {
            pthread_mutex_unlock(&g_lock);
            return ESRCH;
        }
        now = now_ns();
        if (!t->armed) {
            /* First heartbeat arms the deadline clock; the interval
             * since registration includes client startup time and is
             * not a period, so it is not jitter-scored either. */
            t->armed = 1;
        } else {
            int64_t expected = (int64_t)(t->last_hb_ns +
                (uint64_t)t->period_ms * 1000000ull);
            int64_t jitter_us = ((int64_t)now - expected) / 1000;
            t->last_jitter_us = jitter_us;
            if (jitter_us > t->max_jitter_us)
                t->max_jitter_us = jitter_us;
        }
        t->hb_count++;
        t->last_hb_ns = now;
        t->next_deadline_ns = now + (uint64_t)t->deadline_ms * 1000000ull;
        if (t->missed) {
            t->missed = 0;
            printf("PULSEGUARD: RECOVERED id=%u name=%s pid=%d "
                   "misses=%llu max_jitter_us=%lld\n",
                   t->id, t->name, (int)t->pid,
                   (unsigned long long)t->miss_count,
                   (long long)t->max_jitter_us);
            fflush(stdout);
        }
        out = (pg_stats_t *)_IO_OUTPUT_PAYLOAD(msg);
        fill_stats(t, out);
        pthread_mutex_unlock(&g_lock);

        nbytes = sizeof(pg_stats_t);
        break;
    }

    case PG_DCMD_DEREGISTER: {
        uint32_t id;
        pg_task_t *t;

        if (payload_size < sizeof(uint32_t))
            return EINVAL;
        memcpy(&id, _IO_INPUT_PAYLOAD(msg), sizeof(id));

        pthread_mutex_lock(&g_lock);
        t = find_task_locked(id);
        if (t == NULL) {
            pthread_mutex_unlock(&g_lock);
            return ESRCH;
        }
        printf("PULSEGUARD: DEREGISTER id=%u name=%s pid=%d hb=%llu "
               "misses=%llu max_jitter_us=%lld\n",
               t->id, t->name, (int)t->pid,
               (unsigned long long)t->hb_count,
               (unsigned long long)t->miss_count,
               (long long)t->max_jitter_us);
        fflush(stdout);
        memset(t, 0, sizeof(*t));
        pthread_mutex_unlock(&g_lock);

        nbytes = 0;
        break;
    }

    case PG_DCMD_STATS: {
        uint32_t id;
        pg_stats_t *out;
        pg_task_t *t;

        if (payload_size < sizeof(uint32_t))
            return EINVAL;
        memcpy(&id, _IO_INPUT_PAYLOAD(msg), sizeof(id));
        if ((size_t)ctp->info.dstmsglen < sizeof(*reply) + sizeof(pg_stats_t))
            return EINVAL;

        pthread_mutex_lock(&g_lock);
        t = find_task_locked(id);
        if (t == NULL) {
            pthread_mutex_unlock(&g_lock);
            return ESRCH;
        }
        out = (pg_stats_t *)_IO_OUTPUT_PAYLOAD(msg);
        fill_stats(t, out);
        pthread_mutex_unlock(&g_lock);

        nbytes = sizeof(pg_stats_t);
        break;
    }

    default:
        return ENOSYS;
    }

    /* Tell the client it worked: zeroed reply header + payload. */
    memset(reply, 0, sizeof(*reply));
    SETIOV(ctp->iov, reply, sizeof(*reply) + nbytes);
    return _RESMGR_NPARTS(1);
}
/* --- main: resource manager attach + dispatch loop --------------------- */
int main(int argc, char **argv)
{
    dispatch_t *dpp;
    resmgr_connect_funcs_t connect_funcs;
    resmgr_io_funcs_t io_funcs;
    resmgr_attr_t resmgr_attr;
    iofunc_attr_t attr;
    resmgr_context_t *ctp;
    pthread_t mon;
    int id;

    (void)argc;
    (void)argv;
    setvbuf(stdout, NULL, _IONBF, 0);

    /* Run the guardian above every task it guards: with QNX priority
     * scheduling, a lower-priority thread can never delay the monitor
     * or the dispatch loop, so detection latency stays bounded even
     * while a faulting task busy-spins. The monitor thread inherits
     * this priority (PTHREAD_INHERIT_SCHED default). */
    {
        struct sched_param sp;
        memset(&sp, 0, sizeof(sp));
        sp.sched_priority = PG_SERVER_PRIO;
        if (sched_setparam(0, &sp) != 0)
            perror("PULSEGUARD: sched_setparam (server priority)");
    }

    dpp = dispatch_create();
    if (dpp == NULL) {
        perror("PULSEGUARD: dispatch_create");
        return EXIT_FAILURE;
    }

    memset(&resmgr_attr, 0, sizeof(resmgr_attr));
    resmgr_attr.nparts_max  = 1;
    resmgr_attr.msg_max_size = 2048;

    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs,
                     _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.devctl = pg_io_devctl;
    iofunc_attr_init(&attr, S_IFNAM | 0666, 0, 0);

    id = resmgr_attach(dpp, &resmgr_attr, PG_DEVICE_PATH, _FTYPE_ANY, 0,
                       &connect_funcs, &io_funcs, &attr);
    if (id == -1) {
        perror("PULSEGUARD: resmgr_attach");
        return EXIT_FAILURE;
    }

    if (pthread_create(&mon, NULL, monitor_thread, NULL) != 0) {
        perror("PULSEGUARD: pthread_create (monitor)");
        return EXIT_FAILURE;
    }

    printf("PULSEGUARD: server up, listening on %s "
           "(monitor tick 1 ms, max %d tasks, server prio %d)\n",
           PG_DEVICE_PATH, PG_MAX_TASKS, PG_SERVER_PRIO);

    ctp = resmgr_context_alloc(dpp);
    for (;;) {
        if ((ctp = resmgr_block(ctp)) == NULL) {
            perror("PULSEGUARD: resmgr_block");
            return EXIT_FAILURE;
        }
        resmgr_handler(ctp);
    }
    return EXIT_SUCCESS; /* unreachable */
}
