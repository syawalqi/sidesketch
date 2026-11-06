"""Headless fake peers exercise native transport budgets and safe discovery."""
import json
import os
from pathlib import Path
import signal
import socket
import subprocess
import tempfile
import threading
import time
import unittest
import uuid
from mcp import MCP
from integration import BIN
from startup import startup_interposer, paused_environment


class Peer:
    def __init__(self, runtime, path='', delay=0, opening_until=0):
        directory = Path(runtime) / 'sidesketch'
        directory.mkdir(exist_ok=True)
        self.session = str(uuid.uuid4())
        self.path = directory / f'live-{self.session}.sock'
        self.delay = delay
        self.opening_until = opening_until
        self.state = {'session': self.session, 'id': 'fixture', 'name': 'fake editor',
                      'pid': 42, 'generation': 1, 'revision': 1, 'path': str(path)}
        self.stopping = threading.Event()
        self.server = socket.socket(socket.AF_UNIX)
        self.server.bind(str(self.path))
        self.server.listen(8)
        self.server.settimeout(.1)
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.thread.start()

    def run(self):
        while not self.stopping.is_set():
            try: connection, _ = self.server.accept()
            except socket.timeout: continue
            except OSError: break
            with connection:
                connection.settimeout(.1)
                data = b''
                try:
                    while b'\n' not in data and not self.stopping.is_set():
                        try: chunk = connection.recv(8192)
                        except socket.timeout: continue
                        if not chunk: break
                        data += chunk
                    if b'\n' not in data: continue
                    if self.delay is None:
                        while not self.stopping.is_set():
                            try:
                                if not connection.recv(8192): break
                            except socket.timeout: continue
                        continue
                    if self.stopping.wait(self.delay): continue
                    request = json.loads(data.split(b'\n')[0])
                    state = self.state | {'opening': time.monotonic() < self.opening_until}
                    connection.sendall((json.dumps({'id': request['id'], 'ok': True, 'result': state}) + '\n').encode())
                except (OSError, ValueError):
                    pass

    def close(self):
        self.stopping.set()
        self.server.close()
        self.thread.join(timeout=2)
        assert not self.thread.is_alive()
        self.path.unlink(missing_ok=True)


class DiscoveryTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='ss-discovery-')
        self.root = Path(self.temp.name)
        self.env = os.environ | {'XDG_RUNTIME_DIR': self.temp.name,
                                 'XDG_CONFIG_HOME': str(self.root / 'config'),
                                 'XDG_DATA_HOME': str(self.root / 'data'),
                                 'DISPLAY': '', 'WAYLAND_DISPLAY': ''}
        self.peers = []
        self.client = MCP(self.env)
        self.drawing = self.root / 'drawing.ldv.json'
        self.drawing.write_text(json.dumps({'version': 2, 'id': 'fixture', 'revision': 1, 'objects': []}))

    def tearDown(self):
        self.client.close()
        for peer in self.peers: peer.close()
        self.temp.cleanup()

    def peer(self, **kwargs):
        peer = Peer(self.root, **kwargs)
        self.peers.append(peer)
        return peer

    def test_healthy_discovery(self):
        self.peer()
        self.peer()
        self.assertEqual(len(self.client.data('list_canvases')['items']), 2)

    def test_incomplete_discovery_cannot_launch(self):
        self.peer()
        self.peer(delay=None)
        start = time.monotonic()
        reply = self.client.call('list_canvases')['result']
        self.assertTrue(reply['isError'])
        self.assertEqual(reply['structuredContent']['code'], 'TIMEOUT')
        self.assertLess(time.monotonic() - start, 2.5)
        reply = self.client.call('open_canvas', path=str(self.drawing))['result']
        self.assertTrue(reply['isError'])
        self.assertEqual(reply['structuredContent']['code'], 'TIMEOUT')
        self.assertFalse(Path(str(self.drawing) + '.lock').exists())

    def test_targeted_reuse_despite_another_stalled_peer(self):
        self.peer(delay=None)
        owner = self.peer(path=self.drawing)
        reply = self.client.data('open_canvas', path=str(self.drawing))
        self.assertTrue(reply['reused'])
        self.assertEqual(reply['canvas']['session'], owner.session)
        self.assertFalse(Path(str(self.drawing) + '.lock').exists())

    def test_wait_for_opening_owner_without_launching(self):
        owner = self.peer(path=self.drawing, opening_until=time.monotonic() + .25)
        reply = self.client.data('open_canvas', path=str(self.drawing))
        self.assertTrue(reply['reused'])
        self.assertEqual(reply['canvas']['session'], owner.session)
        self.assertFalse(Path(str(self.drawing) + '.lock').exists())

    def test_full_uuid_cli_does_not_scan_unrelated_peers(self):
        self.peer(delay=None)
        owner = self.peer(path=self.drawing)
        start = time.monotonic()
        result = subprocess.run([BIN, 'bridge', 'list', '--session', owner.session],
                                env=self.env, text=True, capture_output=True, timeout=3)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)['session'], owner.session)
        self.assertLess(time.monotonic() - start, .8)

    def test_uuid_shaped_canvas_name_retains_cli_lookup(self):
        owner = self.peer(path=self.drawing)
        owner.state['name'] = str(uuid.uuid4())
        result = subprocess.run([BIN, 'bridge', 'list', '--session', owner.state['name']],
                                env=self.env, text=True, capture_output=True, timeout=3)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)['session'], owner.session)

    @unittest.skipIf(os.geteuid() == 0, 'requires ordinary directory permissions')
    def test_unreadable_directory_is_not_an_empty_scan(self):
        directory = self.root / 'sidesketch'
        directory.mkdir()
        directory.chmod(0)
        try:
            reply = self.client.call('open_canvas', path=str(self.drawing))['result']
            self.assertTrue(reply['isError'])
            self.assertEqual(reply['structuredContent']['code'], 'FILE_ACCESS')
            self.assertFalse(Path(str(self.drawing) + '.lock').exists())
        finally:
            directory.chmod(0o700)

    def test_total_open_deadline_includes_discovery(self):
        for _ in range(8): self.peer(delay=.5)
        interposer = startup_interposer(self.root)
        marker = self.root / 'paused.pid'
        client = MCP(paused_environment(self.env, interposer, marker))
        pid = None
        try:
            start = time.monotonic()
            client.write({'jsonrpc': '2.0', 'id': 'opening', 'method': 'tools/call',
                          'params': {'name': 'open_canvas', 'arguments': {'path': str(self.drawing)}}})
            reply = client.read(timeout=13)['result']
            elapsed = time.monotonic() - start
            self.assertTrue(reply['isError'])
            self.assertEqual(reply['structuredContent']['code'], 'TIMEOUT', reply)
            self.assertGreater(elapsed, 9)
            self.assertLess(elapsed, 11.8)
            self.assertTrue(marker.exists())
            pid = int(marker.read_text())
        finally:
            if pid is None and marker.exists(): pid = int(marker.read_text())
            if pid:
                try: os.kill(pid, signal.SIGKILL)
                except ProcessLookupError: pass
            client.close()


if __name__ == '__main__':
    unittest.main(verbosity=2)
