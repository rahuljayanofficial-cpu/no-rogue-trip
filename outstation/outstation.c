/*
 * outstation - IEC 60870-5-104 outstation for one substation bay, over TLS only.
 *
 * Built on lib60870 (https://github.com/mz-automation/lib60870), ported to QNX 8.0.
 *
 *   TLS port 19998. A control centre must present the one allowed client
 *   certificate, issued by the substation CA; everything else fails the handshake.
 *
 *   point   status (M_DP_TB_1)   command (C_DC_NA_1, select-before-operate)
 *   Q1      IOA 101               IOA 1101
 *   Q2      IOA 102               IOA 1102
 *   ES2     IOA 202               IOA 1202
 *
 *   A command moves a breaker only as SELECT then EXECUTE, same connection,
 *   same value, within the select timeout. The outstation never moves a breaker
 *   itself: it writes "SELECT ..." and "EXECUTE ..." to /dev/breaker/<name>,
 *   served by breakerd, which applies the same rules and the interlock table
 *   again and lets no other process write.
 *
 * Copyright (c) 2026 the No Rogue Trip authors
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "cs104_slave.h"
#include "hal_thread.h"
#include "hal_time.h"
#include "tls_config.h"

#define SELECT_TIMEOUT_MS 10000
#define COMMON_ADDRESS 1
#define QOI_STATION 20

struct bay_point {
    const char *name;
    int status_ioa;
    int command_ioa;
    int fd;              /* write handle on /dev/breaker/<name> */
    uint64_t changed_ms; /* wall clock, for the CP56Time2a time tag */
    IMasterConnection sel_con;
    int sel_value; /* 0 = nothing selected */
    uint64_t sel_ms;
};

static struct bay_point points[] = {
    { .name = "Q1", .status_ioa = 101, .command_ioa = 1101, .fd = -1 },
    { .name = "Q2", .status_ioa = 102, .command_ioa = 1102, .fd = -1 },
    { .name = "ES2", .status_ioa = 202, .command_ioa = 1202, .fd = -1 },
};
#define NPOINTS (sizeof points / sizeof points[0])

static struct {
    unsigned long select_accepted, execute_accepted;
    unsigned long refused_no_select, refused_timeout, refused_interlock, refused_other_connection;
    unsigned long refused_invalid, refused_device, refused_tls;
} cnt;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t tls_lock = PTHREAD_MUTEX_INITIALIZER;
static int tls_pending; /* a TCP connection waits for its TLS handshake */
static CS104_Slave slave;
static volatile sig_atomic_t running = 1;

static void say(const char *fmt, ...)
{
    struct timespec ts;
    struct tm tm;
    char t[16];
    va_list ap;

    clock_gettime(CLOCK_REALTIME, &ts);
    gmtime_r(&ts.tv_sec, &tm);
    strftime(t, sizeof t, "%H:%M:%S", &tm);
    printf("%s.%03ldZ outstation: ", t, ts.tv_nsec / 1000000L);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
}

static void say_counts(void)
{
    say("counts: select accepted %lu, execute accepted %lu; refused: execute without select %lu, select timed out %lu, "
        "interlock %lu, selected by another connection %lu, invalid %lu, device %lu; TLS handshakes refused %lu",
        cnt.select_accepted, cnt.execute_accepted, cnt.refused_no_select, cnt.refused_timeout, cnt.refused_interlock,
        cnt.refused_other_connection, cnt.refused_invalid, cnt.refused_device, cnt.refused_tls);
}

static uint64_t mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static const char *value_name(int v)
{
    return v == IEC60870_DOUBLE_POINT_ON ? "CLOSE" : v == IEC60870_DOUBLE_POINT_OFF ? "OPEN" : "INVALID";
}

