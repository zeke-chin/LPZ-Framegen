"""Run after build-g6.sh. Use the original server's G6SP codec, with a simulated GPU."""
import asyncio
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
G6 = ROOT / 'source/g6'
P = G6 / 'vendor/ps5'
sys.path.insert(0, str(Path(os.environ.get('G6_SUBS_DIR', ROOT.parent/'gta6-subs-ps5'))/'server'))
from gta6srv import protocol as wire
from gta6srv.protocol import T
from gta6srv.server import Server, HudPrefs
from gta6srv import lyrics
from gta6srv.hudstate import build

EMBEDDED_FLAGS = wire.DISPLAY_LYRICS | wire.DISPLAY_EQ | wire.DISPLAY_SCALE
assert EMBEDDED_FLAGS == 14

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

def connect(listener, hdr, embedded):
    s, _ = listener.accept()
    s.settimeout(4)
    hello = wire.Hello.unpack(receive(s, T.HELLO))
    if hello.caps == 0:
        hello = wire.Hello.unpack(receive(s, T.HELLO))
    caps = wire.CAP_VERIFIED | wire.CAP_LAYER | wire.CAP_RADIO | wire.CAP_WAVES | wire.CAP_AUDIO
    assert hello.caps == (caps | (wire.CAP_PRESENT if embedded else 0)) and hello.title == 'PPSA38500'
    assert hello.game_version == '01.002.001'
    flags = EMBEDDED_FLAGS if embedded else 0
    assert wire.Display.unpack(receive(s, T.DISPLAY)) == wire.Display(3840, 2160, hdr, 7, 48, flags)
    return s

