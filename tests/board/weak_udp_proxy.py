"""Bounded UDP link emulator on test ports only; SSH and normal NIC qdiscs are untouched."""
import heapq
import random
import select
import socket
import threading
import time
import queue


class WeakUdpProxy:
    def __init__(self, listen, target, allowed=None):
        self.allowed = allowed
        self.socket = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.socket.bind(('0.0.0.0', listen))
        self.socket.setblocking(False)
        self.target = (socket.gethostbyname(target[0]), target[1])
        self.client = None
        self.profile = dict(rate=0, loss=0., delay=0., jitter=0., blackhole=False)
        self.pending = []
        self.serial = [0., 0.]
        self.sequence = 0
        self.random = random.Random(3576)
        self.counts = dict(received=0, forwarded=0, lost=0, tail_dropped=0, blackholed=0, peak=0)
        self.running = True
        self.commands = queue.SimpleQueue()
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.thread.start()

    def configure(self, **profile):
        self.commands.put(dict(rate=0, loss=0., delay=0., jitter=0., blackhole=False) | profile)

    def run(self):
        while self.running:
            while not self.commands.empty():
                self.profile = self.commands.get()
                self.serial = [0., 0.]
                self.pending.clear()
            now = time.monotonic()
            while self.pending and self.pending[0][0] <= now:
                _, _, packet, destination = heapq.heappop(self.pending)
                try:
                    self.socket.sendto(packet, destination)
                    self.counts['forwarded'] += 1
                except (BlockingIOError, OSError):
                    self.counts['tail_dropped'] += 1
            readable, _, _ = select.select([self.socket], [], [], .002)
            if not readable:
                continue
            try:
                packet, source = self.socket.recvfrom(65536)
            except BlockingIOError:
                continue
            if self.allowed and source != self.target and source[0] != self.allowed:
                continue
            self.counts['received'] += 1
            upstream = source != self.target
            if upstream:
                self.client = source
                destination = self.target
            else:
                if not self.client:
                    continue
                destination = self.client
            profile = self.profile
            if profile['blackhole']:
                self.counts['blackholed'] += 1
                continue
            data = len(packet) >= 4 and not packet[0] & 0x80
            if data and self.random.random() < profile['loss']:
                self.counts['lost'] += 1
                continue
            ready = time.monotonic() + profile['delay'] + self.random.random() * profile['jitter']
            if data and profile['rate']:
                direction = int(upstream)
                self.serial[direction] = max(time.monotonic(), self.serial[direction]) + len(packet) * 8 / profile['rate']
                if self.serial[direction] - time.monotonic() > .25:
                    # Drop at a bounded router queue; do not build seconds of stale media.
                    self.serial[direction] -= len(packet) * 8 / profile['rate']
                    self.counts['tail_dropped'] += 1
                    continue
                ready = max(ready, self.serial[direction] + profile["delay"])
            if len(self.pending) >= 4096:
                self.counts['tail_dropped'] += 1
                continue
            self.sequence += 1
            heapq.heappush(self.pending, (ready, self.sequence, packet, destination))
            self.counts['peak'] = max(self.counts['peak'], len(self.pending))

    def close(self):
        self.running = False
        self.thread.join(timeout=2)
        self.socket.close()
