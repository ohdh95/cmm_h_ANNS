"""SSH transport and the line-oriented retained-session gate subprocess."""
import hashlib
import json
import os
from pathlib import Path, PurePosixPath
import queue
import re
import shlex
import subprocess
import threading

from protocol import Protocol

LAUNCH_APP = """
import os, sys
binary = sys.argv[1]
argv = sys.argv[2:]
if not os.path.isabs(binary) or os.path.realpath(binary) != binary or argv.count(binary) != 1:
    raise ValueError('unexpected guest executable')
start = open('/proc/self/stat').read().rsplit(')', 1)[1].split()[19]
print(f'PAPER06_GUEST_PID pid={os.getpid()} start_ticks={start}', flush=True)
os.execvp(argv[0], argv)
"""
STOP_APP = """
import os, select, signal, sys
pid, started, binary = int(sys.argv[1]), sys.argv[2], sys.argv[3]
try:
    fd = os.pidfd_open(pid)
except ProcessLookupError:
    sys.exit(0)
try:
    proc = f'/proc/{pid}'
    current = open(proc + '/stat').read().rsplit(')', 1)[1].split()[19]
    if current != started or os.readlink(proc + '/exe') != binary or os.stat(proc).st_uid != os.getuid():
        raise ValueError('guest cleanup target identity mismatch')
    signal.pidfd_send_signal(fd, signal.SIGTERM)
    poll = select.poll()
    poll.register(fd, select.POLLIN)
    if not poll.poll(5000):
        signal.pidfd_send_signal(fd, signal.SIGKILL)
        if not poll.poll(3000):
            raise TimeoutError('authenticated guest process did not exit')
except (FileNotFoundError, ProcessLookupError):
    pass
finally:
    os.close(fd)
"""
UPLOAD = """
import hashlib, os, pathlib, sys, tempfile
dest, expected = pathlib.Path(sys.argv[1]), sys.argv[2]
fd, tmp = tempfile.mkstemp(prefix='.upload-', dir=dest.parent)
try:
    sha = hashlib.sha256()
    with os.fdopen(fd, 'wb') as out:
        while data := sys.stdin.buffer.read(1024 * 1024):
            sha.update(data)
            out.write(data)
    if sha.hexdigest() != expected:
        raise ValueError('upload SHA256 mismatch')
    os.link(tmp, dest)
    print(sha.hexdigest())
finally:
    os.unlink(tmp)
"""
DISCOVER = r"""
import json, re, subprocess, sys
from pathlib import Path
region, memdev, dax, nvme = sys.argv[1:]
for name, pattern in [(region, r'region\d+'), (memdev, r'mem\d+'), (dax, r'dax\d+\.\d+'), (nvme, r'/dev/nvme\d+')]:
    if not re.fullmatch(pattern, name):
        raise ValueError('invalid guest device identity')
cxl = Path('/sys/bus/cxl/devices')
region_path = (cxl / region).resolve(strict=True)
mem_path = (cxl / memdev).resolve(strict=True)
interleave = int((region_path / 'interleave_ways').read_text(), 0)
if interleave != 1:
    raise ValueError('the portable VM requires one CXL Type-3 target')
def listed(*arguments):
    output = json.loads(subprocess.check_output(['cxl', 'list', *arguments], text=True))
    return [output] if isinstance(output, dict) else output
regions = listed('--regions', '--region=' + region, '--targets')
if len(regions) != 1 or regions[0]['region'] != region:
    raise ValueError('could not uniquely identify the CXL region')
mappings = regions[0]['mappings']
if len(mappings) != 1 or mappings[0]['position'] != 0:
    raise ValueError('CXL region has an unexpected mapping')
mapping = mappings[0]
target = (region_path / 'target0').read_text().strip()
if target != mapping['decoder']:
    raise ValueError('CXL region decoder differs from the kernel target')
if 'memdev' in mapping:
    if mapping['memdev'] != memdev:
        raise ValueError('unexpected CXL memdev for region')
else:
    endpoints = listed('--endpoints', '--memdev=' + memdev)
    if len(endpoints) != 1 or endpoints[0]['host'] != memdev or endpoints[0]['endpoint'].removeprefix('endpoint') != target.removeprefix('decoder').split('.')[0]:
        raise ValueError('CXL endpoint does not match the memdev')
dax_path = (Path('/sys/bus/dax/devices') / dax).resolve(strict=True)
if region_path not in dax_path.parents or (dax_path / 'driver').resolve(strict=True).name != 'kmem':
    raise ValueError('the region dax device must be bound to system RAM')
cmmh_node = int((dax_path / 'target_node').read_text())
cmmh = Path('/sys/devices/system/node') / f'node{cmmh_node}'
if (cmmh / 'cpulist').read_text().strip() or not list(cmmh.glob('memory[0-9]*')):
    raise ValueError('expected a CPU-less CMM-H memory node')
online = [(m / 'state').read_text().strip() for m in cmmh.glob('memory[0-9]*')]
if not any(state == 'online' for state in online):
    raise ValueError('CMM-H memory blocks are offline')
controllers = []
for controller in Path('/sys/class/nvme').glob('nvme[0-9]*'):
    if (controller / 'model').read_text().strip() == 'FEMU CXL-SSD Controller':
        controllers.append('/dev/' + controller.name)
if controllers != [nvme]:
    raise ValueError('expected exactly one named FEMU CXL-SSD Controller')
print(json.dumps(dict(region=region, memdev=memdev, dax=dax, nvme=nvme,
    guest_boot_id=Path('/proc/sys/kernel/random/boot_id').read_text().strip(),
    cmmh_gpa_base=int((region_path / 'resource').read_text(),0),
    cmmh_bytes=int((region_path / 'size').read_text(),0),
    cmmh_node=cmmh_node, lsa_bytes=int((mem_path / 'label_storage_size').read_text(),0),
    online_blocks=online.count('online'))))
"""


