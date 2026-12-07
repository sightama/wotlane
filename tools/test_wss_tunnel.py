#!/usr/bin/env python3
# ABOUTME: Tests for the wss tunnel (tools/wss_tunnel.py): the Host header is rewritten to the real host, bytes go both ways through TLS,
# ABOUTME: an untrusted certificate is refused unless a CA file says otherwise, and the counters add up. Run: python tools/test_wss_tunnel.py
import asyncio
import gc
import io
import shutil
import socket
import ssl
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import warnings
from unittest import mock
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import wss_tunnel  # noqa: E402

REQUEST = (b'GET /match HTTP/1.1\r\nHost: 127.0.0.1:5555\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n'
           b'Sec-WebSocket-Key: abc\r\n\r\n')


class HostHeaderTest(unittest.TestCase):
    def test_replaces_the_host_line_only(self):
        out = wss_tunnel.rewrite_host(REQUEST, 'ws.example.org')
        self.assertIn(b'Host: ws.example.org\r\n', out)
        self.assertNotIn(b'127.0.0.1', out)
        self.assertIn(b'Sec-WebSocket-Key: abc', out)
        self.assertTrue(out.startswith(b'GET /match HTTP/1.1\r\n') and out.endswith(b'\r\n\r\n'))

    def test_is_case_insensitive_about_the_header_name(self):
        out = wss_tunnel.rewrite_host(b'GET / HTTP/1.1\r\nhost: x\r\n\r\n', 'h')
        self.assertEqual(out, b'GET / HTTP/1.1\r\nHost: h\r\n\r\n')

    def test_a_request_without_a_host_is_left_alone(self):
        raw = b'GET / HTTP/1.1\r\nUpgrade: websocket\r\n\r\n'
        self.assertEqual(wss_tunnel.rewrite_host(raw, 'h'), raw)

    def test_the_port_belongs_in_the_header_unless_it_is_443(self):
        self.assertEqual(wss_tunnel.host_header('ws.example.org', 443), 'ws.example.org')
        self.assertEqual(wss_tunnel.host_header('localhost', 8443), 'localhost:8443')


class UrlTest(unittest.TestCase):
    def test_wss_url_gives_host_and_port(self):
        self.assertEqual(wss_tunnel.parse_wss('wss://ws.example.org/match'), ('ws.example.org', 443))
        self.assertEqual(wss_tunnel.parse_wss('wss://localhost:8443/match'), ('localhost', 8443))

    def test_other_schemes_are_refused(self):
        for url in ('ws://localhost/match', 'https://localhost', 'localhost'):
            with self.assertRaises(ValueError):
                wss_tunnel.parse_wss(url)


class NoDelayTest(unittest.TestCase):
    """Small WebSocket frames must not wait for Nagle's algorithm on either side of the tunnel."""

    def test_set_nodelay_turns_it_on_for_an_accepted_socket(self):
        flags = []

        async def run():
            async def accepted(reader, writer):
                wss_tunnel.set_nodelay(writer)
                flags.append(writer.get_extra_info('socket').getsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY))
                writer.close()
            server = await asyncio.start_server(accepted, '127.0.0.1', 0)
            _, writer = await asyncio.open_connection('127.0.0.1', server.sockets[0].getsockname()[1])
            await asyncio.sleep(0.1)
            writer.close()
            server.close()
            await server.wait_closed()

        asyncio.run(run())
        self.assertEqual(len(flags), 1)
        self.assertNotEqual(flags[0], 0)


