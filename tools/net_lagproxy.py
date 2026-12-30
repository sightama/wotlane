#!/usr/bin/env python3
# ABOUTME: Latency proxy between game clients and wotm_server that adds a round trip, jitter and periodic spikes, one listening port per
# ABOUTME: player, so the server's own ping sees them: UDP for ENet (tools/net_check.py --rtt), --tcp for the browsers' WebSocket.
"""Usage: python3 tools/net_lagproxy.py --to <host>:<port> --link <listen port>:<rtt ms>[:<jitter ms>] [--link ...] [--tcp]
                                    [--spike <listen port>:<every s>:<extra rtt ms>:<length ms>] [--loss <listen port>:<percent>]
                                    [--uplink <listen port>:<kbit/s>] [--seed N]
  Each link is one client: its packets (UDP) or bytes (--tcp: every connection to the listen port gets its own to the server, which is
  how a browser's /lobby and /match WebSockets go through) go to the server and the replies come back, each way delayed by half the
  round trip plus a random part spread evenly over the jitter (rtt/2 - jitter/2 to rtt/2 + jitter/2), never earlier than the data
  before it in the same direction. A spike adds its extra round trip to that link for `length` ms every `every` s (a ping that jumps
  from 60 to 230 now and then, as a home connection does). A loss drops that share of the link's packets each way (UDP); on TCP a
  lost chunk comes late instead, by a retransmission timeout (retransmit_ms), and holds what follows it, as a lost segment does. An
  uplink cap sends what the client sends at that rate, one chunk after another (a slow upload; the replies are not capped). Prints one
  'listening' line per link once ready."""
import argparse
import asyncio
import random
import sys


def parse_link(spec):
    parts = spec.split(':')
    if len(parts) not in (2, 3):
        raise ValueError(f'bad link {spec!r}: expected <listen port>:<rtt ms>[:<jitter ms>]')
    return int(parts[0]), float(parts[1]), float(parts[2]) if len(parts) == 3 else 0.0


def parse_spike(spec):
    parts = spec.split(':')
    if len(parts) != 4:
        raise ValueError(f'bad spike {spec!r}: expected <listen port>:<every s>:<extra rtt ms>:<length ms>')
    return int(parts[0]), float(parts[1]), float(parts[2]), float(parts[3])


def spike_extra_ms(spike, t):
    """The extra round trip at `t` s since the proxy started: (every s, extra ms, length ms), or None for no spikes."""
    if not spike:
        return 0.0
    every, extra, length = spike
    return extra if t >= every and (t % every) * 1000 < length else 0.0


def parse_loss(spec):
    parts = spec.split(':')
    if len(parts) != 2:
        raise ValueError(f'bad loss {spec!r}: expected <listen port>:<percent>')
    return int(parts[0]), float(parts[1]) / 100


def parse_uplink(spec):
    parts = spec.split(':')
    if len(parts) != 2:
        raise ValueError(f'bad uplink {spec!r}: expected <listen port>:<kbit/s>')
    return int(parts[0]), float(parts[1])


def retransmit_ms(rtt, jitter):
    """How much later a lost TCP segment arrives: TCP's least retransmission timeout (200 ms), or the round trip plus four times its
    spread on a longer path (RFC 6298's RTO with the jitter as the deviation)."""
    return max(200.0, rtt + 4 * jitter)


def uplink_done(busy_until, now, nbytes, kbps):
    """When a capped uplink has sent `nbytes` handed to it at `now`, after whatever it was still sending (`busy_until`); no cap: now."""
    if kbps <= 0:
        return now
    return max(busy_until, now) + nbytes * 8 / (kbps * 1000)


def one_way_ms(rtt, jitter, x):
    """One direction's delay for a uniform draw x in [0, 1)."""
    return max(0.0, rtt / 2 + (x - 0.5) * jitter)


class Direction:
    """Delays packets by the link's one-way time, keeping their order."""

    def __init__(self, loop, rtt, jitter, rng, spike=None, t0=0.0, loss=0.0, tcp=False, kbps=0.0):
        self.loop, self.rtt, self.jitter, self.rng, self.spike, self.t0 = loop, rtt, jitter, rng, spike, t0
        self.loss, self.tcp, self.kbps = loss, tcp, kbps
        self.last = 0.0
        self.busy_until = 0.0   # when a capped uplink is done sending what it has

    def send(self, deliver, nbytes=0):
        now = self.loop.time()
        rtt = self.rtt + spike_extra_ms(self.spike, now - self.t0)
        lost = self.loss > 0 and self.rng.random() < self.loss
        if lost and not self.tcp:
            return
        sent = uplink_done(self.busy_until, now, nbytes, self.kbps)
        self.busy_until = sent
        late = retransmit_ms(rtt, self.jitter) / 1000 if lost else 0.0
        due = max(self.last + 1e-6, sent + late + one_way_ms(rtt, self.jitter, self.rng.random()) / 1000)
        self.last = due
        self.loop.call_at(due, deliver)


class Upstream(asyncio.DatagramProtocol):
    """The proxy's socket toward the server for one link: replies go back to the client."""

    def __init__(self, link):
        self.link = link

    def datagram_received(self, data, addr):
        self.link.down.send(lambda: self.link.listener.sendto(data, self.link.client))


