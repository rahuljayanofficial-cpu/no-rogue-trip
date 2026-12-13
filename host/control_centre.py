"""Control centre for the No Rogue Trip demo: IEC 60870-5-104 over TLS, using c104.

Runs four steps against the outstation on QNX and prints what each one got:
  1. with the one accepted client certificate: general interrogation, then
     open feeder breaker Q1 with select-then-execute          (expected: accepted)
  2. on the same connection: open earth switch ES2 with a direct execute,
     no select first                                           (expected: refused)
  3. on the same connection: close Q2 with select-then-execute while ES2 is
     closed (interlock)                                        (expected: refused)
  4. clients with other certificates: one issued by the same CA but not on the
     outstation's list, one with the same names from another CA (expected: no connection)

Usage: python control_centre.py --certs DIR [--host 127.0.0.1] [--port 19998]
"""
import argparse
import datetime
import sys
import time

import c104


def log(msg):
    now = datetime.datetime.now(datetime.timezone.utc).strftime("%H:%M:%S.%f")[:-3]
    print(f"{now}Z control-centre: {msg}", flush=True)


def transport(certs, name):
    tls = c104.TransportSecurity(validate=True, only_known=True)
    tls.set_certificate(cert=f"{certs}/{name}.crt", key=f"{certs}/{name}.key")
    tls.set_ca_certificate(cert=f"{certs}/ca.crt")
    tls.add_allowed_remote_certificate(cert=f"{certs}/outstation.crt")
    tls.set_version(min=c104.TlsVersion.TLS_1_2, max=c104.TlsVersion.TLS_1_2)
    return tls


def connect(args, name, wait_s):
    client = c104.Client(transport_security=transport(args.certs, name))
    con = client.add_connection(ip=args.host, port=args.port, init=c104.Init.INTERROGATION)
    station = con.add_station(common_address=1)
    pts = {n: station.add_point(io_address=ioa, type=c104.Type.M_DP_TB_1) for n, ioa in (("Q1", 101), ("Q2", 102), ("ES2", 202))}
    sbo = c104.CommandMode.SELECT_AND_EXECUTE
    pts["cmd Q1"] = station.add_point(io_address=1101, type=c104.Type.C_DC_NA_1, command_mode=sbo)
    pts["cmd Q2"] = station.add_point(io_address=1102, type=c104.Type.C_DC_NA_1, command_mode=sbo)
    pts["cmd ES2"] = station.add_point(io_address=1202, type=c104.Type.C_DC_NA_1, command_mode=c104.CommandMode.DIRECT)
    client.start()
    end = time.time() + wait_s
    while time.time() < end and not con.is_connected:
        time.sleep(0.1)
    return client, con, pts


def state(point):
    return {c104.Double.ON: "CLOSED", c104.Double.OFF: "OPEN"}.get(point.value, str(point.value))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--certs", required=True)
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=19998)
    args = ap.parse_args()
    results = {"accepted": 0, "refused": 0}

    def expect(what, got, want):
        results["accepted" if got else "refused"] += 1
        log(f"{what}: {'accepted' if got else 'refused'} ({'as expected' if got == want else 'NOT AS EXPECTED'})")
        return got == want

    ok = True
    log(f"step 1: connecting to {args.host}:{args.port} with the control-centre certificate")
    client, con, pts = connect(args, "control-centre", 20)
    if not con.is_connected:
        log("could not connect with the accepted certificate")
        return 1
    status = {n: pts[n] for n in ("Q1", "Q2", "ES2")}
    q1, q2, es2 = pts["cmd Q1"], pts["cmd Q2"], pts["cmd ES2"]
    time.sleep(2)
    log("connected over TLS; interrogation: " + ", ".join(f"{n} {state(p)}" for n, p in status.items()))

    q1.info = c104.DoubleCmd(state=c104.Double.OFF)
    ok &= expect("open Q1, select then execute", q1.transmit(cause=c104.Cot.ACTIVATION), True)
    time.sleep(1)
    log(f"Q1 is now {state(status['Q1'])} (spontaneous update from the outstation)")

    log("step 2: open ES2 with a direct execute, no select")
    es2.info = c104.DoubleCmd(state=c104.Double.OFF)
    ok &= expect("open ES2, direct execute", es2.transmit(cause=c104.Cot.ACTIVATION), False)

    log("step 3: close Q2 while earth switch ES2 is closed")
    q2.info = c104.DoubleCmd(state=c104.Double.ON)
    ok &= expect("close Q2, select then execute", q2.transmit(cause=c104.Cot.ACTIVATION), False)
    time.sleep(0.5)
    log("states now: " + ", ".join(f"{n} {state(p)}" for n, p in status.items()))
    client.stop()
    time.sleep(1)

    for name in ("intruder", "rogue"):
        log(f"step 4: connecting with the {name} certificate")
        c, cn, _ = connect(args, name, 8)
        ok &= expect(f"TLS connection with the {name} certificate", cn.is_connected, False)
        c.stop()
        time.sleep(1)

    log(f"done: {results['accepted']} accepted, {results['refused']} refused; all as expected: {ok}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
