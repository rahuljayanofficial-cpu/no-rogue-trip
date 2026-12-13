"""A minimal IEC 60870-5-104 client over TLS, for the cases c104 cannot send.

c104 always sends a select together with its execute. This client sends single
commands: a select alone, an execute alone, from one or two connections, and it
can try to connect without a client certificate. It knows only what the demo
needs: STARTDT, the double command C_DC_NA_1 and its confirmations.
"""
import socket
import ssl
import struct
import time

C_DC_NA_1 = 46
COT_ACT, COT_ACT_CON, COT_ACT_TERM = 6, 7, 10
OPEN, CLOSE = 1, 2  # double command states: OFF opens, ON closes


class Refused(Exception):
    """The outstation would not open an IEC 104 session (TLS or STARTDT failed)."""


class Raw104:
    def __init__(self, host, port, certs, cert=None, timeout=5.0):
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
        ctx.minimum_version = ctx.maximum_version = ssl.TLSVersion.TLSv1_2
        ctx.set_ciphers("AES128-SHA256:AES256-SHA256:AES128-GCM-SHA256:AES256-GCM-SHA384:@SECLEVEL=1")
        ctx.check_hostname = False  # the outstation is known by its certificate, as with c104
        ctx.load_verify_locations(f"{certs}/ca.crt")
        if cert:
            ctx.load_cert_chain(f"{certs}/{cert}.crt", f"{certs}/{cert}.key")
        raw = socket.create_connection((host, port), timeout=timeout)
        self.ns = self.nr = 0
        self.buf = b""
        try:
            self.s = ctx.wrap_socket(raw)
            self._send(b"\x07\x00\x00\x00")  # STARTDT act
            self._wait(lambda f: f[0] == 0x0B, "STARTDT con")
        except (ssl.SSLError, OSError) as e:  # OSError covers resets and timeouts
            raw.close()
            raise Refused(str(e) or type(e).__name__) from e

    def _send(self, apci_and_asdu):
        self.s.sendall(bytes([0x68, len(apci_and_asdu)]) + apci_and_asdu)

    def _frame(self):
        while not (len(self.buf) >= 2 and len(self.buf) >= 2 + self.buf[1]):
            chunk = self.s.recv(4096)
            if not chunk:
                raise ConnectionError("closed by the outstation")
            self.buf += chunk
        n = self.buf[1]
        frame, self.buf = self.buf[2:2 + n], self.buf[2 + n:]
        return frame

    def _wait(self, want, what, timeout=5.0):
        end = time.time() + timeout
        while time.time() < end:
            f = self._frame()
            if f[0] & 1 == 0:  # I-frame: acknowledge it
                self.nr = (self.nr + 1) & 0x7FFF
                self._send(struct.pack("<HH", 1, self.nr << 1))
            elif f[0] == 0x43:  # TESTFR act
                self._send(b"\x83\x00\x00\x00")
                continue
            if want(f):
                return f
        raise TimeoutError(what)

    def command(self, ioa, state, select):
        """Send one C_DC_NA_1; return (accepted, cause) from its confirmation."""
        asdu = bytes([C_DC_NA_1, 1, COT_ACT, 0]) + struct.pack("<H", 1) + struct.pack("<I", ioa)[:3]
        asdu += bytes([(0x80 if select else 0) | state])
        self._send(struct.pack("<HH", self.ns << 1, self.nr << 1) + asdu)
        self.ns = (self.ns + 1) & 0x7FFF

        def is_confirmation(f):
            return (f[0] & 1 == 0 and f[4] == C_DC_NA_1 and (f[6] & 0x3F) != COT_ACT_TERM
                    and struct.unpack("<I", f[10:13] + b"\0")[0] == ioa)

        f = self._wait(is_confirmation, "confirmation")
        cause, negative = f[6] & 0x3F, bool(f[6] & 0x40)
        return cause == COT_ACT_CON and not negative, cause

    def close(self):
        try:
            self.s.close()
        except OSError:
            pass
