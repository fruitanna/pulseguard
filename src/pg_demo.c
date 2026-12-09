/*
 * pg_demo.c — PulseGuard demo control task
 *
 * Simulates a 10 ms periodic control loop (e.g. a robotics / medical
 * device loop): each iteration does a small amount of work, then
 * reports completion to the PulseGuard server with pg_heartbeat().
 *
 * Usage:
 *   pg_demo [--iterations N] [--period MS] [--deadline MS]
 *           [--policy log|demote|restart] [--miss-at N] [--name NAME]
 *           [--prio N] [--miss-every N] [--stall-ms N] [--busy-stall]
 *           [--demote-floor N]
 *
 * --miss-at N injects one fault: at iteration N the task stalls
 * --stall-ms ms (default 30) before heartbeating, so the server must
 * flag a deadline miss. --miss-every N repeats the stall every N
 * iterations. --busy-stall makes the stall burn CPU instead of
 * sleeping, modelling a task that hogs the processor: a lower-priority
 * bystander then starves until PulseGuard demotes the offender below
 * it. Without any injection the run should show zero misses.
 */
#include <errno.h>
#include <getopt.h>
#include <sched.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "pg_client.h"

static void usage(const char *prog)
{
    fprintf(stderr,
        "usage: %s [--iterations N] [--period MS] [--deadline MS]\n"
        "       [--policy log|demote|restart] [--miss-at N] [--name NAME]\n"
        "       [--prio N] [--miss-every N] [--stall-ms N] [--busy-stall]\n"
        "       [--demote-floor N]\n"
        "defaults: iterations=500 period=10 deadline=10 policy=demote\n",
        prog);
}

/* Burn CPU for ms milliseconds (fault model: runaway control task). */
static void busy_stall(long ms)
{
    struct timespec start, now;
    long long end_ns, now_ns;
    clock_gettime(CLOCK_MONOTONIC, &start);
    end_ns = (long long)start.tv_sec * 1000000000ll + start.tv_nsec +
             (long long)ms * 1000000ll;
    for (;;) {
        clock_gettime(CLOCK_MONOTONIC, &now);
        now_ns = (long long)now.tv_sec * 1000000000ll + now.tv_nsec;
        if (now_ns >= end_ns)
            break;
    }
}

/* Small deterministic unit of "control work" (~tens of microseconds). */
static void do_work(void)
{
    volatile uint32_t acc = 0;
    uint32_t i;
    for (i = 0; i < 20000; i++)
        acc += i * 2654435761u;
    (void)acc;
}

static uint32_t parse_policy(const char *s)
{
    if (strcmp(s, "log") == 0)     return PG_POLICY_LOG_ONLY;
    if (strcmp(s, "demote") == 0)  return PG_POLICY_DEMOTE;
    if (strcmp(s, "restart") == 0) return PG_POLICY_RESTART;
    fprintf(stderr, "pg_demo: unknown policy '%s'\n", s);
    exit(EXIT_FAILURE);
}