/* IEC60870_DOUBLE_POINT_ON (closed), _OFF (open) or _INDETERMINATE */
static DoublePointValue dev_state(const struct bay_point *p)
{
    char path[64], buf[32];
    ssize_t n;
    int fd;

    snprintf(path, sizeof path, "/dev/breaker/%s", p->name);
    if ((fd = open(path, O_RDONLY)) < 0)
        return IEC60870_DOUBLE_POINT_INDETERMINATE;
    n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0)
        return IEC60870_DOUBLE_POINT_INDETERMINATE;
    buf[n] = '\0';
    if (strstr(buf, " CLOSED"))
        return IEC60870_DOUBLE_POINT_ON;
    if (strstr(buf, " OPEN"))
        return IEC60870_DOUBLE_POINT_OFF;
    return IEC60870_DOUBLE_POINT_INDETERMINATE;
}

/* 0 or the errno breakerd answered with */
static int dev_cmd(const struct bay_point *p, const char *verb, int value)
{
    char cmd[32];
    int len = value ? snprintf(cmd, sizeof cmd, "%s %s", verb, value_name(value))
                    : snprintf(cmd, sizeof cmd, "%s", verb);
    return write(p->fd, cmd, (size_t)len) == len ? 0 : errno;
}

static CS101_ASDU status_asdu(CS101_AppLayerParameters al, CS101_CauseOfTransmission cot, const struct bay_point *p)
{
    CS101_ASDU asdu = CS101_ASDU_create(al, false, cot, 0, COMMON_ADDRESS, false, false);
    struct sCP56Time2a t;
    InformationObject io;

    CP56Time2a_createFromMsTimestamp(&t, p->changed_ms);
    io = (InformationObject)DoublePointWithCP56Time2a_create(NULL, p->status_ioa, dev_state(p), IEC60870_QUALITY_GOOD,
                                                             &t);
    CS101_ASDU_addInformationObject(asdu, io);
    InformationObject_destroy(io);
    return asdu;
}

static bool interrogation_handler(void *param, IMasterConnection con, CS101_ASDU asdu, uint8_t qoi)
{
    CS101_AppLayerParameters al = IMasterConnection_getApplicationLayerParameters(con);
    (void)param;

    if (qoi != QOI_STATION) {
        IMasterConnection_sendACT_CON(con, asdu, true);
        return true;
    }
    IMasterConnection_sendACT_CON(con, asdu, false);
    for (size_t i = 0; i < NPOINTS; i++) {
        CS101_ASDU a = status_asdu(al, CS101_COT_INTERROGATED_BY_STATION, &points[i]);
        IMasterConnection_sendASDU(con, a);
        CS101_ASDU_destroy(a);
    }
    IMasterConnection_sendACT_TERM(con, asdu);
    say("interrogation answered: Q1 %s, Q2 %s, ES2 %s", dev_state(&points[0]) == IEC60870_DOUBLE_POINT_ON ? "CLOSED" : "OPEN",
        dev_state(&points[1]) == IEC60870_DOUBLE_POINT_ON ? "CLOSED" : "OPEN",
        dev_state(&points[2]) == IEC60870_DOUBLE_POINT_ON ? "CLOSED" : "OPEN");
    return true;
}

static struct bay_point *point_for_command(int ioa)
{
    for (size_t i = 0; i < NPOINTS; i++)
        if (points[i].command_ioa == ioa)
            return &points[i];
    return NULL;
}

/* refuse with a negative confirmation; cot is the cause to answer with */
static void refuse(IMasterConnection con, CS101_ASDU asdu, CS101_CauseOfTransmission cot, unsigned long *counter,
                   const char *fmt, ...)
{
    char why[160];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(why, sizeof why, fmt, ap);
    va_end(ap);
    (*counter)++;
    CS101_ASDU_setCOT(asdu, cot);
    CS101_ASDU_setNegative(asdu, true);
    IMasterConnection_sendASDU(con, asdu);
    say("refused: %s (negative confirmation, cause %d)", why, (int)cot);
}

