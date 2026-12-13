/*
 * breakerd - a QNX resource manager that is the only way to move a breaker.
 *
 *   /dev/breaker/Q1   feeder breaker Q1
 *   /dev/breaker/Q2   feeder breaker Q2
 *   /dev/breaker/ES2  earth switch of feeder 2
 *
 *   read:   "Q1 CLOSED\n" or "Q1 OPEN\n"            (anyone)
 *   write:  "SELECT OPEN" | "SELECT CLOSE"           (the outstation's uid only)
 *           "EXECUTE OPEN" | "EXECUTE CLOSE" | "CANCEL"
 *
 * The rules live here, in the driver, so they hold whoever asks:
 *   - only a process running as the outstation's uid may open a breaker for
 *     writing; everyone else, root included, gets EACCES ("Permission denied");
 *   - a breaker moves only on an EXECUTE that matches a SELECT made by the same
 *     process within the select timeout (EPERM, or ETIMEDOUT when too late);
 *   - the interlock table is applied at SELECT and again at EXECUTE (EPERM).
 *
 * breakerd attaches its paths as root, then drops to its own uid.
 *
 * Copyright (c) 2026 the No Rogue Trip authors
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>

#ifndef _IO_READ_GET_NBYTES
#define _IO_READ_GET_NBYTES(m) ((m)->i.nbytes)
#endif
#ifndef _IO_WRITE_GET_NBYTES
#define _IO_WRITE_GET_NBYTES(m) ((m)->i.nbytes)
#endif

#define SELECT_TIMEOUT_MS 10000

enum { OPEN = 1, CLOSED = 2 }; /* the IEC 60870-5 double point values OFF and ON */

struct breaker {
    iofunc_attr_t attr; /* first member: the resource manager hands us &attr */
    const char *name;
    int state;
    int sel_value; /* 0 = nothing selected */
    pid_t sel_pid;
    uint64_t sel_ms;
    char text[32];
};

static struct breaker breakers[] = {
    { .name = "Q1", .state = CLOSED },
    { .name = "Q2", .state = OPEN },
    { .name = "ES2", .state = CLOSED },
};
#define NBREAKERS (sizeof breakers / sizeof breakers[0])

/* <target> may not go to <value> while <other> is <other_state> */
static const struct interlock {
    const char *target;
    int value;
    const char *other;
    int other_state;
    const char *why;
} interlocks[] = {
    { "Q2", CLOSED, "ES2", CLOSED, "earth switch ES2 is closed" },
    { "ES2", CLOSED, "Q2", CLOSED, "breaker Q2 is closed" },
};
#define NINTERLOCKS (sizeof interlocks / sizeof interlocks[0])

static uid_t writer_uid = 1001; /* the outstation */
static unsigned long n_accepted, n_refused;

static void say(const char *fmt, ...)
{
    struct timespec ts;
    struct tm tm;
    char t[16];
    va_list ap;

    clock_gettime(CLOCK_REALTIME, &ts);
    gmtime_r(&ts.tv_sec, &tm);
    strftime(t, sizeof t, "%H:%M:%S", &tm);
    printf("%s.%03ldZ breakerd: ", t, ts.tv_nsec / 1000000L);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf(" [accepted %lu, refused %lu]\n", n_accepted, n_refused);
    fflush(stdout);
}

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static const char *state_name(int s)
{
    return s == CLOSED ? "CLOSED" : s == OPEN ? "OPEN" : "?";
}

static struct breaker *find(const char *name)
{
    for (size_t i = 0; i < NBREAKERS; i++)
        if (strcmp(breakers[i].name, name) == 0)
            return &breakers[i];
    return NULL;
}

static const char *interlocked(const struct breaker *b, int value)
{
    for (size_t i = 0; i < NINTERLOCKS; i++) {
        const struct interlock *r = &interlocks[i];
        const struct breaker *o;
        if (strcmp(r->target, b->name) || r->value != value)
            continue;
        o = find(r->other);
        if (o && o->state == r->other_state)
            return r->why;
    }
    return NULL;
}

static int command(struct breaker *b, const char *cmd, pid_t pid)
{
    char verb[16] = "", arg[16] = "";
    int value;
    const char *why;
    uint64_t now = now_ms();

    sscanf(cmd, "%15s %15s", verb, arg);
    if (strcmp(verb, "CANCEL") == 0) {
        b->sel_value = 0;
        say("%s: selection cancelled by pid %d", b->name, (int)pid);
        return EOK;
    }
    value = strcmp(arg, "OPEN") == 0 ? OPEN : strcmp(arg, "CLOSE") == 0 ? CLOSED : 0;
    if (value == 0 || (strcmp(verb, "SELECT") && strcmp(verb, "EXECUTE"))) {
        n_refused++;
        say("refused: \"%s\" to %s from pid %d: not a command", cmd, b->name, (int)pid);
        return EINVAL;
    }
    why = interlocked(b, value);

    if (strcmp(verb, "SELECT") == 0) {
        if (why) {
            n_refused++;
            say("refused: SELECT %s %s from pid %d: interlock, %s", arg, b->name, (int)pid, why);
            return EPERM;
        }
        b->sel_value = value;
        b->sel_pid = pid;
        b->sel_ms = now;
        n_accepted++;
        say("accepted: SELECT %s %s from pid %d", arg, b->name, (int)pid);
        return EOK;
    }

    /* EXECUTE */
    if (b->sel_value != value || b->sel_pid != pid) {
        b->sel_value = 0;
        n_refused++;
        say("refused: EXECUTE %s %s from pid %d: no matching SELECT", arg, b->name, (int)pid);
        return EPERM;
    }
    b->sel_value = 0;
    if (now - b->sel_ms > SELECT_TIMEOUT_MS) {
        n_refused++;
        say("refused: EXECUTE %s %s from pid %d: select timed out after %llu ms", arg, b->name, (int)pid,
            (unsigned long long)(now - b->sel_ms));
        return ETIMEDOUT;
    }
    if (why) {
        n_refused++;
        say("refused: EXECUTE %s %s from pid %d: interlock, %s", arg, b->name, (int)pid, why);
        return EPERM;
    }
    n_accepted++;
    say("accepted: EXECUTE %s %s from pid %d: %s %s -> %s", arg, b->name, (int)pid, b->name, state_name(b->state),
        state_name(value));
    b->state = value;
    return EOK;
}

