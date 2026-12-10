#!/usr/bin/env python3
"""nat_rebind_proxy.py: a pretend home router between a client and a server, for tests of NAT rebinding.

    tools/nat_rebind_proxy.py <listen-port> <server-port> <rebind-after-seconds>

The client joins 127.0.0.1:<listen-port>; its packets go on to 127.0.0.1:<server-port> from one socket, and after the
given time from a NEW socket (a new source port), as a router that forgot the client's mapping would. The server sees
the same player arrive from another address. Prints "rebound" when it switches."""
import select
import socket
import sys
import time

lp, sp, after = int(sys.argv[1]), int(sys.argv[2]), float(sys.argv[3])
srv = ("127.0.0.1", sp)
lsock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
lsock.bind(("127.0.0.1", lp))
out = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
out.bind(("127.0.0.1", 0))
client = None
t0 = time.time()
rebound = False
print("proxy %d -> %d from port %d" % (lp, sp, out.getsockname()[1]), flush=True)
while True:
    if not rebound and client and time.time() - t0 > after:
        old = out
        out = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        out.bind(("127.0.0.1", 0))
        old.close()
        rebound = True
        print("rebound: now from port %d" % out.getsockname()[1], flush=True)
    r, _, _ = select.select([lsock, out], [], [], 0.05)
    for s in r:
        try:
            data, addr = s.recvfrom(65536)
        except OSError:
            continue
        if s is lsock:
            client = addr
            out.sendto(data, srv)
        elif client:
            lsock.sendto(data, client)
