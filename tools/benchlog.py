#!/usr/bin/env python3
"""Prints the log lines a Muon broadcasts in bench mode, and appends them to a file.

Usage: python3 tools/benchlog.py [logfile]      (default: benchlog.txt)
Switch bench mode on:  particle call <device> bench on       (or "on 30", "off")
The computer must be on the same Wi-Fi/LAN as the board. On macOS, allow Python to accept
incoming connections if the firewall asks.
"""
import socket
import sys
from datetime import datetime

PORT = 5140   # BENCH_LOG_PORT in firmware/src/config.h

path = sys.argv[1] if len(sys.argv) > 1 else "benchlog.txt"
sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
sock.bind(("", PORT))
print(f"listening on UDP port {PORT}, writing {path} (Ctrl-C to stop)", flush=True)
with open(path, "a") as f:
    while True:
        data, (host, _) = sock.recvfrom(2048)
        for line in data.decode(errors="replace").splitlines():
            out = f"{datetime.now():%H:%M:%S} {host} {line}"
            print(out, flush=True)
            f.write(out + "\n")
            f.flush()