static int b_open(resmgr_context_t *ctp, io_open_t *msg, RESMGR_HANDLE_T *handle, void *extra)
{
    struct breaker *b = (struct breaker *)handle;

    if (msg->connect.ioflag & _IO_FLAG_WR) {
        struct _client_info info;
        if (ConnectClientInfo(ctp->info.scoid, &info, 0) == -1)
            return errno;
        if (info.cred.euid != writer_uid) {
            n_refused++;
            say("refused: write open of /dev/breaker/%s by pid %d (uid %d): only uid %d may command breakers", b->name,
                (int)ctp->info.pid, (int)info.cred.euid, (int)writer_uid);
            return EACCES;
        }
    }
    return iofunc_open_default(ctp, msg, &b->attr, extra);
}

static int b_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb)
{
    struct breaker *b = (struct breaker *)ocb->attr;
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);
    int len;
    size_t n = 0;

    if (status != EOK)
        return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE)
        return ENOSYS;
    len = snprintf(b->text, sizeof b->text, "%s %s\n", b->name, state_name(b->state));
    if (ocb->offset < len) {
        n = (size_t)(len - ocb->offset);
        if (n > _IO_READ_GET_NBYTES(msg))
            n = _IO_READ_GET_NBYTES(msg);
    }
    _IO_SET_READ_NBYTES(ctp, n);
    if (n == 0)
        return _RESMGR_NPARTS(0);
    SETIOV(ctp->iov, b->text + ocb->offset, n);
    ocb->offset += n;
    return _RESMGR_NPARTS(1);
}

static int b_write(resmgr_context_t *ctp, io_write_t *msg, RESMGR_OCB_T *ocb)
{
    struct breaker *b = (struct breaker *)ocb->attr;
    int status = iofunc_write_verify(ctp, msg, ocb, NULL);
    size_t n, len;
    char buf[48];

    if (status != EOK)
        return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE)
        return ENOSYS;
    n = _IO_WRITE_GET_NBYTES(msg);
    len = n < sizeof buf - 1 ? n : sizeof buf - 1;
    if (resmgr_msgread(ctp, buf, len, sizeof msg->i) == -1)
        return errno;
    buf[len] = '\0';
    buf[strcspn(buf, "\r\n")] = '\0';
    status = command(b, buf, ctp->info.pid);
    if (status != EOK)
        return status;
    _IO_SET_WRITE_NBYTES(ctp, n);
    return EOK;
}

int main(int argc, char **argv)
{
    static resmgr_connect_funcs_t cf;
    static resmgr_io_funcs_t iof;
    resmgr_attr_t rattr;
    dispatch_t *dpp;
    dispatch_context_t *ctp;
    int run_uid = 1002, opt;

    while ((opt = getopt(argc, argv, "u:w:")) != -1) {
        if (opt == 'u')
            run_uid = atoi(optarg);
        else if (opt == 'w')
            writer_uid = (uid_t)atoi(optarg);
        else {
            fprintf(stderr, "usage: breakerd [-u run_uid] [-w writer_uid]\n");
            return 2;
        }
    }

    if ((dpp = dispatch_create()) == NULL) {
        perror("dispatch_create");
        return 1;
    }
    memset(&rattr, 0, sizeof rattr);
    rattr.nparts_max = 1;
    rattr.msg_max_size = 256;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cf, _RESMGR_IO_NFUNCS, &iof);
    cf.open = b_open;
    iof.read = b_read;
    iof.write = b_write;

    for (size_t i = 0; i < NBREAKERS; i++) {
        struct breaker *b = &breakers[i];
        char path[64];
        iofunc_attr_init(&b->attr, S_IFCHR | 0644, NULL, NULL);
        b->attr.uid = writer_uid;
        b->attr.gid = writer_uid;
        snprintf(path, sizeof path, "/dev/breaker/%s", b->name);
        if (resmgr_attach(dpp, &rattr, path, _FTYPE_ANY, 0, &cf, &iof, &b->attr) == -1) {
            perror(path);
            return 1;
        }
        say("%s attached, %s", path, state_name(b->state));
    }

    if (getuid() == 0 && (setgroups(0, NULL) == -1 || setgid(run_uid) == -1 || setuid(run_uid) == -1)) {
        perror("dropping root");
        return 1;
    }
    say("running as uid %d; only uid %d may open a breaker for writing; select timeout %d ms", (int)getuid(),
        (int)writer_uid, SELECT_TIMEOUT_MS);

    ctp = dispatch_context_alloc(dpp);
    for (;;) {
        if ((ctp = dispatch_block(ctp)) == NULL) {
            perror("dispatch_block");
            return 1;
        }
        dispatch_handler(ctp);
    }
}