def digest_file(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def require_guest_path(path):
    if not isinstance(path, str) or not path.startswith('/') or '..' in PurePosixPath(path).parts:
        raise ValueError('guest path must be absolute and normalized')
    if path != str(PurePosixPath(path)) or path.startswith('//'):
        raise ValueError('guest path must be absolute and normalized')
    return path


class Guest:
    def __init__(self, ssh):
        port = ssh['port']
        user = ssh['user']
        key, known_hosts = Path(ssh['key']), Path(ssh['known_hosts'])
        if not re.fullmatch(r'[a-z_][a-z0-9_-]*', user) or not 1024 <= port <= 65535:
            raise ValueError('invalid guest SSH local port or user')
        if not key.is_absolute() or not key.is_file() or not known_hosts.is_absolute() or not known_hosts.is_file():
            raise ValueError('guest SSH key and pinned known_hosts file are required')
        if digest_file(known_hosts) != ssh['known_hosts_sha256']:
            raise ValueError('guest SSH host-key file changed')
        self.prefix = [
            'ssh', '-F', '/dev/null', '-T', '-o', 'BatchMode=yes', '-o', 'StrictHostKeyChecking=yes',
            '-o', 'GlobalKnownHostsFile=/dev/null', '-o', 'UpdateHostKeys=no',
            '-o', 'IdentitiesOnly=yes', '-o', 'ConnectTimeout=8', '-o', 'ConnectionAttempts=1',
            '-o', 'ServerAliveInterval=10', '-o', 'ServerAliveCountMax=3', '-p', str(port),
            '-i', str(key), '-o', f'UserKnownHostsFile={shlex.quote(str(known_hosts))}', f'{user}@127.0.0.1',
        ]

    def command(self, args):
        return [*self.prefix, shlex.join(args)]

    def remote(self, args, timeout=120):
        command = self.command(args)
        result = subprocess.run(command, stdin=subprocess.DEVNULL, capture_output=True, timeout=timeout)
        if result.returncode:
            error = result.stderr.decode(errors='replace').strip()[-2000:]
            raise RuntimeError(f'guest command {args[0]} exited {result.returncode}: {error}')
        return result.stdout

    def upload(self, source, target):
        require_guest_path(target)
        expected = digest_file(source)
        command = self.command(['python3', '-c', UPLOAD, target, expected])
        with Path(source).open('rb') as stream:
            result = subprocess.run(command, stdin=stream, capture_output=True, check=True, timeout=600)
        if result.stdout.decode().strip() != expected:
            raise ValueError('unexpected guest upload SHA256 receipt')

    def fetch(self, source, target):
        require_guest_path(source)
        expected = self.remote(['sha256sum', '--', source]).decode().split()[0]
        target = Path(target)
        with target.open('xb') as stream:
            subprocess.run(self.command(['cat', '--', source]), stdin=subprocess.DEVNULL,
                           stdout=stream, stderr=subprocess.PIPE, check=True, timeout=600)
        if digest_file(target) != expected:
            raise ValueError('guest fetch SHA256 mismatch')

    def stream(self, args, binary, directory):
        require_guest_path(binary)
        return Protocol(Stream(self, args, binary, directory))

    def discover(self, expected):
        cmd = ['python3', '-c', DISCOVER, *(expected[k] for k in ('region', 'memdev', 'dax', 'nvme'))]
        return json.loads(self.remote(cmd))


class Stream:
    def __init__(self, guest, args, binary, directory):
        self.queue = queue.Queue()
        self.lines = []
        self.pid = None
        self.started = None
        self.guest = guest
        self.binary = binary
        self.closed = False
        self.reader_error = None
        directory = Path(directory)
        self.log = (directory / 'guest-stdout.log').open('x')
        try:
            with (directory / 'guest-stderr.log').open('xb') as error_log:
                command = guest.command(['python3', '-u', '-c', LAUNCH_APP, binary, *args])
                self.process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                                stderr=error_log, text=True, encoding='utf-8')
        except BaseException:
            self.log.close()
            raise
        self.reader = threading.Thread(target=self._read, daemon=True)
        self.reader.start()

    def _read(self):
        try:
            for line in self.process.stdout:
                self.log.write(line)
                self.log.flush()
                text = line.rstrip('\r\n')
                if text.startswith('PAPER06_GUEST_PID'):
                    match = re.fullmatch(r'PAPER06_GUEST_PID pid=([1-9]\d*) start_ticks=([1-9]\d*)', text)
                    if match is None or self.started is not None:
                        raise ValueError('unexpected guest PID announcement')
                    self.pid, self.started = int(match[1]), match[2]
                elif self.started is None:
                    raise ValueError('guest process did not announce its identity first')
                self.queue.put(text)
        except (OSError, UnicodeError, ValueError) as error:
            self.reader_error = error
        finally:
            self.queue.put(None)
            self.log.close()

    def send(self, value):
        if self.closed or value not in {'LOAD', 'GO', 'SAVE'}:
            raise ValueError('unexpected guest gate command')
        self.process.stdin.write(value + '\n')
        self.process.stdin.flush()

    def close(self, failed):
        if self.closed:
            return
        self.closed = True
        error = None
        try:
            if failed and self.started is not None:
                try:
                    self.guest.remote(['python3', '-c', STOP_APP, str(self.pid), self.started, self.binary], timeout=15)
                except (RuntimeError, subprocess.TimeoutExpired) as exc:
                    error = exc
            try:
                self.process.stdin.close()
            except BrokenPipeError:
                pass
            try:
                status = self.process.wait(timeout=10 if failed else 30)
            except subprocess.TimeoutExpired:
                self.process.terminate()
                try:
                    self.process.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    self.process.kill()
                    self.process.wait()
                if not failed:
                    raise
            else:
                if not failed and status:
                    raise RuntimeError(f'guest search exited with status {status}')
            if not failed and self.reader_error:
                raise self.reader_error
        finally:
            self.reader.join(timeout=3)
            self.process.stdout.close()
        if error:
            raise RuntimeError(f'guest search cleanup failed: {error}') from error
