"""Recover a continuous PCM timeline while rejecting unbounded packet-clock drift."""


class AudioSampleClock:
    def __init__(self, rate=48000, residual_limit_ms=30):
        if rate <= 0 or residual_limit_ms < 0:
            raise ValueError('Invalid sample clock configuration')
        self.rate = rate
        self.limit_ns = round(residual_limit_ms * 1000000)
        self.origin = None
        self.samples = 0
        self.residuals_ms = []

    def append(self, packet_pts_ns, sample_count):
        if packet_pts_ns < 0 or sample_count <= 0:
            raise ValueError('Invalid PCM packet')
        if self.origin is None:
            self.origin = packet_pts_ns
        sample_pts = self.origin + self.samples * 1000000000 // self.rate
        residual = packet_pts_ns - sample_pts
        if abs(residual) > self.limit_ns:
            raise ValueError('Packet clock diverges from continuous PCM; reject measurement')
        self.samples += sample_count
        self.residuals_ms.append(residual / 1000000)
        return sample_pts
