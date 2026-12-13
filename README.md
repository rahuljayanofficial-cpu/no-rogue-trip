# No Rogue Trip

**lib60870 (IEC 60870-5-104) ported to QNX 8.0, and a substation outstation on QNX that refuses breaker commands that should not run.**

In December 2016 a fifth of Kyiv lost power for about an hour. The malware that ESET later analysed (Industroyer, also called CrashOverride) did not need a bug in the grid protocols: it sent ordinary, valid IEC 101, IEC 104, IEC 61850 and OPC DA commands to open circuit breakers at a substation ([Wikipedia: Industroyer](https://en.wikipedia.org/wiki/Industroyer); [ESET analysis](https://www.eset.com/blog/en/research/industroyer-biggest-threat-industrial-control-systems-since-stuxnet). In 2017 ESET said that linking the outage to this malware was yet to be confirmed).

This repository does two things:

1. **The port.** [lib60870](https://github.com/mz-automation/lib60870) v2.4.1, the open-source C library for IEC 60870-5-101/104, builds for QNX 8.0 with the QNX toolchain (`qcc`), together with Mbed TLS. Its own test suite runs on a QNX target. The port is two small patches (below), a QNX make target, and scripts that fetch, patch and build everything from pinned upstream sources.
2. **The outstation.** A feeder-bay outstation on QNX, built on the port. It talks IEC 104 only over TLS, and only to the control centre that presents the one allowed client certificate. Every breaker is a QNX resource manager (`/dev/breaker/Q1`, `Q2`, `ES2`). A breaker moves only on a select-then-execute command from that connection, within the select timeout, when the interlock table allows it. Any process running under another uid gets `Permission denied` when it opens a breaker for writing; in the demo run that included a root shell.

Upstream: https://github.com/mz-automation/lib60870 (GPL-3.0). This is a new repository, not a fork: upstream sources are downloaded by `scripts/fetch-upstream.sh` and are never committed here.

## What the port changes

| Patch | What it does |
|---|---|
| `patches/0001-build-add-QNX-target.patch` | `make TARGET=QNX [QNX_ARCH=x86_64\|aarch64le]` in `make/target_system.mk`: `qcc -Vgcc_nto<arch>`, the `nto<arch>-ar/ranlib` binutils, `-lsocket -lm`, its own build directory. The test runner links with `$(LDLIBS)` instead of a hard-coded `-lpthread`. |
| `patches/0002-hal-socket-build-on-QNX.patch` | `src/hal/socket/linux/socket_linux.c` (the POSIX socket HAL) built on QNX: `<linux/version.h>` only on Linux; `TCP_USER_TIMEOUT` used only where the OS defines it; `IPV6_ADD_MEMBERSHIP` mapped to the POSIX `IPV6_JOIN_GROUP`; `poll()` asked for `POLLIN` (upstream used `POLL_IN`, a `siginfo` code that equals `POLLIN` only on Linux). |

TLS uses Mbed TLS 2.28.10 with the `ssl_srv.c` patch that lib60870 ships in `dependencies/` (upstream's first documented option; it adds the session resumption IEC 62351-3:2023 asks for). `MBEDTLS=3` builds against Mbed TLS 3.6.6 instead.

## Build and run

You need QNX SDP 8.0 (sourced environment or `QNX_SDP` pointing at it), a POSIX shell with `make`, `curl`, `tar`, `patch`, `openssl` and `ssh`, a QNX 8.0 target reachable over ssh (a QEMU x86_64 image works), and Python 3.12 for the control centre.

```sh
scripts/fetch-upstream.sh             # lib60870 2.4.1 + Mbed TLS, SHA-256 pinned, patches applied
scripts/build-qnx.sh                  # liblib60870.a and the upstream tests.exe for QNX
QNX_TARGET_PORT=22 scripts/run-tests-on-target.sh   # copies tests.exe and its certificates, runs them on QNX
make                                  # out/qnx-x86_64/outstation and out/qnx-x86_64/breakerd
scripts/make-certs.sh ../certs        # demo PKI; keep it out of git
CERTS=../certs scripts/start-demo-on-target.sh      # starts breakerd and the outstation on the target
python -m venv .venv && .venv/bin/pip install -r host/requirements.txt
python host/control_centre.py --certs ../certs --host <target> --port 19998
```

`scripts/qnx-env.sh` sets up the QNX tools from `QNX_SDP`. Target access is set with `QNX_TARGET_HOST`, `QNX_TARGET_PORT`, `QNX_TARGET_KEY`, `QNX_KNOWN_HOSTS`.

## The outstation

| | Status (M_DP_TB_1) | Command (C_DC_NA_1) | At start |
|---|---|---|---|
| Q1, feeder breaker | IOA 101 | IOA 1101 | closed |
| Q2, feeder breaker | IOA 102 | IOA 1102 | open |
| ES2, earth switch of feeder 2 | IOA 202 | IOA 1202 | closed |

Common address 1, TLS port 19998, select timeout 10 s. Interlocks: Q2 may not close while ES2 is closed, and ES2 may not close while Q2 is closed.

The rules are kept in two places:

- `outstation/outstation.c` (lib60870 `CS104_Slave_createSecure`, `TLSConfiguration_setAllowOnlyKnownCertificates`, `TLSConfiguration_setChainValidation`; `handle_double_command()`): select-before-operate per connection, refusals answered with negative activation confirmations, each refusal logged and counted by kind.
- `breakerd/breakerd.c`, a QNX resource manager (`resmgr_attach`, `iofunc_*`, `ConnectClientInfo`): only the outstation's uid may open a breaker for writing (enforced in `b_open()`, so a root process is refused too); a breaker moves only on `EXECUTE` matching a `SELECT` from the same process within the timeout; the interlock table is applied again (`command()`). breakerd attaches its paths as root, then drops to its own uid. The outstation drops root after loading its TLS key, before it opens the breakers.

## Results on QNX 8.0 (x86_64, QEMU)

Upstream test suite (`tests/all_tests.c`; the runner as built here has 128 tests), run on the target by `scripts/run-tests-on-target.sh`:

| Mbed TLS | Passed | Failed | Not run |
|---|---|---|---|
| 2.28.10 + upstream patch (default) | 106 | 0 | 22: the runner stops with a memory fault in test 107, `test_CS104_MasterSlave_TLSCertificateRevokedBeforeReconnect`, so it and the 21 tests after it do not run |
| 3.6.6 | 85 | 28 (TLS negative-path tests that expect other security event codes) | 15: memory fault in test 114, `test_CS104_MasterSlave_TLSConfiguration_setMaxCertificateSize` |

With 3.6.6 the 113 results match the test list for Mbed TLS 2 (`all_tests.c` has `#ifdef WITH_MBEDTLS3` variants), so the runner seems to be compiled without `WITH_MBEDTLS3`; that may explain the 28 failures. Not yet confirmed.

Demo run (control centre with c104 on the host, outstation and breakerd on QNX): the allowed control centre opened Q1 with select-then-execute. These were refused: a direct execute on ES2, a select to close Q2 while ES2 was closed, TLS connections with a certificate from the same CA that is not on the list and with a look-alike certificate from another CA, and opening `/dev/breaker/*` for writing as `user3` and as `root` (`Permission denied`).

## Known issues

- The upstream test runner stops with a memory fault (see above). Not yet investigated.
- The c104 2.2.1 TLS client fails every handshake with Mbed TLS error `-0x5D80` (no hostname set); lib60870 2.4.1 avoids this by calling `mbedtls_ssl_set_hostname(ssl, NULL)`. `host/requirements.txt` pins c104 2.1.1, which connects.
- breakerd knows the outstation by its uid. Root on the outstation box can still stop breakerd, or start a process under the outstation's uid and command breakers through it. Not closed yet.

## Licence

Copyright (c) 2026 the No Rogue Trip authors. GPL-3.0-or-later, see `LICENSE`. lib60870 is GPL-3.0, copyright Michael Zillgith; Mbed TLS is Apache-2.0 OR GPL-2.0-or-later; c104 is GPL-3.0. None of them is copied into this repository.