def send(s, seq, encodings, expected=wire.ACK_SHOWN, due=0, full=1, flags=0, extra=b""):
    n = len(encodings)
    begin = wire.LAYER_BEGIN.pack(seq, 3840, 2160, 30, 17, full, 1, n)
    tiles = bytearray(wire.TILES_HDR.pack(seq, n, 0))
    px = bytes.fromhex('996633ff')
    data = [b'', px, px * wire.TILE_PX, (b'\xff' + px) * 128]
    for i, enc in enumerate(encodings):
        tile = data[enc]
        tiles.extend(wire.TILE_HDR.pack(i % 30, i // 30, enc, 0, 0, len(tile)))
        tiles.extend(tile)
    commit = wire.LAYER_COMMIT.pack(seq, n, 255, flags, due) + extra
    s.sendall(wire.frame(T.LAYER_BEGIN, begin) + wire.frame(T.TILES, tiles) + wire.frame(T.LAYER_COMMIT, commit))
    if expected is not None:
        ack(s, seq, expected, due)

def ack(s, seq, expected=wire.ACK_SHOWN, due=0):
    got, status, shown = wire.LAYER_ACK.unpack(receive(s, T.LAYER_ACK))
    assert (got, status) == (seq, expected), (got, status, seq, expected)
    assert (shown > 0) == (status == wire.ACK_SHOWN)
    if shown:
        assert shown >= due

def extensions(s):
    now = lambda: time.clock_gettime_ns(time.CLOCK_MONOTONIC) // 1000
    due = now() + 400000
    eq = wire.Equalizer((due // 1000) & 0xffffffff, 1260, 1260, 42, 30, 2, 1).pack()
    def motion(start, base):
        return wire.Lyrics(start, base, 0, -128, 0, 384, 300, 1, 255, 96,
                           0, 2, 0, 3, 0, 1, 1, 2, 0, 2, 1, 3).pack()
    def move(seq, base, target, bars=b''):
        body = wire.LAYER_COMMIT.pack(seq, 0, 255, 1 | (2 if bars else 0), target)
        packet = wire.frame(T.LAYER_COMMIT, body + motion(target or now(), base) + bars)
        assert len(packet) == (92 if bars else 80)
        s.sendall(packet)
    send(s, 10, [1] * 48, None, due, flags=3, extra=motion(due, 0) + eq)
    move(11, 10, due + 100000, eq)
    ack(s, 10, due=due)
    ack(s, 11, due=due + 100000)
    move(12, 11, 0)
    ack(s, 12)
    move(13, 10, 0)
    ack(s, 13, wire.ACK_DROPPED)
    send(s, 14, [], wire.ACK_DROPPED, flags=2, extra=eq[:-1])
    send(s, 15, [], wire.ACK_DROPPED, due=now() + 3000000)
    send(s, 16, [1] * 4, None, due=now() + 400000)
    send(s, 17, [1] * 6, None, due=now() + 600000)
    time.sleep(0.06)
    send(s, 18, [], None)
    ack(s, 16, wire.ACK_DROPPED)
    ack(s, 17, wire.ACK_DROPPED)
    ack(s, 18)
    send(s, 19, [], flags=2, extra=eq)
    send(s, 20, [])
    # One full SDR staging transfer, then the largest possible table (48 + 4 jobs).
    send(s, 21, [1] * 15)
    side = wire.Lyrics(now(), 0, 0, -128, 0, 384, 300, wire.EASE_SIDE, 255, 96,
                       0, 8, 0, 2, 0, 1, 1, 2, 0, 2, 0, 2, 58, 3)
    send(s, 22, [1] * 48, flags=3, extra=side.pack() + eq)

def stop(proc, temp):
    (temp / 'stop').touch()
    try:
        out, _ = proc.communicate(timeout=5)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait()
        raise
    assert proc.returncode == 0 and 'stopped' in out and not (temp / 'stop').exists(), out
    counts = [int(row.split()[1]) for row in out.splitlines() if row.startswith('post ')]
    maps = [(int(seq), int(base), bytes.fromhex(data)) for _, seq, base, data in
            (row.split() for row in out.splitlines() if row.startswith('scale '))]
    return counts, maps

async def scale_test(srv, session):
    # Feed synthetic song state to the real server renderer, encoder and TCP session.
    srv.loop = asyncio.get_running_loop()
    srv.prefs.musicPosition = 'left' if session.display.hdr else 'right'
    state = build(srv.prefs, None, None, 0, 0)
    cues = [dict(index=i, original=line, translation=zh, startSeconds=i*3, endSeconds=i*3+3)
            for i, (line, zh) in enumerate([('The last train', '末班车'), ('City lights', '城里的灯'),
                                           ('Across the bridge', '驶过大桥')])]
    expected = []
    for seq in (1, 2):
        state['music'] = dict(visible=True, audioId='feed', title='Night Train', artist='Westbound',
                              currentIndex=seq, positionSeconds=seq*3, cues=cues)
        with patch('gta6srv.server.build', return_value=state):
            srv.tick()
        assert session.stats['lyrics_scale'] and srv.column.anim.ease == wire.EASE_SIDE == 2
        a = srv.column.anim
        assert a.inset and a.row_ends.bit_count() == len(cues)
        if seq == 2:
            assert a.old1 == a.new0 and session.stats['lyrics_moves'] == 1
        # Independently number all visible source tiles, including static metadata.
        slots = bytearray(128)
        slot = 0
        for y in range(17):
            for x in range(30):
                if srv.column.frame[y*128:(y+1)*128, x*128:(x+1)*128, 3].any():
                    slot += 1
                    if a.y0 <= y < a.y1 and a.x0 <= x < a.x1:
                        slots[y*8 + x%8] = slot
        assert any(slots) and slot == srv.column.used
        expected.append((seq, seq-1, bytes(slots)))
        for _ in range(200):
            if not session.pending:
                break
            await asyncio.sleep(0.01)
        assert session.stats.get('shown_set') == seq, session.stats
    return expected

async def server_test(exe, temp, hdr):
    # Never connect to the operator's listening port. Server._client evicts
    # its current client whenever a second one connects.
    srv = Server(db=None, worker=None, prefs=HudPrefs(), state_dir=temp,
                 host='127.0.0.1', port=0, http_port=None)
    async with await asyncio.start_server(srv._client, '127.0.0.1', 0) as listener:
        config = temp / 'server.txt'
        config.write_text('127.0.0.1:%d\n' % listener.sockets[0].getsockname()[1])
        proc = subprocess.Popen([exe, config, str(hdr)], stdout=subprocess.PIPE, text=True)
        try:
            for _ in range(200):
                if srv.session and srv.session.display:
                    break
                await asyncio.sleep(0.02)
            session = srv.session
            assert session and session.verified and session.timed
            assert lyrics.supported(session.display, session.clock.offset)
            assert session.display.flags == EMBEDDED_FLAGS and session.display.hdr == hdr
            print('Server._client negotiated', session.hello.caps, session.display)
            expected = await scale_test(srv, session)
        finally:
            _, maps = await asyncio.to_thread(stop, proc, temp)
        assert maps == expected, maps
        print('scale', srv.prefs.musicPosition, 'HDR' if hdr else 'SDR', 'ease=2, map + reuse OK')

def run(exe, temp, hdr):
    embedded = exe.name == 'embedded'
    with socket.socket() as listener:
        listener.bind(('127.0.0.1', 0))
        listener.listen()
        listener.settimeout(5)
        config = temp / 'server.txt'
        config.write_text('127.0.0.1:%d\n' % listener.getsockname()[1])
        proc = subprocess.Popen([exe, config, str(hdr)], stdout=subprocess.PIPE, text=True)
        try:
            with connect(listener, hdr, embedded) as s:
                send(s, 1, [1, 2, 3])
                send(s, 2, [0], full=0)
                send(s, 3, [1] * 48)
                send(s, 4, [1] * 49, wire.ACK_DROPPED)
                send(s, 5, [])
                send(s, 6, [1], due=time.clock_gettime_ns(time.CLOCK_MONOTONIC) // 1000 + 50000)
            with connect(listener, hdr, embedded) as s:
                send(s, 7, [3])
                if embedded:
                    extensions(s)
            assert proc.poll() is None
        finally:
            counts, maps = stop(proc, temp)
        # Immediate clear may supersede the blank after the rejected 49th tile.
        if counts[3:5] == [0, 0]:
            counts.pop(3)
        assert counts[:7] == [3, 2, 48, 0, 1, 0, 1], counts
        if embedded:
            assert counts[7:15] == [52, 52, 48, 0, 4, 0, 15, 52], counts
            assert maps == [(22, 0, bytes(range(1, 9)) + bytes(range(31, 39)) + bytes(112))], maps
        print(exe.name, 'HDR' if hdr else 'SDR', counts, 'OK')

with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    for mode in ('split', 'embedded'):
        exe = tmp / mode
        with socket.socket() as local:
            local.bind(('127.0.0.1', 0))
            port = local.getsockname()[1]
        cmd = ['cc', '-O1', '-g', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-pthread',
               '-fsanitize=address,undefined', f'-DG6_PORT={port}', '-DLOCK_PORT=0',
               f'-DG6_ROOT="{tmp}"', '-o', exe]
        if mode == 'embedded':
            cmd.append('-DG6_EMBEDDED')
        for path in (G6, P/'common', P/'report', G6/'vendor/protocol', ROOT/'build-g6'):
            cmd.extend(['-I', path])
        subprocess.run(cmd + [ROOT/'tests/g6_host.c', G6/'client.c', G6/'producer.c',
                              P/'common/layer.c', P/'common/ovl_layer.c', P/'report/net.c',
                              P/'report/util.c', '-lm'], check=True)
        for hdr in (0, 1):
            run(exe, tmp, hdr)
            if mode == 'embedded':
                asyncio.run(server_test(exe, tmp, hdr))
