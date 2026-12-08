#!/usr/bin/env python3
# ABOUTME: A local TLS tunnel for the load bot: takes a plain WebSocket connection on 127.0.0.1, rewrites its Host header to the real host
# ABOUTME: and carries it over TLS, so a server behind Caddy sees the same wss:// upgrade a browser sends. Run: python tools/wss_tunnel.py wss://HOST[:PORT]
import argparse
import asyncio
import re
import signal
import socket
import ssl
import sys
import threading
from urllib.parse import urlsplit

MAX_REQUEST = 65536
GRACE_SECONDS = 2   # after one direction ended, how long the other may still deliver what is in flight


def parse_wss(url):
    parts = urlsplit(url)
    if parts.scheme != 'wss' or not parts.hostname:
        raise ValueError(f'not a wss:// URL: {url}')
    return parts.hostname, parts.port or 443


def set_nodelay(writer):
    """Small WebSocket frames go out at once (asyncio sets this on the sockets it connects, not on the ones it accepts)."""
    sock = writer.get_extra_info('socket')
    if sock is not None:
        sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)


def host_header(host, port):
    return host if port == 443 else f'{host}:{port}'


def rewrite_host(request, host):
    """The request with its Host header set to `host`; a request without one is returned as it came."""
    return re.sub(rb'(?im)^host:[^\r\n]*', b'Host: ' + host.encode(), request, count=1)


