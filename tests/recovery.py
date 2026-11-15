"""Normal desktop startup recovery; isolated files and native windows only."""
import json
import os
from pathlib import Path
import signal
import subprocess
import tempfile
import time
import unittest
from integration import BIN, SOCKET_DIR, Connection


class RecoveryTests(unittest.TestCase):
    def startup(self, readonly):
        with tempfile.TemporaryDirectory(prefix='ss-recovery-') as root:
            root = Path(root)
            directory = root / 'drawing'
            directory.mkdir()
            source = directory / 'drawing.ldv.json'
            backup = Path(str(source) + '.bak')
            damaged = json.dumps({'version': 4, 'objects': [], 'html_pages': {'bad': 'invalid'}})
            good = json.dumps({'version': 4, 'id': 'recovery-fixture', 'name': 'Recovered source', 'revision': 7, 'objects': []})
            source.write_text(damaged)
            backup.write_text(good)
            for path in (source, backup):
                Path(str(path) + '.lock').touch(mode=0o600)
            if readonly:
                directory.chmod(0o555)
            env = os.environ | {'XDG_CONFIG_HOME': str(root / 'config'), 'XDG_DATA_HOME': str(root / 'data')}
            with (root / 'stderr').open('w+') as log:
                process = subprocess.Popen([BIN, str(source)], env=env, stdout=subprocess.DEVNULL, stderr=log)
                state = None
                try:
                    deadline = time.monotonic() + 5
                    while time.monotonic() < deadline:
                        self.assertIsNone(process.poll())
                        for socket in SOCKET_DIR.glob('live-*.sock'):
                            try:
                                connection = Connection(socket)
                                try: result = connection.request(method='state', compact=True)
                                finally: connection.close()
                                if result.get('result', {}).get('pid') == process.pid:
                                    state = result['result']
                                    break
                            except (OSError, EOFError):
                                pass
                        if state: break
                        time.sleep(.02)
                    self.assertIsNotNone(state)
                    self.assertEqual(state['id'], 'recovery-fixture')
                    self.assertEqual(state['revision'], 7)
                    self.assertEqual(state['path'], str(source))
                    self.assertEqual(state['dirty'], readonly)
                    self.assertEqual(state['save_failed'], readonly)
                    self.assertEqual(backup.read_text(), good)
                    if readonly:
                        self.assertEqual(source.read_text(), damaged)
                    else:
                        self.assertEqual(json.loads(source.read_text())['id'], 'recovery-fixture')
                    self.assertFalse(Path(str(source) + '.draft').exists())
                finally:
                    # Error recovery deliberately shows a modal dialog. Kill
                    # only this temporary test process, without saving on close.
                    if process.poll() is None:
                        os.kill(process.pid, signal.SIGKILL)
                    process.wait(timeout=3)
                    directory.chmod(0o700)
                    for socket in SOCKET_DIR.glob('live-*.sock'):
                        if state and socket.name == f'live-{state["session"]}.sock':
                            socket.unlink(missing_ok=True)

    def test_success_preserves_valid_backup(self):
        self.startup(False)

    @unittest.skipIf(os.geteuid() == 0, 'requires ordinary filesystem permissions')
    def test_failed_write_keeps_recovered_document_dirty(self):
        self.startup(True)

    def test_recovered_internal_draft_preserves_ownership_marker(self):
        with tempfile.TemporaryDirectory(prefix='ss-recovery-draft-') as root:
            root = Path(root)
            drawings = root / 'data' / 'lazydraw-desktop' / 'drawings'
            drawings.mkdir(parents=True)
            source = drawings / 'untitled-draft-rec.ldv.json'
            backup = Path(str(source) + '.bak')
            marker = Path(str(source) + '.draft')
            damaged = json.dumps({'version': 5, 'objects': [], 'html_pages': {'bad': 'invalid'}})
            good = json.dumps({'version': 5, 'id': 'draft-rec-id', 'name': 'Untitled', 'revision': 3, 'objects': []})
            marker_data = {'version': 1, 'kind': 'sidesketch-internal-draft',
                           'document_id': 'draft-rec-id', 'filename': source.name}
            source.write_text(damaged)
            backup.write_text(good)
            marker.write_text(json.dumps(marker_data))
            env = os.environ | {'XDG_CONFIG_HOME': str(root / 'config'), 'XDG_DATA_HOME': str(root / 'data')}
            with (root / 'stderr').open('w+') as log:
                process = subprocess.Popen([BIN, str(source)], env=env, stdout=subprocess.DEVNULL, stderr=log)
                state = None
                try:
                    deadline = time.monotonic() + 5
                    while time.monotonic() < deadline:
                        self.assertIsNone(process.poll())
                        for socket in SOCKET_DIR.glob('live-*.sock'):
                            try:
                                connection = Connection(socket)
                                try: result = connection.request(method='state', compact=True)
                                finally: connection.close()
                                if result.get('result', {}).get('pid') == process.pid:
                                    state = result['result']
                                    break
                            except (OSError, EOFError):
                                pass
                        if state: break
                        time.sleep(.02)
                    self.assertIsNotNone(state)
                    self.assertEqual(state['id'], 'draft-rec-id')
                    self.assertEqual(state['path'], str(source))
                    self.assertEqual(json.loads(source.read_text())['id'], 'draft-rec-id')
                    self.assertEqual(json.loads(marker.read_text()), marker_data)
                finally:
                    if process.poll() is None:
                        os.kill(process.pid, signal.SIGKILL)
                    process.wait(timeout=3)
                    if state:
                        (SOCKET_DIR / f'live-{state["session"]}.sock').unlink(missing_ok=True)


if __name__ == '__main__':
    unittest.main(verbosity=2)
