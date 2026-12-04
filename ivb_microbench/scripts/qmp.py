"""Bounded JSON QMP requests over a process-authenticated UNIX socket."""
import json
import socket
import stat
import struct
import time
from pathlib import Path

from process import require_process


class Qmp:
    def __init__(self, path, expected, timeout=10, *, allow_initial_root=False):
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.timeout = timeout
        self.pending = bytearray()
        self.sequence = 0
        try:
            path = Path(path)
            if not stat.S_ISSOCK(path.lstat().st_mode):
                raise ValueError('QMP endpoint must be a UNIX socket')
            self.sock.settimeout(timeout)
            self.sock.connect(str(path))
            peer = self.sock.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED, struct.calcsize('3i'))
            pid, uid, _ = struct.unpack('3i', peer)
            valid_uid = uid == expected['uid'] or (
                uid == 0 and allow_initial_root and '-runas' in expected['argv']
            )
            if pid != expected['pid'] or not valid_uid:
                raise ValueError('QMP peer PID/UID differs from recorded QEMU')
            require_process(expected)
            hello = self._receive(time.monotonic() + timeout)
            if not isinstance(hello.get('QMP'), dict):
                raise ValueError('invalid QMP greeting')
            self.command('qmp_capabilities')
        except BaseException:
            self.close()
            raise

    def _receive(self, deadline):
        while b'\n' not in self.pending:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError('QMP response timeout')
            self.sock.settimeout(remaining)
            data = self.sock.recv(65536)
            if not data:
                raise EOFError('QMP disconnected')
            self.pending.extend(data)
            if len(self.pending) > 4 * 1024 * 1024:
                raise ValueError('QMP frame too large')
        line, _, rest = self.pending.partition(b'\n')
        self.pending = rest
        message = json.loads(line)
        if not isinstance(message, dict):
            raise ValueError('QMP frame is not an object')
        return message

    def command(self, name, arguments=None):
        self.sequence += 1
        request = {'execute': name, 'id': self.sequence}
        if arguments is not None:
            request['arguments'] = arguments
        deadline = time.monotonic() + self.timeout
        try:
            self.sock.settimeout(self.timeout)
            self.sock.sendall(json.dumps(request).encode() + b'\r\n')
            while time.monotonic() < deadline:
                reply = self._receive(deadline)
                if 'event' in reply:
                    continue
                if reply.get('id') != self.sequence:
                    raise ValueError('unexpected QMP reply ID')
                if 'error' in reply:
                    raise RuntimeError(f'QMP {name}: {reply["error"]}')
                if 'return' not in reply:
                    raise ValueError('QMP response missing return')
                return reply['return']
            raise TimeoutError('QMP response timeout')
        except (OSError, EOFError, ValueError):
            self.close()
            raise

    def close(self):
        self.sock.close()

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()