class Tunnel:
    """One thread runs one asyncio loop, so no TLS connection is ever used by two threads at once.

    Certificates are always checked: against the system's authorities and, when given, `cafile` as well."""

    def __init__(self, host, port, cafile=None, connect=None, connect_timeout=10, header_timeout=10):
        self.host, self.port_upstream = host, port
        if connect == '':
            raise ValueError('connect is empty: give an address, or None to dial the host')
        self.address = host if connect is None else connect   # where to dial; the certificate and the Host header still name `host`
        self.connect_timeout, self.header_timeout = connect_timeout, header_timeout
        self.ctx = ssl.create_default_context()   # the system's authorities
        if cafile:
            self.ctx.load_verify_locations(cafile)   # and this one too (create_default_context(cafile=) would trust only it)
        self.port = 0
        self.lock = threading.Lock()
        self.counts = {'connections': 0, 'bytes_up': 0, 'bytes_down': 0, 'refused': 0}
        self.loop = asyncio.new_event_loop()
        self.thread = threading.Thread(target=self.run_loop, daemon=True)
        self.ready = threading.Event()
        self.server = None
        self.tasks = set()

    def start(self):
        self.thread.start()
        self.ready.wait(10)

    def close(self):
        if not self.loop.is_closed() and self.thread.is_alive():
            self.loop.call_soon_threadsafe(self.shutdown)
            self.thread.join(5)

    def stats(self):
        with self.lock:
            return dict(self.counts)

    def add(self, key, n=1):
        with self.lock:
            self.counts[key] += n

    def run_loop(self):
        asyncio.set_event_loop(self.loop)
        self.server = self.loop.run_until_complete(
            asyncio.start_server(self.handle, '127.0.0.1', 0, limit=MAX_REQUEST))
        self.port = self.server.sockets[0].getsockname()[1]
        self.ready.set()
        self.loop.run_forever()
        self.loop.run_until_complete(self.finish())
        self.loop.close()

    def shutdown(self):
        self.server.close()
        for task in list(self.tasks):
            task.cancel()
        self.loop.stop()

    async def finish(self):
        if self.tasks:
            await asyncio.gather(*self.tasks, return_exceptions=True)
        await self.server.wait_closed()

    def refuse(self, why):
        self.add('refused')
        print(f'tunnel: refused a connection: {why}', file=sys.stderr, flush=True)

    async def handle(self, reader, writer):
        task = asyncio.current_task()
        self.tasks.add(task)
        upstream_writer = None
        try:
            self.add('connections')
            set_nodelay(writer)
            try:
                head = await asyncio.wait_for(reader.readuntil(b'\r\n\r\n'), self.header_timeout)
            except asyncio.IncompleteReadError:
                return   # the client left before it asked for anything
            except (asyncio.LimitOverrunError, ValueError):
                return self.refuse(f'a request head over {MAX_REQUEST} bytes')
            except asyncio.TimeoutError:
                return self.refuse('no complete request head')
            head = rewrite_host(head, host_header(self.host, self.port_upstream))
            try:
                upstream_reader, upstream_writer = await asyncio.wait_for(
                    asyncio.open_connection(self.address, self.port_upstream, ssl=self.ctx, server_hostname=self.host),
                    self.connect_timeout)
            except (ssl.SSLError, OSError, asyncio.TimeoutError) as e:
                return self.refuse(f'{self.address}:{self.port_upstream}: {e or type(e).__name__}')
            set_nodelay(upstream_writer)
            upstream_writer.write(head)
            await upstream_writer.drain()
            self.add('bytes_up', len(head))
            await self.carry(reader, writer, upstream_reader, upstream_writer)
        except asyncio.CancelledError:
            pass
        except (OSError, ssl.SSLError) as e:
            self.refuse(f'the connection broke: {e or type(e).__name__}')
        finally:
            for w in (writer, upstream_writer):
                if w is not None:
                    w.close()
            for w in (writer, upstream_writer):   # the transports are closed before this task ends
                if w is not None:
                    try:
                        await asyncio.wait_for(w.wait_closed(), GRACE_SECONDS)
                    except (OSError, ssl.SSLError, asyncio.TimeoutError, asyncio.CancelledError):
                        pass
            self.tasks.discard(task)

    async def carry(self, reader, writer, upstream_reader, upstream_writer):
        up = asyncio.ensure_future(self.pump(reader, upstream_writer, 'bytes_up'))
        down = asyncio.ensure_future(self.pump(upstream_reader, writer, 'bytes_down'))
        try:
            done, pending = await asyncio.wait({up, down}, return_when=asyncio.FIRST_COMPLETED)
            if pending:   # one side ended: the other may still have data in flight, but not for long
                await asyncio.wait(pending, timeout=GRACE_SECONDS)
        finally:
            for p in (up, down):
                p.cancel()
            # the cancelled pumps finish before the connection is closed, and anything unexpected they raised is said, not swallowed
            for outcome in await asyncio.gather(up, down, return_exceptions=True):
                if isinstance(outcome, Exception):
                    print(f'tunnel: unexpected {type(outcome).__name__} in a pump: {outcome}', file=sys.stderr, flush=True)

    async def pump(self, src, dst, key):
        try:
            while True:
                data = await src.read(65536)
                if not data:
                    break
                self.add(key, len(data))
                dst.write(data)
                await dst.drain()
        except (OSError, ssl.SSLError):
            pass
        finally:
            # pass the end on where a half-close exists (plain TCP); a TLS connection ends when both directions are done
            if dst.can_write_eof() and not dst.transport.is_closing():
                try:
                    dst.write_eof()
                except OSError:
                    pass


def main():
    ap = argparse.ArgumentParser(description='Local TLS tunnel for the load bot: plain WebSocket in on 127.0.0.1, wss:// out.',
                                 epilog='Prints "listening 127.0.0.1:PORT" when ready and a stats line on SIGTERM or Ctrl-C.')
    ap.add_argument('url', help='the server, for example wss://ws.playwotm.com/match (only the host and port are used)')
    ap.add_argument('--cafile', help='also trust this certificate file (a local Caddy), on top of the system authorities')
    ap.add_argument('--connect', metavar='ADDRESS',
                    help='dial this address (an IP or a name, no port or brackets: the port is the URL\'s) instead of the URL\'s host, still checking the certificate against and sending the URL\'s '
                         'host (a server before its DNS points at it)')
    args = ap.parse_args()
    try:
        host, port = parse_wss(args.url)
    except ValueError as e:
        ap.error(str(e))
    if args.connect == '':
        ap.error('--connect is empty')
    tunnel = Tunnel(host, port, cafile=args.cafile, connect=args.connect)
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