static void handle_double_command(IMasterConnection con, CS101_ASDU asdu, const char *peer)
{
    CS101_CauseOfTransmission cot = CS101_ASDU_getCOT(asdu);
    InformationObject io = CS101_ASDU_getElement(asdu, 0);
    int ioa, value;
    bool select;
    struct bay_point *p;
    uint64_t now = mono_ms();
    int err;

    if (io == NULL) {
        refuse(con, asdu, CS101_COT_ACTIVATION_CON, &cnt.refused_invalid, "empty command from %s", peer);
        return;
    }
    ioa = InformationObject_getObjectAddress(io);
    value = DoubleCommand_getState((DoubleCommand)io);
    select = DoubleCommand_isSelect((DoubleCommand)io);
    InformationObject_destroy(io);
    p = point_for_command(ioa);

    if (p == NULL) {
        refuse(con, asdu, CS101_COT_UNKNOWN_IOA, &cnt.refused_invalid, "command to unknown IOA %d from %s", ioa, peer);
        return;
    }
    if (cot == CS101_COT_DEACTIVATION) {
        if (p->sel_con == con)
            p->sel_value = 0;
        dev_cmd(p, "CANCEL", 0);
        CS101_ASDU_setCOT(asdu, CS101_COT_DEACTIVATION_CON);
        IMasterConnection_sendASDU(con, asdu);
        say("accepted: cancel of the selection on %s from %s", p->name, peer);
        return;
    }
    if (cot != CS101_COT_ACTIVATION) {
        refuse(con, asdu, CS101_COT_UNKNOWN_COT, &cnt.refused_invalid, "%s with cause %d from %s", p->name, (int)cot, peer);
        return;
    }
    if (value != IEC60870_DOUBLE_POINT_ON && value != IEC60870_DOUBLE_POINT_OFF) {
        refuse(con, asdu, CS101_COT_ACTIVATION_CON, &cnt.refused_invalid, "%s with invalid value %d from %s", p->name,
               value, peer);
        return;
    }

    if (select) {
        if (p->sel_value && p->sel_con != con && now - p->sel_ms <= SELECT_TIMEOUT_MS) {
            refuse(con, asdu, CS101_COT_ACTIVATION_CON, &cnt.refused_other_connection,
                   "SELECT %s %s from %s: selected by another connection", value_name(value), p->name, peer);
            return;
        }
        err = dev_cmd(p, "SELECT", value);
        if (err == EPERM) {
            refuse(con, asdu, CS101_COT_ACTIVATION_CON, &cnt.refused_interlock,
                   "SELECT %s %s from %s: interlock (breakerd: %s)", value_name(value), p->name, peer, strerror(err));
            return;
        }
        if (err) {
            refuse(con, asdu, CS101_COT_ACTIVATION_CON, &cnt.refused_device, "SELECT %s %s from %s: breakerd: %s",
                   value_name(value), p->name, peer, strerror(err));
            return;
        }
        p->sel_con = con;
        p->sel_value = value;
        p->sel_ms = now;
        cnt.select_accepted++;
        IMasterConnection_sendACT_CON(con, asdu, false);
        say("accepted: SELECT %s %s from %s; execute within %d ms", value_name(value), p->name, peer, SELECT_TIMEOUT_MS);
        return;
    }

    /* EXECUTE */
    if (p->sel_value == 0 || p->sel_con != con || p->sel_value != value) {
        p->sel_value = 0;
        refuse(con, asdu, CS101_COT_ACTIVATION_CON, &cnt.refused_no_select,
               "EXECUTE %s %s from %s: no matching SELECT on this connection", value_name(value), p->name, peer);
        return;
    }
    p->sel_value = 0;
    if (now - p->sel_ms > SELECT_TIMEOUT_MS) {
        dev_cmd(p, "CANCEL", 0);
        refuse(con, asdu, CS101_COT_ACTIVATION_CON, &cnt.refused_timeout,
               "EXECUTE %s %s from %s: select timed out after %llu ms", value_name(value), p->name, peer,
               (unsigned long long)(now - p->sel_ms));
        return;
    }
    err = dev_cmd(p, "EXECUTE", value);
    if (err) {
        refuse(con, asdu, CS101_COT_ACTIVATION_CON, err == EPERM ? &cnt.refused_interlock : &cnt.refused_device,
               "EXECUTE %s %s from %s: breakerd: %s", value_name(value), p->name, peer, strerror(err));
        return;
    }
    p->changed_ms = Hal_getTimeInMs();
    cnt.execute_accepted++;
    IMasterConnection_sendACT_CON(con, asdu, false);
    IMasterConnection_sendACT_TERM(con, asdu);
    say("accepted: EXECUTE %s %s from %s %llu ms after its SELECT; %s is now %s", value_name(value), p->name, peer,
        (unsigned long long)(now - p->sel_ms), p->name, dev_state(p) == IEC60870_DOUBLE_POINT_ON ? "CLOSED" : "OPEN");
    {
        CS101_ASDU a = status_asdu(CS104_Slave_getAppLayerParameters(slave), CS101_COT_SPONTANEOUS, p);
        CS104_Slave_enqueueASDU(slave, a);
        CS101_ASDU_destroy(a);
    }
}

