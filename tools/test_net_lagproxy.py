#!/usr/bin/env python3
# ABOUTME: Tests for the latency proxy (tools/net_lagproxy.py): round trip near the asked one, jitter within its spread, order kept, UDP and TCP, spikes, loss, uplink cap.
# ABOUTME: Run: python tools/test_net_lagproxy.py
import socket
import subprocess
import sys
import threading
import time
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import net_lagproxy  # noqa: E402

PROXY = Path(__file__).resolve().parent / 'net_lagproxy.py'


class LinkSpecTest(unittest.TestCase):
    def test_port_rtt_and_jitter(self):
        self.assertEqual(net_lagproxy.parse_link('9001:60:10'), (9001, 60.0, 10.0))

    def test_jitter_defaults_to_zero(self):
        self.assertEqual(net_lagproxy.parse_link('9001:20'), (9001, 20.0, 0.0))

    def test_one_way_delay_stays_within_the_spread(self):
        delays = [net_lagproxy.one_way_ms(60, 20, x) for x in (0.0, 0.5, 0.999)]
        self.assertAlmostEqual(delays[0], 20.0)
        self.assertAlmostEqual(delays[1], 30.0)
        self.assertLess(delays[2], 40.0)

    def test_one_way_delay_is_never_negative(self):
        self.assertEqual(net_lagproxy.one_way_ms(2, 20, 0.0), 0.0)


