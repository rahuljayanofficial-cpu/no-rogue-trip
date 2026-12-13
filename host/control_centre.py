"""Control centre for the No Rogue Trip demo: IEC 60870-5-104 over TLS.

One counted run against the outstation on QNX. Each step prints what it got:

  with c104 and the one accepted client certificate
    1. general interrogation, then open feeder breaker Q1, select then execute   accepted
    2. open earth switch ES2 with a direct execute, no select                     refused
    3. close Q2, select then execute, while ES2 is closed (interlock)             refused
  with single commands (host/raw104.py), still the accepted certificate
    4. select to close Q1, then execute 11 s later, past the 10 s select timeout  refused
    5. connection A selects Q1; connection B selects Q1, then executes            both refused
  TLS clients the outstation must not talk to
    6. no client certificate; a certificate from the same CA that is not on
       the outstation's list ("intruder"); a look-alike from another CA ("rogue") refused

Usage: python control_centre.py --certs DIR [--host 127.0.0.1] [--port 19998]
"""
import argparse
import datetime
import sys
import time

import c104

from raw104 import CLOSE, Raw104, Refused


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


def state(point):
    return {c104.Double.ON: "CLOSED", c104.Double.OFF: "OPEN"}.get(point.value, str(point.value))


class Tally:
    def __init__(self):
        self.accepted = self.refused = 0
        self.ok = True

    def expect(self, what, accepted, want, detail=""):
        self.accepted += accepted
        self.refused += not accepted
        self.ok &= accepted == want
        verdict = "as expected" if accepted == want else "NOT AS EXPECTED"
        log(f"{what}: {'accepted' if accepted else 'refused'}{detail} ({verdict})")


def c104_steps(args, t):
    client = c104.Client(transport_security=transport(args.certs, "control-centre"))
    con = client.add_connection(ip=args.host, port=args.port, init=c104.Init.INTERROGATION)
    station = con.add_station(common_address=1)
    status = {n: station.add_point(io_address=ioa, type=c104.Type.M_DP_TB_1) for n, ioa in (("Q1", 101), ("Q2", 102), ("ES2", 202))}
    sbo = c104.CommandMode.SELECT_AND_EXECUTE
    q1 = station.add_point(io_address=1101, type=c104.Type.C_DC_NA_1, command_mode=sbo)
    q2 = station.add_point(io_address=1102, type=c104.Type.C_DC_NA_1, command_mode=sbo)
    es2 = station.add_point(io_address=1202, type=c104.Type.C_DC_NA_1, command_mode=c104.CommandMode.DIRECT)
    client.start()
    end = time.time() + 20
    while time.time() < end and not con.is_connected:
        time.sleep(0.1)
    if not con.is_connected:
        log("could not connect with the accepted certificate")
        return False
    time.sleep(2)
    log("step 1: connected over TLS; interrogation: " + ", ".join(f"{n} {state(p)}" for n, p in status.items()))

    q1.info = c104.DoubleCmd(state=c104.Double.OFF)
    t.expect("step 1: open Q1, select then execute", q1.transmit(cause=c104.Cot.ACTIVATION), True)
    time.sleep(1)
    log(f"step 1: Q1 is now {state(status['Q1'])} (spontaneous update from the outstation)")
    time.sleep(args.pause)

    es2.info = c104.DoubleCmd(state=c104.Double.OFF)
    t.expect("step 2: open ES2, direct execute without select", es2.transmit(cause=c104.Cot.ACTIVATION), False)
    time.sleep(args.pause)

    q2.info = c104.DoubleCmd(state=c104.Double.ON)
    t.expect("step 3: close Q2 while ES2 is closed, select then execute", q2.transmit(cause=c104.Cot.ACTIVATION), False)
    time.sleep(1)
    log("states now: " + ", ".join(f"{n} {state(p)}" for n, p in status.items()))
    client.stop()
    time.sleep(args.pause)
    return True


def raw_steps(args, t):
    a = Raw104(args.host, args.port, args.certs, "control-centre")
    ok, _ = a.command(1101, CLOSE, select=True)
    t.expect("step 4: select to close Q1", ok, True)
    log("step 4: waiting 11 s before the execute; the select timeout is 10 s")
    time.sleep(11)
    ok, cause = a.command(1101, CLOSE, select=False)
    t.expect("step 4: execute close Q1 after 11 s", ok, False, f" (cause {cause})")
    a.close()
    time.sleep(args.pause)

    a = Raw104(args.host, args.port, args.certs, "control-centre")
    ok, _ = a.command(1101, CLOSE, select=True)
    t.expect("step 5: connection A selects close Q1", ok, True)
    b = Raw104(args.host, args.port, args.certs, "control-centre")
    ok, cause = b.command(1101, CLOSE, select=True)
    t.expect("step 5: connection B selects close Q1", ok, False, f" (cause {cause})")
    ok, cause = b.command(1101, CLOSE, select=False)
    t.expect("step 5: connection B executes close Q1", ok, False, f" (cause {cause})")
    b.close()
    a.close()
    time.sleep(args.pause)

    for cert, label in ((None, "no client certificate"), ("intruder", "the intruder certificate (same CA, not on the list)"),
                        ("rogue", "the rogue certificate (look-alike from another CA)")):
        try:
            Raw104(args.host, args.port, args.certs, cert).close()
            t.expect(f"step 6: TLS with {label}", True, False)
        except Refused as e:
            t.expect(f"step 6: TLS with {label}", False, False, f" ({e})")
        time.sleep(args.pause)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--certs", required=True)
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=19998)
    ap.add_argument("--pause", type=float, default=1.0, help="seconds between steps, for watching the view")
    args = ap.parse_args()
    t = Tally()
    if not c104_steps(args, t):
        return 1
    raw_steps(args, t)
    log(f"done: {t.accepted} accepted, {t.refused} refused; all as expected: {t.ok}")
    return 0 if t.ok else 1


if __name__ == "__main__":
    sys.exit(main())
