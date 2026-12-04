"""Read the parked-workload gate protocol over authenticated SSH."""
import queue
import time

from evidence import need


class Protocol:
    gates = {'PROBE_READY', 'PROBE_MEASURED'}

    def __init__(self, stream):
        self.stream = stream

    @property
    def pid(self):
        return self.stream.pid

    def expect(self, marker, timeout=120):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            try:
                line = self.stream.queue.get(timeout=min(5, max(.01, end-time.monotonic())))
            except queue.Empty:
                continue
            if line is None:
                raise RuntimeError(f'guest exited before {marker}')
            self.stream.lines.append(line)
            tokens = line.split()
            if tokens and tokens[0] in self.gates:
                need(tokens[0] == marker, f'out-of-order guest gate {line}')
                return dict(token.split('=', 1) for token in tokens[1:])
        raise TimeoutError(f'guest gate {marker} timed out')

    def latest(self, marker):
        prefix = marker + ' '
        for line in reversed(self.stream.lines):
            if line.startswith(prefix):
                return dict(token.split('=', 1) for token in line[len(prefix):].split())
        raise ValueError(f'guest record {marker} missing')

    def send(self, token):
        self.stream.send(token)

    def close(self, failed):
        self.stream.close(failed)