static bool asdu_handler(void *param, IMasterConnection con, CS101_ASDU asdu)
{
    char peer[64] = "";
    (void)param;

    if (CS101_ASDU_getTypeID(asdu) != C_DC_NA_1)
        return false; /* lib60870 answers "unknown type" */
    IMasterConnection_getPeerAddress(con, peer, sizeof peer);
    pthread_mutex_lock(&lock);
    handle_double_command(con, asdu, peer);
    say_counts();
    pthread_mutex_unlock(&lock);
    return true;
}

static bool connection_request(void *param, const char *ip)
{
    (void)param;
    pthread_mutex_lock(&tls_lock);
    tls_pending = 1;
    pthread_mutex_unlock(&tls_lock);
    say("TCP connection from %s, TLS handshake next", ip);
    return true;
}

static void connection_event(void *param, IMasterConnection con, CS104_PeerConnectionEvent ev)
{
    static const char *names[] = { "opened", "closed", "activated (STARTDT)", "deactivated (STOPDT)" };
    char peer[64] = "";
    (void)param;

    IMasterConnection_getPeerAddress(con, peer, sizeof peer);
    if (ev == CS104_CON_EVENT_CONNECTION_OPENED) {
        pthread_mutex_lock(&tls_lock);
        tls_pending = 0;
        pthread_mutex_unlock(&tls_lock);
    }
    say("connection %s %s", peer, (unsigned)ev < 4 ? names[ev] : "?");
    if (ev == CS104_CON_EVENT_CONNECTION_CLOSED) {
        pthread_mutex_lock(&lock);
        for (size_t i = 0; i < NPOINTS; i++)
            if (points[i].sel_con == con) {
                points[i].sel_con = NULL;
                points[i].sel_value = 0;
            }
        pthread_mutex_unlock(&lock);
    }
}

/* plain words for the alarms a refused client causes; the code stays in the log */
static const char *tls_reason(int code, const char *message)
{
    switch (code) {
    case TLS_EVENT_CODE_ALM_CERT_REQUIRED:
        return "the client sent no certificate";
    case TLS_EVENT_CODE_ALM_CERT_VALIDATION_FAILED:
        return "the client certificate is missing or invalid";
    case TLS_EVENT_CODE_ALM_CERT_NOT_CONFIGURED:
        return "the client certificate is not on the outstation's list";
    case TLS_EVENT_CODE_ALM_CERT_NOT_TRUSTED:
    case TLS_EVENT_CODE_ALM_CA_CERT_NOT_AVAILABLE:
        return "the client certificate is not from the substation CA";
    case TLS_EVENT_CODE_ALM_BAD_CERT:
        return "the client certificate is malformed";
    case TLS_EVENT_CODE_ALM_CERT_EXPIRED:
        return "the client certificate has expired";
    case TLS_EVENT_CODE_ALM_CERT_REVOKED:
        return "the client certificate is revoked";
    case TLS_EVENT_CODE_ALM_NO_CIPHER:
        return "no common cipher suite";
    case TLS_EVENT_CODE_ALM_HANDSHAKE_FAILED_UNKNOWN_REASON:
        return "the TLS handshake failed";
    default:
        return message;
    }
}

