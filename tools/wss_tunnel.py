#!/usr/bin/env python3
# ABOUTME: A local TLS tunnel for the load bot: takes a plain WebSocket connection on 127.0.0.1, rewrites its Host header to the real host
# ABOUTME: and carries it over TLS, so a server behind Caddy sees the same wss:// upgrade a browser sends. Run: python tools/wss_tunnel.py wss://HOST[:PORT]
import argparse
import re
import signal
import socket
import ssl
import sys
import threading
from urllib.parse import urlsplit

MAX_REQUEST = 65536


def parse_wss(url):
    parts = urlsplit(url)
    if parts.scheme != 'wss' or not parts.hostname:
        raise ValueError(f'not a wss:// URL: {url}')
    return parts.hostname, parts.port or 443


def host_header(host, port):
    return host if port == 443 else f'{host}:{port}'


def rewrite_host(request, host):
    """The request with its Host header set to `host`; a request without one is returned as it came."""
    return re.sub(rb'(?im)^host:[^\r\n]*', b'Host: ' + host.encode(), request, count=1)


class Tunnel:
    def __init__(self, host, port, cafile=None):
        self.host, self.port_upstream = host, port
        ctx = ssl.create_default_context(cafile=cafile)
        self.ctx = ctx
        self.listener = socket.socket()
        self.listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.listener.bind(('127.0.0.1', 0))
        self.listener.listen(64)
        self.listener.settimeout(0.2)
        self.port = self.listener.getsockname()[1]
        self.running = False
        self.lock = threading.Lock()
        self.counts = {'connections': 0, 'bytes_up': 0, 'bytes_down': 0, 'refused': 0}
        self.handlers = []

    def start(self):
        self.running = True
        threading.Thread(target=self.accept_loop, daemon=True).start()

    def close(self):
        self.running = False
        for h in list(self.handlers):
            h.join(2)
        self.listener.close()

    def stats(self):
        with self.lock:
            return dict(self.counts)

    def add(self, key, n=1):
        with self.lock:
            self.counts[key] += n

    def accept_loop(self):
        while self.running:
            try:
                client, _ = self.listener.accept()
            except (socket.timeout, OSError):
                continue
            self.add('connections')
            h = threading.Thread(target=self.handle, args=(client,), daemon=True)
            self.handlers.append(h)
            h.start()

    def handle(self, client):
        upstream = None
        try:
            head = b''
            while b'\r\n\r\n' not in head and len(head) < MAX_REQUEST:
                chunk = client.recv(4096)
                if not chunk:
                    return
                head += chunk
            head = rewrite_host(head, host_header(self.host, self.port_upstream))
            raw = socket.create_connection((self.host, self.port_upstream), 10)
            try:
                upstream = self.ctx.wrap_socket(raw, server_hostname=self.host)
            except (ssl.SSLError, OSError):
                raw.close()
                self.add('refused')
                return
            upstream.sendall(head)
            self.add('bytes_up', len(head))
            down = threading.Thread(target=self.pump, args=(upstream, client, 'bytes_down'), daemon=True)
            down.start()
            self.pump(client, upstream, 'bytes_up')
            down.join(2)
        except OSError:
            pass
        finally:
            for s in (client, upstream):
                if s is not None:
                    try:
                        s.close()
                    except OSError:
                        pass

    def pump(self, src, dst, key):
        try:
            while True:
                data = src.recv(65536)
                if not data:
                    break
                self.add(key, len(data))
                dst.sendall(data)
        except OSError:
            pass
        finally:
            for s in (src, dst):
                try:
                    s.shutdown(socket.SHUT_RDWR)
                except OSError:
                    pass


def main():
    ap = argparse.ArgumentParser(description='Local TLS tunnel for the load bot: plain WebSocket in on 127.0.0.1, wss:// out.',
                                 epilog='Prints "listening 127.0.0.1:PORT" when ready and a stats line on SIGTERM or Ctrl-C.')
    ap.add_argument('url', help='the server, for example wss://ws.playwotm.com/match (only the host and port are used)')
    ap.add_argument('--cafile', help='trust this certificate file as well as the system authorities (a local Caddy)')
    args = ap.parse_args()
    try:
        host, port = parse_wss(args.url)
    except ValueError as e:
        ap.error(str(e))
    tunnel = Tunnel(host, port, cafile=args.cafile)
    tunnel.start()
    print(f'listening 127.0.0.1:{tunnel.port}', flush=True)
    done = threading.Event()
    signal.signal(signal.SIGTERM, lambda *_: done.set())
    signal.signal(signal.SIGINT, lambda *_: done.set())
    done.wait()
    tunnel.close()
    s = tunnel.stats()
    print(f"tunnel: connections {s['connections']}, refused {s['refused']}, bytes up {s['bytes_up']}, bytes down {s['bytes_down']}", flush=True)


if __name__ == '__main__':
    sys.exit(main())
