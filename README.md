# No Rogue Trip

**lib60870 (IEC 60870-5-104) ported to QNX 8.0, and a substation outstation on QNX that refuses breaker commands that should not run.**

**Video:** https://youtu.be/5rXDliUJIG4

In December 2016 a fifth of Kyiv lost power for about an hour. The malware that ESET later analysed (Industroyer, also called CrashOverride) did not need a bug in the grid protocols: it sent ordinary, valid IEC 101, IEC 104, IEC 61850 and OPC DA commands to take direct control of switches and circuit breakers at a substation ([Wikipedia: Industroyer](https://en.wikipedia.org/wiki/Industroyer); [ESET analysis](https://www.eset.com/blog/en/research/industroyer-biggest-threat-industrial-control-systems-since-stuxnet). In 2017 ESET said that linking the outage to this malware was yet to be confirmed). A substation that obeys every well-formed command is the problem.

This repository does two things:

1. **The port.** [lib60870](https://github.com/mz-automation/lib60870) v2.4.1, the open-source C library for IEC 60870-5-101/104 (GPL-3.0), builds for QNX 8.0 with the QNX toolchain (`qcc`, SDP 8.0), together with Mbed TLS. Its own test suite runs on a QNX 8.0 target: **128 of 128 tests pass**. The port is three small patches, a QNX make target, and scripts that fetch, patch and build everything from pinned upstream sources.
2. **The outstation.** A feeder-bay outstation on QNX, built on the port. It talks IEC 104 only over TLS, and only to the control centre that presents the one allowed client certificate. Every breaker is a QNX resource manager (`/dev/breaker/Q1`, `Q2`, `ES2`): a breaker moves only on a select-then-execute command from that connection, within the select timeout, when the interlock table allows it. Any process running under another uid gets `Permission denied` when it opens a breaker for writing; in the demo that includes a root shell. A single-line view, served from QNX, shows the breakers and every accepted or refused command with its reason.

Upstream: https://github.com/mz-automation/lib60870 (GPL-3.0). This is a new repository, not a fork: upstream sources are downloaded by `scripts/fetch-upstream.sh` and never committed here.

![The single-line view, served from QNX](docs/demo-run/view.png)

## What the port changes

| Patch | What it does |
|---|---|
| `patches/0001-build-add-QNX-target.patch` | `make TARGET=QNX [QNX_ARCH=x86_64\|aarch64le]` in `make/target_system.mk`: `qcc -Vgcc_nto<arch>`, the `nto<arch>-ar/ranlib` binutils, `-lsocket -lm`, its own build directory. The test runner links with `$(LDLIBS)` instead of a hard-coded `-lpthread`. |
| `patches/0002-hal-socket-build-on-QNX.patch` | `src/hal/socket/linux/socket_linux.c` (the POSIX socket HAL) builds on QNX: `<linux/version.h>` only on Linux; `TCP_USER_TIMEOUT` used only where the OS defines it; `IPV6_ADD_MEMBERSHIP` mapped to the POSIX `IPV6_JOIN_GROUP`; `poll()` asked for `POLLIN` (upstream used `POLL_IN`, a `siginfo` code that equals `POLLIN` only on Linux). |
| `patches/0003-tests-no-NULL-string-to-printf.patch` | The test runner's TLS event handler passed a NULL peer address to `printf("%s")`, which is undefined behaviour in C. When a peer was already gone, the runner stopped with a memory fault at test 107 on QNX (106 passed, 0 failed, 22 not run). The handler now prints `-`. Found from the core file with the SDP's `ntox86_64-gdb`. |

TLS uses Mbed TLS 2.28.10 with the `ssl_srv.c` patch that lib60870 ships in `dependencies/` (upstream's first documented option; it adds the session resumption IEC 62351-3:2023 asks for). `MBEDTLS=3` builds against Mbed TLS 3.6.6 instead (see Limits).

## Build and run

Target: **QNX 8.0 x86_64 under QEMU**. Toolchain: **QNX SDP 8.0.0, `qcc` 12.2.0** (`qcc -Vgcc_ntox86_64`). Host: any POSIX shell with `make`, `curl`, `tar`, `patch`, `openssl` and `ssh` (Git Bash works on Windows), and Python 3.12 for the control centre.

```sh
export QNX_SDP=~/qnx800                # where SDP 8.0 is installed
scripts/fetch-upstream.sh              # lib60870 2.4.1 + Mbed TLS, SHA-256 pinned, patches applied
scripts/build-qnx.sh                   # liblib60870.a and the upstream tests.exe, built with qcc
QNX_TARGET_PORT=22 scripts/run-tests-on-target.sh     # copies tests.exe and its certificates, runs them on QNX
make                                   # out/qnx-x86_64/{outstation,breakerd,viewd}
scripts/make-certs.sh ../certs         # demo certificates; keep them out of git
CERTS=../certs scripts/start-demo-on-target.sh        # starts breakerd, the outstation and viewd on the target
python -m venv .venv && .venv/bin/pip install -r host/requirements.txt
cd host && python control_centre.py --certs ../../certs --host <target> --port 19998
```

Open `http://<target>:4270/` for the single-line view. Target access is set with `QNX_TARGET_HOST`, `QNX_TARGET_PORT`, `QNX_TARGET_KEY`, `QNX_KNOWN_HOSTS`; `scripts/qnx-env.sh` sets up the QNX tools from `QNX_SDP`. With QEMU user networking, forward host ports to the guest's 22, 19998 and 4270.

## The bay

| | Status (M_DP_TB_1) | Command (C_DC_NA_1) | At start |
|---|---|---|---|
| Q1, feeder breaker | IOA 101 | IOA 1101 | closed |
| Q2, feeder breaker | IOA 102 | IOA 1102 | open |
| ES2, earth switch of feeder 2 | IOA 202 | IOA 1202 | closed |

Common address 1, TLS port 19998, select timeout 10 s. Interlocks: Q2 may not close while ES2 is closed; ES2 may not close while Q2 is closed.

## Evidence of QNX use

| QNX feature | Where | What the demo run shows |
|---|---|---|
| Resource manager | `breakerd/breakerd.c`: `main()` (`resmgr_attach()` for each breaker, `iofunc_func_init()`, `iofunc_attr_init()`, `dispatch_block()`/`dispatch_handler()`), `b_read()`, `b_write()` | `breakerd.log`: `/dev/breaker/Q1 attached, CLOSED`; `rogue-local.log`: `Q1 OPEN` read by an unprivileged user |
| Client credentials on every open | `b_open()`: `ConnectClientInfo()` gives the client's effective uid; only the outstation's uid may open a breaker for writing | `rogue-local.log`: `sh: cannot create /dev/breaker/Q1: Permission denied` (root) and the same for `user3`; `breakerd.log`: `refused: write open of /dev/breaker/Q1 by pid … (uid 0)` |
| Message passing | every `open()`, `read()` and `write()` on `/dev/breaker/*` is a QNX message to breakerd; `command()` applies select-then-execute, the 10 s timeout and the interlock table to each write | `breakerd.log`: `accepted: EXECUTE OPEN Q1 from pid …: Q1 CLOSED -> OPEN`; `refused: SELECT CLOSE Q2 …: interlock, earth switch ES2 is closed` |
| Separate processes, separate uids | breakerd attaches its paths as root, then runs as uid 1002; the outstation loads its TLS key as root, then runs as uid 1001 before it opens the breakers; viewd runs as uid 1004 and only reads | `breakerd.log`: `running as uid 1002`; `outstation.log`: `listening on TLS port 19998 as uid 1001`; `viewd.log`: `as uid 1004` |
| The port on QNX | `patches/`, `scripts/build-qnx.sh` (`make TARGET=QNX`), `outstation/outstation.c` on `liblib60870.a` (`CS104_Slave_createSecure()`, `TLSConfiguration_setAllowOnlyKnownCertificates()`, `TLSConfiguration_setChainValidation()`, `handle_double_command()`, `tls_event()`) | `upstream-tests-on-qnx.txt`: `128 Tests 0 Failures 0 Ignored`; `outstation.log`: every accepted and refused command with its reason |

All logs are in `docs/demo-run/`, from one run on QNX 8.0 under QEMU. The demo video shows a second run of the same flow, filmed live from the view; its logs are in `docs/film-run/`, and its counts are the same.

## The demo run

The control centre (`host/control_centre.py`) uses c104 for the operator's commands, and `host/raw104.py` for the cases c104 cannot send, because c104 always sends a select together with its execute.

| Step | Command | Result |
|---|---|---|
| 1 | control centre: open Q1, select then execute | accepted; Q1 opens and the view follows |
| 2 | open ES2 with a direct execute, no select | refused: no matching SELECT |
| 3 | close Q2 while ES2 is closed | refused by breakerd: interlock |
| 4 | select to close Q1, execute 11 s later | select accepted; execute refused: select timed out |
| 5 | connection A selects Q1; connection B selects, then executes Q1 | A accepted; B's select refused (selected by another connection), B's execute refused (no matching SELECT) |
| 6 | TLS without a client certificate; with a certificate from the same CA that is not on the list; with a look-alike from another CA | all three handshakes refused |
| 7 | on the QNX box: `user3` and `root` write to `/dev/breaker/Q2` and `Q1` | `Permission denied` for both |

Counts from that run:

- **Control centre:** 3 accepted, 8 refused, all as expected (`control-centre.log`).
- **Outstation:** 3 selects and 1 execute accepted. Refused: 2 executes without a select, 1 select timeout, 1 interlock, 1 select from another connection, and 3 TLS handshakes (`outstation.log`, last `counts:` line).
- **breakerd:** 4 accepted and 3 refused: 1 interlock, plus the write opens by uid 1003 and uid 0 (`breakerd.log`).
- **End state:** Q1 OPEN, Q2 OPEN, ES2 CLOSED (`view-state.json`, `rogue-local.log`).

## Limits

- **breakerd knows the outstation only by its uid.** Root on the outstation box can still start a process under that uid and command breakers, or stop breakerd. Closing this would need an identity that `setuid` cannot give, such as a QNX security policy type for the outstation. Not done.
- **Mbed TLS 3.6.6 (`MBEDTLS=3`):** before patch 0003 the runner gave 85 passed and 28 failed, then a memory fault at test 114. lib60870's make build does not define `WITH_MBEDTLS3` for the test runner, so the runner used its Mbed TLS 2 expectations. That is most likely the reason for the 28 failures; not re-run.
- **c104 2.2.1 doesn't connect.** Its TLS client fails every handshake with Mbed TLS error `-0x5D80` (no hostname set). lib60870 2.4.1 avoids this by calling `mbedtls_ssl_set_hostname(ssl, NULL)`. `host/requirements.txt` pins c104 2.1.1, which connects.
- **Not a real substation.** This is a demonstration on a QEMU target: no grid equipment, no timing claims, and one bay with three switching devices.

## Licence

Copyright (c) 2026 the No Rogue Trip authors. GPL-3.0-or-later, see `LICENSE`. lib60870 is GPL-3.0, copyright Michael Zillgith; Mbed TLS is Apache-2.0 OR GPL-2.0-or-later; c104 is GPL-3.0. None of them is copied into this repository.
