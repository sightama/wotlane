#!/usr/bin/env python3
# ABOUTME: Tests for the wss tunnel (tools/wss_tunnel.py): the Host header is rewritten to the real host, bytes go both ways through TLS,
# ABOUTME: an untrusted certificate is refused unless a CA file or --insecure says otherwise, and the counters add up. Run: python tools/test_wss_tunnel.py
import shutil
import socket
import ssl
import subprocess
import sys
import tempfile
import threading
import unittest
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


@unittest.skipUnless(shutil.which('openssl'), 'needs the openssl command to make a certificate')
class TunnelTest(unittest.TestCase):
    """A TLS server with a self-signed certificate for localhost behind the tunnel."""

    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.mkdtemp()
        cls.cert, cls.key = str(Path(cls.dir) / 'cert.pem'), str(Path(cls.dir) / 'key.pem')
        subprocess.run(['openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-keyout', cls.key, '-out', cls.cert, '-days', '1',
                        '-subj', '/CN=localhost', '-addext', 'subjectAltName=DNS:localhost'],
                       check=True, capture_output=True)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.dir, ignore_errors=True)

    def setUp(self):
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(self.cert, self.key)
        self.server = socket.socket()
        self.server.bind(('127.0.0.1', 0))
        self.server.listen(4)
        self.server.settimeout(0.2)
        self.port = self.server.getsockname()[1]
        self.requests = []
        self.running = True
        self.thread = threading.Thread(target=self.serve, args=(ctx,), daemon=True)
        self.thread.start()
        self.tunnels = []

    def tearDown(self):
        self.running = False
        self.thread.join(2)
        self.server.close()
        for t in self.tunnels:
            t.close()

    def serve(self, ctx):
        while self.running:
            try:
                raw, _ = self.server.accept()
            except socket.timeout:
                continue
            try:
                with ctx.wrap_socket(raw, server_side=True) as s:
                    s.settimeout(2)
                    head = b''
                    while b'\r\n\r\n' not in head:
                        head += s.recv(4096)
                    self.requests.append(head)
                    s.sendall(b'HTTP/1.1 101 Switching Protocols\r\n\r\n')
                    while True:   # echo, upper-cased
                        data = s.recv(4096)
                        if not data:
                            break
                        s.sendall(data.upper())
            except (ssl.SSLError, OSError):
                pass

    def tunnel(self, **kw):
        t = wss_tunnel.Tunnel('localhost', self.port, **kw)
        t.start()
        self.tunnels.append(t)
        return t

    def connect(self, t):
        c = socket.create_connection(('127.0.0.1', t.port), 2)
        c.settimeout(2)
        return c

    def read_until(self, c, marker):
        data = b''
        while marker not in data:
            chunk = c.recv(4096)
            if not chunk:
                break
            data += chunk
        return data

    def test_the_request_reaches_the_server_with_the_real_host_and_bytes_flow_both_ways(self):
        t = self.tunnel(cafile=self.cert)
        c = self.connect(t)
        c.sendall(REQUEST)
        self.assertIn(b'101 Switching Protocols', self.read_until(c, b'\r\n\r\n'))
        c.sendall(b'hello')
        self.assertEqual(self.read_until(c, b'HELLO'), b'HELLO')
        c.close()
        self.assertEqual(len(self.requests), 1)
        self.assertIn(b'Host: localhost:%d\r\n' % self.port, self.requests[0])
        self.assertNotIn(b'127.0.0.1:5555', self.requests[0])

    def test_a_certificate_nobody_trusts_is_refused(self):
        t = self.tunnel()   # no CA file: the system's authorities do not know this one
        c = self.connect(t)
        c.sendall(REQUEST)
        self.assertEqual(self.read_until(c, b'\r\n\r\n'), b'')
        self.assertEqual(self.requests, [])

    def test_insecure_accepts_it(self):
        t = self.tunnel(insecure=True)
        c = self.connect(t)
        c.sendall(REQUEST)
        self.assertIn(b'101', self.read_until(c, b'\r\n\r\n'))

    def test_counters_add_up(self):
        t = self.tunnel(cafile=self.cert)
        for _ in range(2):
            c = self.connect(t)
            c.sendall(REQUEST)
            self.read_until(c, b'\r\n\r\n')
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