static void tls_event(void *param, TLSEventLevel level, int code, const char *message, TLSConnection con)
{
    (void)param;
    (void)con;
    if (level == TLS_SEC_EVT_INCIDENT) {
        /* one refusal per failed handshake: its first alarm says why */
        pthread_mutex_lock(&tls_lock);
        if (tls_pending) {
            tls_pending = 0;
            cnt.refused_tls++;
            say("refused: TLS handshake: %s (alarm %d)", tls_reason(code, message), code);
            say_counts();
        } else
            say("TLS alarm %d: %s", code, message);
        pthread_mutex_unlock(&tls_lock);
    } else
        say("TLS %s %d: %s", level == TLS_SEC_EVT_WARNING ? "warning" : "info", code, message);
}

static void on_signal(int sig)
{
    (void)sig;
    running = 0;
}

int main(int argc, char **argv)
{
    const char *dir = ".";
    int run_uid = -1, port = 19998, opt;
    char key[256], crt[256], ca[256], allowed[256];
    TLSConfiguration tls;

    while ((opt = getopt(argc, argv, "d:u:p:")) != -1) {
        if (opt == 'd')
            dir = optarg;
        else if (opt == 'u')
            run_uid = atoi(optarg);
        else if (opt == 'p')
            port = atoi(optarg);
        else {
            fprintf(stderr, "usage: outstation [-d certdir] [-u run_uid] [-p port]\n");
            return 2;
        }
    }
    snprintf(key, sizeof key, "%s/outstation.key", dir);
    snprintf(crt, sizeof crt, "%s/outstation.crt", dir);
    snprintf(ca, sizeof ca, "%s/ca.crt", dir);
    snprintf(allowed, sizeof allowed, "%s/control-centre.crt", dir);

    tls = TLSConfiguration_create();
    TLSConfiguration_setChainValidation(tls, true);
    TLSConfiguration_setAllowOnlyKnownCertificates(tls, true);
    TLSConfiguration_setMinTlsVersion(tls, TLS_VERSION_TLS_1_2);
    TLSConfiguration_setEventHandler(tls, tls_event, NULL);
    if (!TLSConfiguration_setOwnKeyFromFile(tls, key, NULL) || !TLSConfiguration_setOwnCertificateFromFile(tls, crt) ||
        !TLSConfiguration_addCACertificateFromFile(tls, ca) || !TLSConfiguration_addAllowedCertificateFromFile(tls, allowed)) {
        say("cannot load the TLS files from %s", dir);
        return 1;
    }

    /* drop root before opening the breakers: breakerd lets only this uid write */
    if (run_uid >= 0 && getuid() == 0 && (setgroups(0, NULL) == -1 || setgid(run_uid) == -1 || setuid(run_uid) == -1)) {
        perror("dropping root");
        return 1;
    }
    for (size_t i = 0; i < NPOINTS; i++) {
        char path[64];
        snprintf(path, sizeof path, "/dev/breaker/%s", points[i].name);
        if ((points[i].fd = open(path, O_WRONLY)) < 0) {
            say("cannot open %s for writing: %s", path, strerror(errno));
            return 1;
        }
        points[i].changed_ms = Hal_getTimeInMs();
    }

    slave = CS104_Slave_createSecure(100, 100, tls);
    CS104_Slave_setLocalAddress(slave, "0.0.0.0");
    CS104_Slave_setLocalPort(slave, port);
    CS104_Slave_setServerMode(slave, CS104_MODE_SINGLE_REDUNDANCY_GROUP);
    CS104_Slave_setInterrogationHandler(slave, interrogation_handler, NULL);
    CS104_Slave_setASDUHandler(slave, asdu_handler, NULL);
    CS104_Slave_setConnectionRequestHandler(slave, connection_request, NULL);
    CS104_Slave_setConnectionEventHandler(slave, connection_event, NULL);
    CS104_Slave_start(slave);
    if (!CS104_Slave_isRunning(slave)) {
        say("cannot listen on port %d", port);
        return 1;
    }
    say("listening on TLS port %d as uid %d; allowed client: %s; select timeout %d ms", port, (int)getuid(), allowed,
        SELECT_TIMEOUT_MS);

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    while (running)
        Thread_sleep(100);

    pthread_mutex_lock(&lock);
    say_counts();
    pthread_mutex_unlock(&lock);
    CS104_Slave_stop(slave);
    CS104_Slave_destroy(slave);
    TLSConfiguration_destroy(tls);
    return 0;
}
