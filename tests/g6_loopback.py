"""Run after build-g6.sh. Use the original server's G6SP codec, with a simulated GPU."""
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
G6 = ROOT / 'source/g6'
P = G6 / 'vendor/ps5'
sys.path.insert(0, str(Path(os.environ.get('G6_SUBS_DIR', ROOT.parent/'gta6-subs-ps5'))/'server'))
from gta6srv import protocol as wire
from gta6srv.protocol import T

def receive(sock, kind):
    def take(n):
        data = bytearray()
        while len(data) < n:
            part = sock.recv(n - len(data))
            assert part, 'connection closed'
            data.extend(part)
        return bytes(data)
    while True:
        msg, n, seq, stamp = wire.parse_header(take(wire.FRAME.size))
        body = take(n)
        if msg == T.LOG:
            continue
        if msg == T.PING:
            sock.sendall(wire.frame(T.PONG, body, seq))
            continue
        assert msg == kind, (msg, kind, body[:32])
        return body

def connect(listener, hdr):
    s, _ = listener.accept()
    s.settimeout(4)
    hello = wire.Hello.unpack(receive(s, T.HELLO))
    if hello.caps == 0:
        hello = wire.Hello.unpack(receive(s, T.HELLO))
    assert hello.caps == wire.CAP_VERIFIED | wire.CAP_LAYER and hello.title == 'PPSA38500'
    assert hello.game_version == '01.002.001'
    assert wire.Display.unpack(receive(s, T.DISPLAY)) == wire.Display(3840, 2160, hdr, 7, 48)
    return s

def send(s, seq, encodings, expected=wire.ACK_SHOWN, due=0, full=1):
    n = len(encodings)
    begin = wire.LAYER_BEGIN.pack(seq, 3840, 2160, 30, 17, full, 1, n)
    tiles = bytearray(wire.TILES_HDR.pack(seq, n, 0))
    px = bytes.fromhex('996633ff')
    data = [b'', px, px * wire.TILE_PX, (b'\xff' + px) * 128]
    for i, enc in enumerate(encodings):
        tile = data[enc]
        tiles.extend(wire.TILE_HDR.pack(i % 30, i // 30, enc, 0, 0, len(tile)))
        tiles.extend(tile)
    commit = wire.LAYER_COMMIT.pack(seq, n, 255, 0, due)
    s.sendall(wire.frame(T.LAYER_BEGIN, begin) + wire.frame(T.TILES, tiles) + wire.frame(T.LAYER_COMMIT, commit))
    got, status, shown = wire.LAYER_ACK.unpack(receive(s, T.LAYER_ACK))
    assert (got, status) == (seq, expected), (got, status, seq, expected)
    assert (shown > 0) == (status == wire.ACK_SHOWN)
    assert shown >= due

def run(exe, temp, hdr):
    with socket.socket() as listener:
        listener.bind(('127.0.0.1', 0))
        listener.listen()
        listener.settimeout(5)
        config = temp / 'server.txt'
        config.write_text('127.0.0.1:%d\n' % listener.getsockname()[1])
        proc = subprocess.Popen([exe, config, str(hdr)], stdout=subprocess.PIPE, text=True)
        try:
            with connect(listener, hdr) as s:
                send(s, 1, [1, 2, 3])
                send(s, 2, [0], full=0)
                send(s, 3, [1] * 48)
                send(s, 4, [1] * 49, wire.ACK_DROPPED)
                send(s, 5, [])
                send(s, 6, [1], due=time.monotonic_ns() // 1000 + 50000)
            with connect(listener, hdr) as s:
                send(s, 7, [3])
            assert proc.poll() is None
        finally:
            proc.terminate()
            out, _ = proc.communicate(timeout=3)
        counts = [int(row.split()[1]) for row in out.splitlines()]
        assert counts[:8] == [3, 2, 48, 0, 0, 1, 0, 1], counts
        print(exe.name, 'HDR' if hdr else 'SDR', counts, 'OK')

with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    for mode in ('split', 'embedded'):
        exe = tmp / mode
        with socket.socket() as local:
            local.bind(('127.0.0.1', 0))
            port = local.getsockname()[1]
        cmd = ['cc', '-O1', '-g', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-pthread',
               '-fsanitize=address,undefined', f'-DG6_PORT={port}', '-o', exe]
        if mode == 'embedded':
            cmd.append('-DG6_EMBEDDED')
        for path in (G6, P/'common', P/'report', G6/'vendor/protocol', ROOT/'build-g6'):
            cmd.extend(['-I', path])
        subprocess.run(cmd + [ROOT/'tests/g6_host.c', G6/'client.c', G6/'producer.c',
                              P/'common/layer.c', P/'common/ovl_layer.c', P/'report/net.c',
                              P/'report/util.c', '-lm'], check=True)
        for hdr in (0, 1):
            run(exe, tmp, hdr)
