#!/usr/bin/env python3
# ABOUTME: Prints a free TCP port on 127.0.0.1 whose next ports are free too (wotm_server takes its lobby port and the match port after
# ABOUTME: it), for check scripts that start a local server: no fixed port another run or agent may hold.
"""Usage: python3 tools/free_port.py [count]

Prints a port P such that P .. P+count-1 (default 2) could all be bound on 127.0.0.1 a moment ago. Another program may still take one
before the caller does; the caller waits for its server to answer and fails clearly if it does not.
"""
import socket
import sys


def free(port):
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        try:
            s.bind(("127.0.0.1", port))
            return True
        except OSError:
            return False


def main(argv):
    if argv and argv[0] in ("-h", "--help"):
        print(__doc__.strip())
        return 0
    count = int(argv[0]) if argv else 2
    for _ in range(200):
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
            s.bind(("127.0.0.1", 0))
            port = s.getsockname()[1]
        if port + count <= 65535 and all(free(port + i) for i in range(count)):
            print(port)
            return 0
    print("free_port: no run of %d free ports found" % count, file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
