#!/usr/bin/env python3
"""Check map changes for clients without the FTE/QSS extensions.

Vanilla derived clients (Qrack, ProQuake) drop with "CL_KeepaliveMessage:
received a message" if a reliable message arrives while they load a map, and
copy the message holding the serverinfo into an 8192 byte buffer. Scripted
NetQuake clients join a real dedicated server on loopback and check both, plus
legacy downloads during loading. Needs a server build and a Quake pak0.pak;
the download checks also need pak1.pak beside it, because shareware servers
don't open loose files.
"""
from pathlib import Path
import argparse, os, shutil, socket, struct, subprocess, tempfile, time

ROOT = Path(__file__).resolve().parents[2]
CTL, UNREL, EOM, ACK, DATA = 0x80000000, 0x100000, 0x80000, 0x20000, 0x10000
LEGACY_BUFFER = 8192
PASSWORD = 'legacysignon'
PROBE = bytes((i * 31 + i // 251) % 256 for i in range(16389))
failures = []


def check(name, ok, detail=''):
    print(f"{'PASS' if ok else 'FAIL'}: {name}{f' ({detail})' if detail else ''}", flush=True)
    if not ok:
        failures.append(name)


class Client:
    def __init__(self, name, port, pext='pext'):
        self.name, self.port, self.pext = name, port, pext
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(('127.0.0.1', 0))
        self.sock.setblocking(False)
        self.addr = ('127.0.0.1', port)
        self.connected = self.hold = self.deaf = False
        self.stage = 0          # last signon number, 0 once told to reconnect
        self.messages = []      # (stage it arrived in, payload)
        self.recvseq = self.sendseq = self.unrelseq = 0
        self.partial, self.queue, self.waiting = b'', [], None
        self.lastconnect = self.lastmove = 0
        self.file, self.filesize = bytearray(), None

    def command(self, text):
        self.queue.append(b'\x04' + text.encode('latin1') + b'\0')

    def prespawn(self):
        self.hold = False
        self.command(f'name "{self.name}"')
        self.command('prespawn')

    def unreliable(self, payload):
        self.sock.sendto(struct.pack('>II', UNREL | (8 + len(payload)), self.unrelseq) + payload, self.addr)
        self.unrelseq += 1

    def pump(self):
        now = time.monotonic()
        if not self.connected and now - self.lastconnect > .5:
            self.lastconnect = now
            self.sock.sendto(struct.pack('>I', CTL | 12) + b'\x01QUAKE\0\x03', self.addr)
        while True:
            try:
                packet = self.sock.recv(70000)
            except (BlockingIOError, ConnectionResetError):
                break
            header = struct.unpack('>I', packet[:4])[0]
            if header & CTL:
                if packet[4] == 0x81 and not self.connected:
                    self.connected = True
                    self.addr = ('127.0.0.1', struct.unpack('<I', packet[5:9])[0] or self.port)
                continue
            seq = struct.unpack('>I', packet[4:8])[0]
            if header & ACK:
                if self.waiting and seq == self.sendseq:
                    self.sendseq += 1
                    self.waiting = None
            elif header & DATA:
                if self.deaf:
                    continue    # a lagging client: the server keeps resending
                self.sock.sendto(struct.pack('>II', ACK | 8, seq), self.addr)
                if seq == self.recvseq:
                    self.recvseq += 1
                    self.partial += packet[8:]
                    if header & EOM:
                        message, self.partial = self.partial, b''
                        self.reliable(message)
            elif header & UNREL and packet[8:9] == b'\x32' and self.filesize is not None:
                offset, size = struct.unpack('<IH', packet[9:15])
                if offset == len(self.file):
                    self.file += packet[15:15 + size]
                self.unreliable(b'\x33' + struct.pack('<IH', offset, size))
        if self.connected and not self.waiting and self.queue:
            payload, self.queue = b''.join(self.queue), []
            self.waiting = struct.pack('>II', DATA | EOM | (8 + len(payload)), self.sendseq) + payload
            self.sock.sendto(self.waiting, self.addr)
            self.lastsend = now
        elif self.waiting and now - self.lastsend > .4:
            self.sock.sendto(self.waiting, self.addr)
            self.lastsend = now
        if self.connected and now - self.lastmove > 1:
            self.lastmove = now
            self.unreliable(b'\x01')

    def reliable(self, message):
        self.messages.append((self.stage, message))
        if b'cmd pext\n' in message:
            self.command(self.pext)
        if b'\treconnect\n' in message or b'\t//reconnect' in message:
            self.stage = 0
        if b'cl_downloadbegin ' in message:
            self.filesize = int(message.split(b'cl_downloadbegin ')[1].split()[0])
            self.command('sv_startdownload')
        if b' Server (' in message:
            self.stage = 1
            if not self.hold:
                self.prespawn()
            return
        # Updates may follow these in the same message. The server ignores a
        # command sent for the wrong stage, so a chance match does no harm.
        if b'\x19\x02' in message and self.stage < 3:
            self.stage = 2
            self.command('color 4 4')
            self.command('spawn ')
        elif b'\x19\x03' in message and self.stage == 2:
            self.stage = 3
            self.command('begin')


def run(clients, seconds, until=None):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        for client in clients:
            client.pump()
        if until and until():
            return True
        time.sleep(.002)
    return False


def rcon(port, command):
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        payload = b'\x05' + PASSWORD.encode() + b'\0' + command.encode() + b'\0'
        sock.sendto(struct.pack('>I', CTL | (4 + len(payload))) + payload, ('127.0.0.1', port))


def spawned(clients):
    return lambda: all(c.stage == 3 for c in clients)


def test(port, registered):
    watcher, legacy, lagging, loader = (Client(n, port) for n in ('watcher', 'legacy', 'lagging', 'loader'))
    modern = Client('modern', port, 'pext 0x32455446 0x28')
    clients = [watcher, legacy, lagging, loader, modern]
    check('all clients join', run(clients, 12, spawned(clients)))
    run(clients, 1)

    # Everyone else finishes the map change while these are still loading. One
    # of them has also stopped acknowledging, so old chat is queued behind it.
    for client in (legacy, loader, modern):
        client.hold = True
    lagging.deaf = True
    before = {c: len(c.messages) for c in clients}
    for i in range(160):
        rcon(port, f'say filler line number {i:03d} ........................')
        run(clients, .01)
    rcon(port, 'changelevel e1m2')
    check('clients start loading', run(clients, 8, lambda: all(c.stage == 1 for c in (legacy, loader, modern))))
    loader.command('download maps/legacy_probe.bsp' if registered else 'ping')
    watcher.command('name renamed')
    run(clients, 1.5)
    lagging.deaf = False
    run(clients, 6, lambda: lagging.stage == 3 and registered and b'cl_downloadfinished' in b''.join(m for _, m in loader.messages))

    def since(client):
        return client.messages[before[client]:]
    during = [m for stage, m in since(legacy) if stage == 1]
    check('nothing reliable while a legacy client loads', not during, f'{len(during)} messages')
    check('extended clients still get updates while loading', any(b'renamed' in m for s, m in since(modern) if s == 1))
    if registered:
        check('legacy download completes while loading', bytes(loader.file) == PROBE, f'{len(loader.file)} of {len(PROBE)} bytes')
        check('legacy download is reported finished', any(b'cl_downloadfinished' in m for _, m in since(loader)))
    else:
        print('SKIP: legacy download (no pak1.pak)', flush=True)

    mark = len(legacy.messages)
    for client in (legacy, loader, modern):
        client.prespawn()
    check('all clients finish the map change', run(clients, 8, spawned(clients)))
    run(clients, .5)
    check('held updates arrive after loading', any(b'renamed' in m for _, m in legacy.messages[mark:]))

    everything = b''.join(m for _, m in since(lagging))
    info = [m for _, m in since(lagging) if b' Server (' in m]
    check('lagging client gets one serverinfo', len(info) == 1)
    check('serverinfo fits a legacy loading buffer', bool(info) and len(info[0]) <= LEGACY_BUFFER,
          f'{max(map(len, info), default=0)} bytes')
    check('serverinfo carries nothing else', bool(info) and b'filler' not in info[0] and info[0].endswith(b'\x19\x01'))
    check('queued chat is still delivered', everything.count(b'filler') == 160, f"{everything.count(b'filler')} of 160")
    check('queued chat comes before the serverinfo', 0 <= everything.rfind(b'filler') < everything.find(b' Server ('))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    default = ROOT / ('Windows/VisualStudio/Build-quakespasm/x64/Release/quakespasm.exe' if os.name == 'nt' else 'Quake/quakespasm')
    parser.add_argument('--bin', type=Path, default=default)
    parser.add_argument('--pak', type=Path, required=True)
    args = parser.parse_args()

    with tempfile.TemporaryDirectory(prefix='qssm-legacy-signon-', ignore_cleanup_errors=True) as work:
        game = Path(work) / 'id1'
        (game / 'maps').mkdir(parents=True)
        shutil.copy2(args.pak.resolve(), game / 'pak0.pak')
        pak1 = args.pak.resolve().with_name('pak1.pak')
        if pak1.exists():
            shutil.copy2(pak1, game / 'pak1.pak')
        (game / 'maps/legacy_probe.bsp').write_bytes(PROBE)
        (game / 'autoexec.cfg').write_text(
            f'sv_public 0\nnet_ice_broker ""\nrcon_password {PASSWORD}\ndeathmatch 1\nsamelevel 1\nmap e1m1\n')
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
            sock.bind(('127.0.0.1', 0))
            port = sock.getsockname()[1]
        options = {'stdin': subprocess.PIPE, 'stdout': subprocess.DEVNULL, 'stderr': subprocess.DEVNULL}
        if os.name == 'nt':     # the Windows server needs a real console
            startup = subprocess.STARTUPINFO()
            startup.dwFlags, startup.wShowWindow = subprocess.STARTF_USESHOWWINDOW, 0
            options = {'creationflags': subprocess.CREATE_NEW_CONSOLE, 'startupinfo': startup}
        server = subprocess.Popen([str(args.bin.resolve()), '-dedicated', '8', '-ip', '127.0.0.1', '-port', str(port),
                                   '-protocol', '666', '-basedir', work, '-nohome', '-noquakeimport'], cwd=work, **options)
        try:
            test(port, pak1.exists())
            check('server is still running', server.poll() is None)
        finally:
            server.kill()
            server.wait()
    if failures:
        raise SystemExit(f'{len(failures)} legacy signon checks failed')
    print('legacy signon: PASS')


if __name__ == '__main__':
    main()