class ProxyTest(unittest.TestCase):
    """A UDP echo server behind the proxy: what goes through comes back after the asked round trip, in order."""

    def setUp(self):
        self.echo = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.echo.bind(('127.0.0.1', 0))
        self.echo.settimeout(0.2)
        self.running = True
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()
        free = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        free.bind(('127.0.0.1', 0))
        self.listen = free.getsockname()[1]   # a port the system just handed out, for the proxy to listen on
        free.close()
        self.proxies = []

    def tearDown(self):
        self.running = False
        for p in self.proxies:
            p.terminate()
            p.wait()
        self.thread.join()
        self.echo.close()

    def serve(self):
        while self.running:
            try:
                data, addr = self.echo.recvfrom(2048)
            except socket.timeout:
                continue
            self.echo.sendto(data, addr)

    def start_proxy(self, link, *extra):
        p = subprocess.Popen([sys.executable, str(PROXY), '--to', f'127.0.0.1:{self.echo.getsockname()[1]}', '--link', link, *extra],
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        self.proxies.append(p)
        self.assertIn('listening', p.stdout.readline())

    def client(self):
        c = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        c.settimeout(2)
        self.addCleanup(c.close)
        return c

    def test_round_trip_is_the_asked_one(self):
        self.start_proxy(f'{self.listen}:80:0')
        c = self.client()
        times = []
        for i in range(7):
            t0 = time.monotonic()
            c.sendto(b'x%d' % i, ('127.0.0.1', self.listen))
            data, _ = c.recvfrom(2048)
            times.append((time.monotonic() - t0) * 1000)
            self.assertEqual(data, b'x%d' % i)
        # never early; late only by scheduling (the median, so a loaded machine does not fail it)
        self.assertGreaterEqual(min(times), 78)
        self.assertLess(sorted(times)[len(times) // 2], 120)

    def test_jitter_keeps_order(self):
        self.start_proxy(f'{self.listen}:40:30')
        c = self.client()
        for i in range(60):
            c.sendto(b'%d' % i, ('127.0.0.1', self.listen))
            time.sleep(0.002)
        got = [int(c.recvfrom(2048)[0]) for _ in range(60)]
        self.assertEqual(got, list(range(60)))

    def test_loss_drops_datagrams(self):
        self.start_proxy(f'{self.listen}:10:0', '--loss', f'{self.listen}:100')
        c = self.client()
        c.settimeout(0.5)
        c.sendto(b'gone', ('127.0.0.1', self.listen))
        with self.assertRaises(socket.timeout):
            c.recvfrom(2048)



class SpikeSpecTest(unittest.TestCase):
    def test_port_period_extra_and_length(self):
        self.assertEqual(net_lagproxy.parse_spike('9001:5:150:400'), (9001, 5.0, 150.0, 400.0))

    def test_extra_round_trip_only_inside_each_spike(self):
        spike = (5.0, 150.0, 400.0)   # every 5 s, 400 ms at +150 ms
        self.assertEqual(net_lagproxy.spike_extra_ms(spike, 4.9), 0.0)
        self.assertEqual(net_lagproxy.spike_extra_ms(spike, 5.1), 150.0)
        self.assertEqual(net_lagproxy.spike_extra_ms(spike, 5.5), 0.0)
        self.assertEqual(net_lagproxy.spike_extra_ms(None, 5.1), 0.0)


class LossAndUplinkSpecTest(unittest.TestCase):
    def test_loss_spec_is_port_and_percent(self):
        self.assertEqual(net_lagproxy.parse_loss('9001:3'), (9001, 0.03))

    def test_uplink_spec_is_port_and_kbits(self):
        self.assertEqual(net_lagproxy.parse_uplink('9001:256'), (9001, 256.0))

    def test_retransmit_wait_is_tcps_least_or_the_path(self):
        self.assertEqual(net_lagproxy.retransmit_ms(60, 10), 200.0)    # a short path: TCP's least retransmission timeout
        self.assertEqual(net_lagproxy.retransmit_ms(250, 50), 450.0)   # a long one: its round trip plus four times its jitter

    def test_uplink_sends_one_chunk_after_another_at_its_rate(self):
        # 1000 bytes at 80 kbit/s take 0.1 s; the second chunk waits for the first
        self.assertAlmostEqual(net_lagproxy.uplink_done(0.0, 5.0, 1000, 80), 5.1)
        self.assertAlmostEqual(net_lagproxy.uplink_done(5.1, 5.0, 1000, 80), 5.2)
        self.assertEqual(net_lagproxy.uplink_done(0.0, 5.0, 1000, 0), 5.0)   # no cap


class TcpProxyTest(unittest.TestCase):
    """A TCP echo server behind the proxy (--tcp, the browsers' WebSocket path): bytes come back after the round trip, in order."""

    def setUp(self):
        self.echo = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.echo.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.echo.bind(('127.0.0.1', 0))
        self.echo.listen()
        self.echo.settimeout(0.2)
        self.running = True
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()
        free = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        free.bind(('127.0.0.1', 0))
        self.listen = free.getsockname()[1]
        free.close()
        self.proxies = []

    def tearDown(self):
        self.running = False
        for p in self.proxies:
            p.terminate()
            p.wait()
        self.thread.join()
        self.echo.close()

    def serve(self):
        while self.running:
            try:
                conn, _ = self.echo.accept()
            except socket.timeout:
                continue
            threading.Thread(target=self.pump, args=(conn,), daemon=True).start()

    def pump(self, conn):
        with conn:
            while True:
                data = conn.recv(4096)
                if not data:
                    return
                conn.sendall(data)

    def test_round_trip_and_order(self):
        p = subprocess.Popen([sys.executable, str(PROXY), '--tcp', '--to', f'127.0.0.1:{self.echo.getsockname()[1]}',
                              '--link', f'{self.listen}:80:20'], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        self.proxies.append(p)
        self.assertIn('listening', p.stdout.readline())
        c = socket.create_connection(('127.0.0.1', self.listen), timeout=3)
        self.addCleanup(c.close)
        t0 = time.monotonic()
        c.sendall(b'a')
        self.assertEqual(c.recv(16), b'a')
        self.assertGreaterEqual((time.monotonic() - t0) * 1000, 68)   # 80 less the jitter's half on each way, at the least
        for i in range(50):
            c.sendall(b'%03d' % i)
        got = b''
        while len(got) < 150:
            got += c.recv(4096)
        self.assertEqual(got, b''.join(b'%03d' % i for i in range(50)))

    def start_tcp_proxy(self, *extra):
        p = subprocess.Popen([sys.executable, str(PROXY), '--tcp', '--to', f'127.0.0.1:{self.echo.getsockname()[1]}',
                              '--link', f'{self.listen}:20:0', *extra], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        self.proxies.append(p)
        self.assertIn('listening', p.stdout.readline())
        c = socket.create_connection(('127.0.0.1', self.listen), timeout=5)
        self.addCleanup(c.close)
        return c

    def test_loss_holds_the_stream_a_retransmission_each_way(self):
        c = self.start_tcp_proxy('--loss', f'{self.listen}:100')   # every chunk lost once: each way waits 200 ms more
        t0 = time.monotonic()
        c.sendall(b'a')
        self.assertEqual(c.recv(16), b'a')
        self.assertGreaterEqual((time.monotonic() - t0) * 1000, 420)

    def test_uplink_cap_paces_what_the_client_sends_only(self):
        c = self.start_tcp_proxy('--uplink', f'{self.listen}:160')   # 20 KB/s up, the replies uncapped
        t0 = time.monotonic()
        c.sendall(b'x' * 10000)
        got = 0
        while got < 10000:
            got += len(c.recv(65536))
        took = (time.monotonic() - t0) * 1000
        self.assertGreaterEqual(took, 480)   # 10000 bytes at 160 kbit/s: 500 ms, less a chunk's rounding
        self.assertLess(took, 1500)


class TcpHalfCloseTest(unittest.TestCase):
    """A server that refuses as wotm_server does: its last bytes, then FIN, reading on until the client's EOF or, past its drain time
    (wsCloseGraceMs), closing outright. Through the proxy the client gets the last bytes and EOF as with no proxy, never a reset that
    would throw them away, and it sees the connection end once the server has closed it."""

    def setUp(self):
        self.server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.server.bind(('127.0.0.1', 0))
        self.server.listen()
        self.drain_s = 5.0   # how long the server reads on after its FIN before it closes
        self.thread = threading.Thread(target=self.refuse, daemon=True)
        free = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        free.bind(('127.0.0.1', 0))
        self.listen = free.getsockname()[1]
        free.close()
        self.proxy = None

    def tearDown(self):
        self.server.close()   # an accept still waiting ends here
        if self.proxy:
            self.proxy.terminate()
            self.proxy.wait()
            self.proxy.stdout.close()
        self.thread.join(5)

    def refuse(self):
        try:
            conn, _ = self.server.accept()
        except OSError:
            return
        with conn:
            conn.recv(1)   # the client's first byte: it is there
            conn.sendall(b'REFUSED')
            conn.shutdown(socket.SHUT_WR)
            until = time.monotonic() + self.drain_s
            try:
                while (left := until - time.monotonic()) > 0:   # drains until the client's EOF (WsLink::closeGracefully)
                    conn.settimeout(left)
                    if not conn.recv(4096):
                        return
            except OSError:
                pass

    def connect(self):
        self.thread.start()
        self.proxy = subprocess.Popen([sys.executable, str(PROXY), '--tcp', '--to', f'127.0.0.1:{self.server.getsockname()[1]}',
                                       '--link', f'{self.listen}:20:0'], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        self.assertIn('listening', self.proxy.stdout.readline())
        c = socket.create_connection(('127.0.0.1', self.listen), timeout=5)
        self.addCleanup(c.close)
        c.sendall(b'x')
        return c

    def read_to_eof(self, c):
        got = b''
        while more := c.recv(4096):   # a reset raises ConnectionResetError here, the refusal lost
            got += more
        return got

    def sends_fail_within(self, c, secs):
        """Whether the client's sends (an input every 10 ms) fail within `secs`: the connection has ended."""
        until = time.monotonic() + secs
        while time.monotonic() < until:
            try:
                c.sendall(b'input')
            except OSError:
                return True
            time.sleep(0.01)
        return False

    def test_last_bytes_and_eof_reach_a_client_still_sending(self):
        c = self.connect()
        # a busy page: it goes on sending its inputs and reads only later
        until = time.monotonic() + 0.3
        while time.monotonic() < until:
            c.sendall(b'input')
            time.sleep(0.005)
        self.assertEqual(self.read_to_eof(c), b'REFUSED')

    def test_client_still_sending_sees_the_end_once_the_server_closed(self):
        self.drain_s = 0.3
        c = self.connect()
        self.assertEqual(self.read_to_eof(c), b'REFUSED')
        self.assertTrue(self.sends_fail_within(c, 3.0))

    def test_client_eof_ends_the_server_drain_and_the_connection(self):
        c = self.connect()
        self.assertEqual(self.read_to_eof(c), b'REFUSED')
        c.shutdown(socket.SHUT_WR)
        self.thread.join(2)
        self.assertFalse(self.thread.is_alive())   # the server saw the client's EOF
        self.assertTrue(self.sends_fail_within(c, 2.0))   # the proxy closed both sides once both ways had ended


if __name__ == '__main__':
    unittest.main()