int main(int argc, char **argv)
{
    static struct option long_opts[] = {
        { "iterations",   required_argument, NULL, 'n' },
        { "period",       required_argument, NULL, 'p' },
        { "deadline",     required_argument, NULL, 'd' },
        { "policy",       required_argument, NULL, 'P' },
        { "miss-at",      required_argument, NULL, 'm' },
        { "name",         required_argument, NULL, 'N' },
        { "prio",         required_argument, NULL, 'r' },
        { "miss-every",   required_argument, NULL, 'e' },
        { "stall-ms",     required_argument, NULL, 's' },
        { "busy-stall",   no_argument,       NULL, 'b' },
        { "demote-floor", required_argument, NULL, 'f' },
        { "report-every", required_argument, NULL, 'R' },
        { "help",         no_argument,       NULL, 'h' },
        { NULL, 0, NULL, 0 }
    };
    long iterations = 500;
    long period_ms  = 10;
    long deadline_ms = 10;
    long miss_at    = -1;
    long miss_every = 0;
    long stall_ms   = 30;
    long prio       = -1;
    long demote_floor = 0;
    long report_every = 100;
    int busy        = 0;
    uint32_t policy = PG_POLICY_DEMOTE;
    char name[PG_NAME_MAX];
    pg_client_t client = { -1, 0 };
    pg_stats_t stats;
    struct timespec next;
    long i;
    int opt;

    strncpy(name, "ctrl-loop", sizeof(name) - 1);
    name[sizeof(name) - 1] = '\0';

    while ((opt = getopt_long(argc, argv, "n:p:d:P:m:N:r:e:s:bf:R:h",
                              long_opts, NULL)) != -1) {
        switch (opt) {
        case 'n': iterations  = atol(optarg); break;
        case 'p': period_ms   = atol(optarg); break;
        case 'd': deadline_ms = atol(optarg); break;
        case 'P': policy      = parse_policy(optarg); break;
        case 'm': miss_at     = atol(optarg); break;
        case 'N':
            strncpy(name, optarg, sizeof(name) - 1);
            name[sizeof(name) - 1] = '\0';
            break;
        case 'r': prio        = atol(optarg); break;
        case 'e': miss_every  = atol(optarg); break;
        case 's': stall_ms    = atol(optarg); break;
        case 'b': busy        = 1; break;
        case 'f': demote_floor = atol(optarg); break;
        case 'R': report_every = atol(optarg); break;
        case 'h':
        default:
            usage(argv[0]);
            return (opt == 'h') ? EXIT_SUCCESS : EXIT_FAILURE;
        }
    }
    if (iterations <= 0 || period_ms <= 0 || deadline_ms <= 0 ||
        stall_ms <= 0) {
        usage(argv[0]);
        return EXIT_FAILURE;
    }

    setvbuf(stdout, NULL, _IONBF, 0);

    if (prio > 0) {
        struct sched_param sp;
        memset(&sp, 0, sizeof(sp));
        sp.sched_priority = (int)prio;
        if (sched_setparam(0, &sp) != 0)
            fprintf(stderr, "PG_DEMO: sched_setparam(prio=%ld) failed: %s\n",
                    prio, strerror(errno));
    }

    /* The server may still be starting (post_start launches it in the
     * background); retry the open for up to ~5 s. */
    for (i = 0; i < 50; i++) {
        if (pg_open(&client) == 0)
            break;
        {
            struct timespec retry = { 0, 100 * 1000 * 1000 };
            nanosleep(&retry, NULL);
        }
    }
    if (client.fd == -1) {
        fprintf(stderr, "PG_DEMO: pg_open failed after retries: errno=%d (%s)\n", errno,
                strerror(errno));
        return EXIT_FAILURE;
    }
    if (pg_register_ex(&client, name, (uint32_t)period_ms,
                       (uint32_t)deadline_ms, policy,
                       (uint32_t)demote_floor) != 0) {
        fprintf(stderr, "PG_DEMO: pg_register failed: errno=%d (%s)\n", errno,
                strerror(errno));
        pg_close(&client);
        return EXIT_FAILURE;
    }
    printf("PG_DEMO: registered id=%u name=%s period=%ldms deadline=%ldms "
           "policy=%u pid=%d prio=%ld demote_floor=%ld\n",
           client.id, name, period_ms, deadline_ms, policy, (int)getpid(),
           prio, demote_floor);
    if (miss_at >= 0)
        printf("PG_DEMO: fault injection armed at iteration %ld "
               "(%ld ms %s stall)\n", miss_at, stall_ms,
               busy ? "busy" : "sleep");
    if (miss_every > 0)
        printf("PG_DEMO: recurring fault every %ld iterations "
               "(%ld ms %s stall)\n", miss_every, stall_ms,
               busy ? "busy" : "sleep");

    clock_gettime(CLOCK_MONOTONIC, &next);
    {
        long long win_max_jitter = 0; /* per-report-window max jitter,
                                         reset at every progress print:
                                         shows recovery after a fault
                                         instead of a cumulative max */
        for (i = 0; i < iterations; i++) {
        /* Absolute-time sleep to the next period boundary. */
        next.tv_nsec += period_ms * 1000000L;
        while (next.tv_nsec >= 1000000000L) {
            next.tv_nsec -= 1000000000L;
            next.tv_sec++;
        }
        if (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL) != 0)
            break;

        do_work();

        if (i == miss_at ||
            (miss_every > 0 && i > 0 && (i % miss_every) == 0)) {
            /* Fault injection: stall before the heartbeat so the
             * server must detect the miss. A busy stall also starves
             * lower-priority tasks until PulseGuard demotes us. */
            printf("PG_DEMO: *** injecting %ld ms %s stall at iter %ld ***\n",
                   stall_ms, busy ? "busy" : "sleep", i);
            if (busy) {
                busy_stall(stall_ms);
            } else {
                struct timespec stall = { stall_ms / 1000,
                    (stall_ms % 1000) * 1000 * 1000 };
                nanosleep(&stall, NULL);
            }
        }

        if (pg_heartbeat(&client, &stats) != 0) {
            fprintf(stderr, "PG_DEMO: heartbeat failed at iter %ld: errno=%d (%s)\n",
                    i, errno, strerror(errno));
            break;
        }
        if (stats.last_jitter_us > win_max_jitter)
            win_max_jitter = stats.last_jitter_us;
        if ((i + 1) % report_every == 0) {
            printf("PG_DEMO: iter=%ld hb=%llu misses=%llu "
                   "max_jitter_us=%lld win_max_jitter_us=%lld "
                   "last_jitter_us=%lld\n",
                   i + 1,
                   (unsigned long long)stats.hb_count,
                   (unsigned long long)stats.miss_count,
                   (long long)stats.max_jitter_us,
                   (long long)win_max_jitter,
                   (long long)stats.last_jitter_us);
            win_max_jitter = 0;
        }
        }
    }

    if (pg_stats(&client, &stats) == 0) {
        printf("PG_DEMO: done iterations=%ld heartbeats=%llu misses=%llu "
               "max_jitter_us=%lld\n",
               i,
               (unsigned long long)stats.hb_count,
               (unsigned long long)stats.miss_count,
               (long long)stats.max_jitter_us);
    } else {
        printf("PG_DEMO: done iterations=%ld (final stats unavailable: %s)\n",
               i, strerror(errno));
    }
    pg_close(&client);
    return EXIT_SUCCESS;
}