@unittest.skipUnless(shutil.which('openssl'), 'needs the openssl command to make a certificate')
class TunnelTest(unittest.TestCase):
    """A TLS server (one thread per connection) with a self-signed certificate for localhost behind the tunnel."""

    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.mkdtemp()
        cls.cert, cls.key = str(Path(cls.dir) / 'cert.pem'), str(Path(cls.dir) / 'key.pem')
        subprocess.run(['openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-keyout', cls.key, '-out', cls.cert, '-days', '1',
                        '-subj', '/CN=localhost', '-addext', 'subjectAltName=DNS:localhost,DNS:ws.example.invalid'],
                       check=True, capture_output=True)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.dir, ignore_errors=True)

    def setUp(self):
        self.ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        self.ctx.load_cert_chain(self.cert, self.key)
        self.server = socket.socket()
        self.server.bind(('127.0.0.1', 0))
        self.server.listen(16)
        self.server.settimeout(0.2)
        self.port = self.server.getsockname()[1]
        self.requests = []
        self.running = True
        self.threads = [threading.Thread(target=self.accept_loop, daemon=True)]
        self.threads[0].start()
        self.tunnels = []
        self.log = io.StringIO()   # what the tunnel says about refused connections
        patcher = mock.patch.object(sys, 'stderr', self.log)
        patcher.start()
        self.addCleanup(patcher.stop)

    def tearDown(self):
        for t in self.tunnels:
            t.close()
        self.running = False
        for th in self.threads:
            th.join(3)
        self.server.close()

    def accept_loop(self):
        while self.running:
            try:
                raw, _ = self.server.accept()
            except socket.timeout:
                continue
            except OSError:
                return
            th = threading.Thread(target=self.serve_one, args=(raw,), daemon=True)
            self.threads.append(th)
            th.start()

    def serve_one(self, raw):
        try:
            with self.ctx.wrap_socket(raw, server_side=True) as s:
                s.settimeout(5)
                head = b''
                while b'\r\n\r\n' not in head:
                    chunk = s.recv(4096)
                    if not chunk:
                        return
                    head += chunk
                self.requests.append(head)
                s.sendall(b'HTTP/1.1 101 Switching Protocols\r\n\r\n')
                while True:   # echo, upper-cased
                    data = s.recv(65536)
                    if not data:
                        break
                    s.sendall(data.upper())
        except (ssl.SSLError, OSError):
            pass

    def tunnel(self, host='localhost', port=None, **kw):
        kw.setdefault('cafile', self.cert)
        t = wss_tunnel.Tunnel(host, port or self.port, **kw)
        t.start()
        self.tunnels.append(t)
        return t

    def connect(self, t):
        c = socket.create_connection(('127.0.0.1', t.port), 5)
        c.settimeout(5)
        return c

    def read_until(self, c, marker):
        data = b''
        while marker not in data:
            chunk = c.recv(65536)
            if not chunk:
                break
            data += chunk
        return data

    def handshake(self, t):
        c = self.connect(t)
        c.sendall(REQUEST)
        self.assertIn(b'101 Switching Protocols', self.read_until(c, b'\r\n\r\n'))
        return c

    def test_the_request_reaches_the_server_with_the_real_host_and_bytes_flow_both_ways(self):
        t = self.tunnel()
        c = self.handshake(t)
        c.sendall(b'hello')
        self.assertEqual(self.read_until(c, b'HELLO'), b'HELLO')
        c.close()
        self.assertEqual(len(self.requests), 1)
        self.assertIn(b'Host: localhost:%d\r\n' % self.port, self.requests[0])
        self.assertNotIn(b'127.0.0.1:5555', self.requests[0])

    def test_a_certificate_nobody_trusts_is_refused(self):
        t = self.tunnel(cafile=None)   # the system's authorities do not know this one
        c = self.connect(t)
        c.sendall(REQUEST)
        self.assertEqual(self.read_until(c, b'\r\n\r\n'), b'')
        c.close()
        t.close()
        self.assertEqual(t.stats()['refused'], 1)
        self.assertIn('refused a connection', self.log.getvalue())
        self.assertEqual(self.requests, [])

    def test_a_certificate_for_another_name_is_refused(self):
        t = self.tunnel(host='127.0.0.1')   # the certificate names localhost, not this address
        c = self.connect(t)
        c.sendall(REQUEST)
        self.assertEqual(self.read_until(c, b'\r\n\r\n'), b'')
        c.close()
        t.close()
        self.assertEqual(t.stats()['refused'], 1)
        self.assertIn('refused a connection', self.log.getvalue())
        self.assertEqual(self.requests, [])

    def test_connect_dials_that_address_and_keeps_the_name_for_tls_and_host(self):
        t = self.tunnel(host='ws.example.invalid', connect='127.0.0.1')   # a name no resolver knows: only --connect reaches the server
        c = self.handshake(t)
        c.sendall(b'hi')
        self.assertEqual(self.read_until(c, b'HI'), b'HI')
        c.close()
        self.assertIn(b'Host: ws.example.invalid:%d\r\n' % self.port, self.requests[0])

    def test_an_empty_connect_is_refused_not_taken_for_none(self):
        with self.assertRaises(ValueError):   # an empty variable in a script must not send the test to the real DNS name
            wss_tunnel.Tunnel('localhost', self.port, connect='')

    def test_connect_still_checks_the_certificate_against_the_name(self):
        t = self.tunnel(host='other.example.invalid', connect='127.0.0.1')   # the certificate does not name it
        c = self.connect(t)
        c.sendall(REQUEST)
        self.assertEqual(self.read_until(c, b'\r\n\r\n'), b'')
        c.close()
        t.close()
        self.assertEqual(t.stats()['refused'], 1)
        self.assertEqual(self.requests, [])

    def test_a_server_that_is_not_there_is_refused_and_counted(self):
        free = socket.socket()
        free.bind(('127.0.0.1', 0))
        dead = free.getsockname()[1]
        free.close()
        t = self.tunnel(port=dead)
        c = self.connect(t)
        c.sendall(REQUEST)
        self.assertEqual(self.read_until(c, b'\r\n\r\n'), b'')
        c.close()
        t.close()
        self.assertEqual(t.stats()['refused'], 1)
        self.assertIn('refused a connection', self.log.getvalue())

    def test_a_request_that_never_ends_is_refused_not_forwarded(self):
        t = self.tunnel()
        c = self.connect(t)
        try:
            c.sendall(b'GET /' + b'a' * 70000)
        except OSError:
            pass   # the tunnel may hang up before all of it is sent
        self.assertEqual(self.read_until(c, b'\r\n\r\n'), b'')
        c.close()
        t.close()
        self.assertEqual(t.stats()['refused'], 1)
        self.assertIn('refused a connection', self.log.getvalue())
        self.assertEqual(self.requests, [])

    def test_a_connection_idle_longer_than_the_connect_timeout_still_works(self):
        t = self.tunnel(connect_timeout=0.4)
        c = self.handshake(t)
        time.sleep(1.0)
        c.sendall(b'late')
        self.assertEqual(self.read_until(c, b'LATE'), b'LATE')
        c.close()

    def test_both_directions_at_once_lose_nothing(self):
        t = self.tunnel()
        c = self.handshake(t)
        payload = bytes(range(97, 123)) * 40000   # about 1 MB of lower case letters
        got = bytearray()

        def reader():
            while len(got) < len(payload):
                chunk = c.recv(65536)
                if not chunk:
                    break
                got.extend(chunk)

        rt = threading.Thread(target=reader)
        rt.start()
        for i in range(0, len(payload), 16384):
            c.sendall(payload[i:i + 16384])
        rt.join(20)
        c.close()
        self.assertEqual(bytes(got), payload.upper())

    def test_eight_connections_at_once(self):
        t = self.tunnel()
        results = []

        def one(i):
            c = self.handshake(t)
            msg = b'bot%d' % i
            c.sendall(msg)
            results.append(self.read_until(c, msg.upper()) == msg.upper())
            c.close()

        threads = [threading.Thread(target=one, args=(i,)) for i in range(8)]
        for th in threads:
            th.start()
        for th in threads:
            th.join(10)
        t.close()
        self.assertEqual(results, [True] * 8)
        self.assertEqual(t.stats()['connections'], 8)
        self.assertEqual(t.stats()['refused'], 0)

    def test_the_client_closing_its_side_still_gets_what_the_server_sent(self):
        t = self.tunnel()
        c = self.handshake(t)
        c.sendall(b'abc')
        c.shutdown(socket.SHUT_WR)
        self.assertEqual(self.read_until(c, b'ABC'), b'ABC')
        c.close()

    def test_closing_the_tunnel_with_connections_open_returns_at_once(self):
        t = self.tunnel()
        c = self.handshake(t)
        start = time.monotonic()
        t.close()
        self.assertLess(time.monotonic() - start, 1.5)
        c.close()

    def test_closing_with_traffic_in_flight_leaves_no_task_or_transport_behind(self):
        t = self.tunnel()
        conns = [self.handshake(t) for _ in range(4)]
        for c in conns:
            c.sendall(b'x' * 50000)   # data still moving when the tunnel closes
        with self.assertNoLogs('asyncio'):   # "Task was destroyed but it is pending" and the like
            with warnings.catch_warnings():
                warnings.simplefilter('error', ResourceWarning)   # an unclosed transport
                t.close()
                gc.collect()
        for c in conns:
            c.close()

    def test_a_client_that_never_sends_its_request_is_refused_after_the_header_timeout(self):
        t = self.tunnel(header_timeout=0.3)
        c = self.connect(t)   # connects and says nothing
        self.assertEqual(self.read_until(c, b'\r\n\r\n'), b'')
        c.close()
        t.close()
        self.assertEqual(t.stats()['refused'], 1)
        self.assertIn('no complete request head', self.log.getvalue())
        self.assertEqual(self.requests, [])

    def test_counters_add_up(self):
        t = self.tunnel()
        for _ in range(2):
            c = self.handshake(t)
            c.sendall(b'abc')
            self.read_until(c, b'ABC')
            c.close()
        t.close()
        stats = t.stats()
        self.assertEqual(stats['connections'], 2)
        self.assertGreater(stats['bytes_up'], 2 * len(b'abc'))
        self.assertGreater(stats['bytes_down'], 2 * len(b'ABC'))


if __name__ == '__main__':
    unittest.main()