class Link(asyncio.DatagramProtocol):
    def __init__(self, loop, server, rtt, jitter, rng, spike=None, t0=0.0, loss=0.0, kbps=0.0):
        self.loop, self.server = loop, server
        self.up = Direction(loop, rtt, jitter, rng, spike, t0, loss, kbps=kbps)
        self.down = Direction(loop, rtt, jitter, rng, spike, t0, loss)
        self.listener = self.upstream = self.client = None

    def connection_made(self, transport):
        self.listener = transport

    def datagram_received(self, data, addr):
        self.client = addr
        self.up.send(lambda: self.upstream.sendto(data, self.server), len(data))


def end_writing(writer):
    """The far side gets EOF and may still send, as TCP's FIN leaves it (a full close here would reset what it sends next, and a reset
    can throw away bytes it has not read yet)."""
    if writer.is_closing():
        return
    if not writer.can_write_eof():
        writer.close()
        return
    try:
        writer.write_eof()
    except OSError:   # the far side's socket is gone already
        writer.close()


async def pump(reader, writer, direction):
    """Copies a byte stream, each chunk after the direction's delay; when the near side ends, the far side gets EOF after the same delay
    (or a close, when the near side was reset). It stops when the far side is lost: what it would copy there could never arrive."""
    try:
        while data := await reader.read(65536):
            if writer.is_closing():
                return
            direction.send(lambda data=data: writer.write(data), len(data))
    except ConnectionError:
        direction.send(writer.close)
        return
    direction.send(lambda: end_writing(writer))


async def tcp_link(loop, server, listen, rtt, jitter, rng, spike, t0, loss=0.0, kbps=0.0):
    async def accepted(client_reader, client_writer):
        try:
            server_reader, server_writer = await asyncio.open_connection(*server)
        except OSError:
            client_writer.close()
            return
        up = Direction(loop, rtt, jitter, rng, spike, t0, loss, tcp=True, kbps=kbps)
        down = Direction(loop, rtt, jitter, rng, spike, t0, loss, tcp=True)

        # one side lost (the server closes outright after its drain, or a reset): the other side closes after what is still on its way
        # to it, so it sees the end as it would with no proxy (a write to a lost transport raises nothing, so the pumps cannot tell)
        async def close_other_when_lost(lost, other):
            try:
                await lost.wait_closed()
            except Exception:   # lost with an error: the same end
                pass
            loop.call_at(max(up.last, down.last, loop.time()) + 1e-6, other.close)

        watchers = [asyncio.create_task(close_other_when_lost(client_writer, server_writer)),
                    asyncio.create_task(close_other_when_lost(server_writer, client_writer))]
        await asyncio.gather(pump(client_reader, server_writer, up), pump(server_reader, client_writer, down))
        # both ways have ended: each side's last EOF or bytes go out after their delay, then the connection closes
        last = max(up.last, down.last)
        loop.call_at(last + 1e-6, client_writer.close)
        loop.call_at(last + 1e-6, server_writer.close)
        await asyncio.gather(*watchers)

    return await asyncio.start_server(accepted, '127.0.0.1', listen)


async def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--to', required=True)
    ap.add_argument('--link', action='append', required=True)
    ap.add_argument('--spike', action='append', default=[])
    ap.add_argument('--loss', action='append', default=[])
    ap.add_argument('--uplink', action='append', default=[])
    ap.add_argument('--tcp', action='store_true')
    ap.add_argument('--seed', type=int, default=1)
    a = ap.parse_args()
    host, port = a.to.rsplit(':', 1)
    server = (host, int(port))
    loop = asyncio.get_running_loop()
    t0 = loop.time()
    rng = random.Random(a.seed)
    spikes = {p: (every, extra, length) for p, every, extra, length in map(parse_spike, a.spike)}
    losses = dict(map(parse_loss, a.loss))
    uplinks = dict(map(parse_uplink, a.uplink))
    servers = []
    for spec in a.link:
        listen, rtt, jitter = parse_link(spec)
        spike, loss, kbps = spikes.get(listen), losses.get(listen, 0.0), uplinks.get(listen, 0.0)
        if a.tcp:
            servers.append(await tcp_link(loop, server, listen, rtt, jitter, rng, spike, t0, loss, kbps))
        else:
            link = Link(loop, server, rtt, jitter, rng, spike, t0, loss, kbps)
            await loop.create_datagram_endpoint(lambda link=link: link, local_addr=('127.0.0.1', listen))
            link.upstream, _ = await loop.create_datagram_endpoint(lambda link=link: Upstream(link), remote_addr=server)
        extra = f', spikes of +{spike[1]:g} ms for {spike[2]:g} ms every {spike[0]:g} s' if spike else ''
        extra += f', {loss * 100:g}% loss' if loss else ''
        extra += f', uplink {kbps:g} kbit/s' if kbps else ''
        print(f'listening on {listen} ({"tcp" if a.tcp else "udp"}): rtt {rtt:g} ms, jitter {jitter:g} ms{extra}', flush=True)
    await asyncio.Event().wait()


if __name__ == '__main__':
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        sys.exit(0)
