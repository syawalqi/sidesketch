"""Normal desktop startup recovery; isolated files and native windows only."""
import hashlib
import json
import os
from pathlib import Path
import signal
import subprocess
import tempfile
import time
import unittest
from integration import BIN, SOCKET_DIR, Connection


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def rpc_connect(socket_path):
    conn = Connection(socket_path)
    return conn


def find_app_socket(pid, deadline):
    while time.monotonic() < deadline:
        for sock in SOCKET_DIR.glob('live-*.sock'):
            try:
                conn = Connection(sock)
                try:
                    result = conn.request(method='state', compact=True)
                finally:
                    conn.close()
                if result.get('result', {}).get('pid') == pid:
                    return sock, result['result']
            except (OSError, EOFError):
                pass
        time.sleep(.02)
    return None, None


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

    def _create_downgraded_backup_state(self, root, directory):
        """Save format 6 at rev 2, clear last role, then save format 5 at rev 3 and 4."""
        source = directory / 'downgrade.ldv.json'
        source.write_text(json.dumps({
            'version': 6,
            'id': 'downgrade-recovery-doc',
            'name': 'Downgrade Recovery',
            'revision': 0,
            'objects': [],
        }))
        env = os.environ | {'XDG_CONFIG_HOME': str(root / 'config'),
                            'XDG_DATA_HOME': str(root / 'data')}
        with (root / 'create_stderr').open('w+') as log:
            process = subprocess.Popen([BIN, str(source)], env=env, stdout=subprocess.DEVNULL, stderr=log)
            sock, state = find_app_socket(process.pid, time.monotonic() + 5)
            try:
                self.assertIsNotNone(state)
                conn = Connection(sock)
                try:
                    # Save format 6 at revision 2 (create role shape -> rev 1, edit -> rev 2)
                    r1 = conn.request(
                        method='apply', document=state['id'], generation=state['generation'],
                        expected_revision=state['revision'],
                        commands=[
                            {'op': 'create', 'shape': {
                                'id': 'f1', 'type': 'frame', 'label': 'S1',
                                'x': 0, 'y': 0, 'w': 390, 'h': 600}},
                            {'op': 'create', 'shape': {
                                'id': 'r1', 'type': 'rectangle', 'screen': 'f1',
                                'x': 20, 'y': 20, 'w': 120, 'h': 40, 'role': 'hero'}},
                        ])
                    self.assertTrue(r1['ok'], r1)
                    st = conn.request(method='state')['result']
                    obj_rev = next(o['revision'] for o in st['objects'] if o['id'] == 'r1')
                    r2 = conn.request(
                        method='apply', document=st['id'], generation=st['generation'],
                        expected_revision=st['revision'],
                        commands=[{'op': 'update', 'id': 'r1', 'expected_revision': obj_rev,
                                   'changes': {'label': 'Format 6 Rev 2'}}])
                    self.assertTrue(r2['ok'], r2)
                    st = conn.request(method='state')['result']
                    self.assertEqual(st['revision'], 2)
                    self.assertTrue(conn.request(
                        method='save', document=st['id'], generation=st['generation'])['ok'])
                    self.assertEqual(json.loads(source.read_text())['version'], 6)

                    # Clear the last role -> save format 5 at revision 3
                    obj_rev = next(o['revision'] for o in st['objects'] if o['id'] == 'r1')
                    r3 = conn.request(
                        method='apply', document=st['id'], generation=st['generation'],
                        expected_revision=st['revision'],
                        commands=[{'op': 'update', 'id': 'r1', 'expected_revision': obj_rev,
                                   'changes': {'role': '', 'label': 'Format 5 Rev 3'}}])
                    self.assertTrue(r3['ok'], r3)
                    st = conn.request(method='state')['result']
                    self.assertEqual(st['revision'], 3)
                    self.assertTrue(conn.request(
                        method='save', document=st['id'], generation=st['generation'])['ok'])
                    self.assertEqual(json.loads(source.read_text())['version'], 5)

                    # Edit and save format 5 at revision 4
                    obj_rev = next(o['revision'] for o in st['objects'] if o['id'] == 'r1')
                    r4 = conn.request(
                        method='apply', document=st['id'], generation=st['generation'],
                        expected_revision=st['revision'],
                        commands=[{'op': 'update', 'id': 'r1', 'expected_revision': obj_rev,
                                   'changes': {'label': 'Format 5 Rev 4'}}])
                    self.assertTrue(r4['ok'], r4)
                    st = conn.request(method='state')['result']
                    self.assertEqual(st['revision'], 4)
                    self.assertTrue(conn.request(
                        method='save', document=st['id'], generation=st['generation'])['ok'])
                    self.assertEqual(json.loads(source.read_text())['version'], 5)
                finally:
                    conn.close()
            finally:
                process.terminate()
                try:
                    process.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
                if state:
                    (SOCKET_DIR / f'live-{state["session"]}.sock').unlink(missing_ok=True)
        return source

    def _run_downgraded_backup_recovery(self, readonly):
        with tempfile.TemporaryDirectory(prefix='ss-rec-rev3-') as root:
            root = Path(root)
            directory = root / 'drawing'
            directory.mkdir()
            source = self._create_downgraded_backup_state(root, directory)
            bak = Path(str(source) + '.bak')
            v6bak = Path(str(source) + '.v6.bak')
            self.assertTrue(bak.exists())
            self.assertTrue(v6bak.exists())
            self.assertEqual(json.loads(v6bak.read_text())['revision'], 2)
            self.assertEqual(json.loads(v6bak.read_text())['version'], 6)
            self.assertEqual(json.loads(bak.read_text())['revision'], 3)
            self.assertEqual(json.loads(bak.read_text())['version'], 5)
            bak_sha = sha256(bak)
            v6_sha = sha256(v6bak)
            bak_bytes = bak.read_bytes()

            damaged = '{corrupt primary at rev 4'
            source.write_text(damaged)
            if readonly:
                directory.chmod(0o555)
            env = os.environ | {'XDG_CONFIG_HOME': str(root / 'config'),
                                'XDG_DATA_HOME': str(root / 'data')}
            with (root / 'reopen_stderr').open('w+') as log:
                process = subprocess.Popen([BIN, str(source)], env=env, stdout=subprocess.DEVNULL, stderr=log)
                state = None
                try:
                    sock, state = find_app_socket(process.pid, time.monotonic() + 5)
                    self.assertIsNotNone(state)
                    self.assertEqual(state['revision'], 3)
                    self.assertEqual(state['dirty'], readonly)
                    self.assertEqual(state['save_failed'], readonly)
                    self.assertEqual(sha256(bak), bak_sha)
                    self.assertEqual(sha256(v6bak), v6_sha)
                    if readonly:
                        self.assertEqual(source.read_text(), damaged)
                    else:
                        restored = json.loads(source.read_text())
                        self.assertEqual(restored['revision'], 3)
                        self.assertEqual(restored['version'], 5)
                        self.assertEqual(source.read_bytes(), bak_bytes)
                finally:
                    if process.poll() is None:
                        os.kill(process.pid, signal.SIGKILL)
                    process.wait(timeout=3)
                    directory.chmod(0o700)
                    if state:
                        (SOCKET_DIR / f'live-{state["session"]}.sock').unlink(missing_ok=True)

    def test_recovery_prefers_newer_bak_revision_over_older_v6bak(self):
        self._run_downgraded_backup_recovery(False)

    @unittest.skipIf(os.geteuid() == 0, 'requires ordinary filesystem permissions')
    def test_failed_recovery_write_preserves_newer_bak_and_older_v6bak(self):
        self._run_downgraded_backup_recovery(True)

    def test_save_as_recovery_prefers_replacement_doc_and_preserves_backups(self):
        """Replacing an older format-6 rev-50 drawing with a rev-2 format-2 drawing must recover replacement rev 1."""
        with tempfile.TemporaryDirectory(prefix='ss-saveas-rec-') as root:
            root = Path(root)
            directory = root / 'drawing'
            directory.mkdir()
            source = directory / 'replaced.ldv.json'
            bak = Path(str(source) + '.bak')
            v6bak = Path(str(source) + '.v6.bak')
            prev6 = Path(str(source) + '.pre-v6.bak')

            old_prev6 = json.dumps({
                'version': 5, 'id': 'old-drawing', 'name': 'Old drawing',
                'revision': 49, 'objects': [],
            })
            old_v6 = json.dumps({
                'version': 6, 'id': 'old-drawing', 'name': 'Old drawing',
                'revision': 50,
                'objects': [{'id': 'o1', 'type': 'rectangle', 'x': 10, 'y': 10, 'w': 60, 'h': 40, 'role': 'hero'}],
            })
            prev6.write_text(old_prev6)
            v6bak.write_text(old_v6)
            time.sleep(0.01)

            # Save a distinct-ID replacement drawing at rev 1, then rev 2 through real BIN
            source.write_text(json.dumps({
                'version': 2, 'id': '7ee36811-09c0-4fec-95d4-b9779d182361',
                'name': 'Replacement drawing', 'revision': 0, 'objects': [],
            }))
            env = os.environ | {'XDG_CONFIG_HOME': str(root / 'config'),
                                'XDG_DATA_HOME': str(root / 'data')}
            with (root / 'prep_stderr').open('w+') as log:
                process = subprocess.Popen([BIN, str(source)], env=env, stdout=subprocess.DEVNULL, stderr=log)
                sock, state = find_app_socket(process.pid, time.monotonic() + 5)
                try:
                    self.assertIsNotNone(state)
                    conn = Connection(sock)
                    try:
                        r1 = conn.request(
                            method='apply', document=state['id'], generation=state['generation'],
                            expected_revision=0,
                            commands=[{'op': 'create', 'shape': {
                                'id': 'rep-r1', 'type': 'rectangle', 'x': 20, 'y': 20, 'w': 100, 'h': 50, 'label': 'Rep Rev1'}}])
                        self.assertTrue(r1['ok'], r1)
                        st = conn.request(method='state')['result']
                        self.assertEqual(st['revision'], 1)
                        self.assertTrue(conn.request(
                            method='save', document=st['id'], generation=st['generation'])['ok'])

                        obj_rev = next(o['revision'] for o in st['objects'] if o['id'] == 'rep-r1')
                        r2 = conn.request(
                            method='apply', document=st['id'], generation=st['generation'],
                            expected_revision=st['revision'],
                            commands=[{'op': 'update', 'id': 'rep-r1', 'expected_revision': obj_rev,
                                       'changes': {'label': 'Rep Rev2'}}])
                        self.assertTrue(r2['ok'], r2)
                        st = conn.request(method='state')['result']
                        self.assertEqual(st['revision'], 2)
                        self.assertTrue(conn.request(
                            method='save', document=st['id'], generation=st['generation'])['ok'])
                    finally:
                        conn.close()
                finally:
                    process.terminate()
                    try:
                        process.wait(timeout=3)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait()
                    if state:
                        (SOCKET_DIR / f'live-{state["session"]}.sock').unlink(missing_ok=True)

            self.assertTrue(bak.exists())
            self.assertEqual(json.loads(bak.read_text())['id'], '7ee36811-09c0-4fec-95d4-b9779d182361')
            self.assertEqual(json.loads(bak.read_text())['revision'], 1)
            bak_sha = sha256(bak)
            v6_sha = sha256(v6bak)
            pre_sha = sha256(prev6)
            bak_bytes = bak.read_bytes()

            source.write_text('{corrupt replacement rev 2')
            with (root / 'recover_stderr').open('w+') as log:
                process = subprocess.Popen([BIN, str(source)], env=env, stdout=subprocess.DEVNULL, stderr=log)
                state = None
                try:
                    sock, state = find_app_socket(process.pid, time.monotonic() + 5)
                    self.assertIsNotNone(state)
                    self.assertEqual(state['id'], '7ee36811-09c0-4fec-95d4-b9779d182361')
                    self.assertEqual(state['revision'], 1)
                    self.assertFalse(state['dirty'])
                    self.assertEqual(source.read_bytes(), bak_bytes)
                    self.assertEqual(sha256(bak), bak_sha)
                    self.assertEqual(sha256(v6bak), v6_sha)
                    self.assertEqual(sha256(prev6), pre_sha)
                finally:
                    if process.poll() is None:
                        os.kill(process.pid, signal.SIGKILL)
                    process.wait(timeout=3)
                    if state:
                        (SOCKET_DIR / f'live-{state["session"]}.sock').unlink(missing_ok=True)

    def test_startup_preserves_future_version_above_one_million(self):
        """Desktop startup must refuse recovery and preserve primaries across version 1000000, 1000001, and 3000000000."""
        for ver in (1000000, 1000001, 3000000000):
            with self.subTest(version=ver):
                with tempfile.TemporaryDirectory(prefix=f'ss-fut-{ver}-') as root:
                    root = Path(root)
                    source = root / 'future.ldv.json'
                    backup = Path(str(source) + '.bak')
                    backup.write_text(json.dumps({
                        'version': 5, 'id': 'future-drawing', 'name': 'Old backup',
                        'revision': 0, 'objects': [],
                    }))
                    source.write_text(json.dumps({
                        'version': ver, 'id': 'future-drawing', 'name': 'Future drawing',
                        'revision': 1, 'objects': [{'id': 'u1', 'type': 'future_table'}],
                    }))
                    src_sha = sha256(source)
                    bak_sha = sha256(backup)
                    env = os.environ | {'XDG_CONFIG_HOME': str(root / 'config'),
                                        'XDG_DATA_HOME': str(root / 'data')}
                    with (root / 'stderr').open('w+') as log:
                        process = subprocess.Popen([BIN, str(source)], env=env, stdout=subprocess.DEVNULL, stderr=log)
                        state = None
                        try:
                            sock, state = find_app_socket(process.pid, time.monotonic() + 5)
                            self.assertIsNotNone(state)
                            self.assertNotEqual(state['path'], str(source))
                            self.assertEqual(sha256(source), src_sha)
                            self.assertEqual(sha256(backup), bak_sha)
                        finally:
                            if process.poll() is None:
                                os.kill(process.pid, signal.SIGKILL)
                            process.wait(timeout=3)
                            if state:
                                (SOCKET_DIR / f'live-{state["session"]}.sock').unlink(missing_ok=True)

    def test_recovery_preserves_distinct_bak_when_v6bak_mtime_is_newer(self):
        """Even if .v6.bak has a newer timestamp and wins recovery, distinct readable .bak bytes must survive in .bak.preserved."""
        with tempfile.TemporaryDirectory(prefix='ss-rec-mtime-') as root:
            root = Path(root)
            source = root / 'replaced.ldv.json'
            bak = Path(str(source) + '.bak')
            v6bak = Path(str(source) + '.v6.bak')
            prev6 = Path(str(source) + '.pre-v6.bak')
            preserved = Path(str(source) + '.bak.preserved')

            prev6.write_text(json.dumps({
                'version': 5, 'id': 'old-drawing', 'name': 'Old drawing',
                'revision': 49, 'objects': [],
            }))
            bak.write_text(json.dumps({
                'version': 2, 'id': 'replacement-doc', 'name': 'Replacement drawing',
                'revision': 1,
                'objects': [{'id': 'r1', 'type': 'rectangle', 'x': 20, 'y': 20, 'w': 100, 'h': 50}],
            }))
            v6bak.write_text(json.dumps({
                'version': 6, 'id': 'old-drawing', 'name': 'Old drawing',
                'revision': 50,
                'objects': [{'id': 'o1', 'type': 'rectangle', 'x': 10, 'y': 10, 'w': 60, 'h': 40, 'role': 'hero'}],
            }))
            source.write_text('{corrupt primary')
            st = bak.stat()
            os.utime(v6bak, ns=(st.st_atime_ns, st.st_mtime_ns + 2_000_000_000))

            bak_sha = sha256(bak)
            v6_sha = sha256(v6bak)
            pre_sha = sha256(prev6)
            env = os.environ | {'XDG_CONFIG_HOME': str(root / 'config'),
                                'XDG_DATA_HOME': str(root / 'data')}
            with (root / 'stderr').open('w+') as log:
                process = subprocess.Popen([BIN, str(source)], env=env, stdout=subprocess.DEVNULL, stderr=log)
                state = None
                try:
                    sock, state = find_app_socket(process.pid, time.monotonic() + 5)
                    self.assertIsNotNone(state)
                    self.assertEqual(state['id'], 'old-drawing')
                    self.assertEqual(state['revision'], 50)
                    self.assertFalse(bak.exists())
                    self.assertTrue(preserved.exists())
                    self.assertEqual(sha256(preserved), bak_sha)
                    self.assertEqual(sha256(v6bak), v6_sha)
                    self.assertEqual(sha256(prev6), pre_sha)
                finally:
                    if process.poll() is None:
                        os.kill(process.pid, signal.SIGKILL)
                    process.wait(timeout=3)
                    if state:
                        (SOCKET_DIR / f'live-{state["session"]}.sock').unlink(missing_ok=True)

    def test_recovery_does_not_overwrite_valid_prev6bak_with_invalid_bak(self):
        """An invalid .bak (unknown shape) must not overwrite valid .pre-v6.bak during format-6 recovery."""
        with tempfile.TemporaryDirectory(prefix='ss-rec-invalid-bak-') as root:
            root = Path(root)
            source = root / 'original.ldv.json'
            bak = Path(str(source) + '.bak')
            v6bak = Path(str(source) + '.v6.bak')
            prev6 = Path(str(source) + '.pre-v6.bak')
            preserved = Path(str(source) + '.bak.preserved')

            prev6.write_text(json.dumps({
                'version': 5, 'id': 'original', 'name': 'Original',
                'revision': 49, 'objects': [],
            }))
            v6bak.write_text(json.dumps({
                'version': 6, 'id': 'original', 'name': 'Original',
                'revision': 50,
                'objects': [{'id': 'o1', 'type': 'rectangle', 'x': 10, 'y': 10, 'w': 60, 'h': 40, 'role': 'hero'}],
            }))
            bak.write_text(json.dumps({
                'version': 5, 'id': 'original', 'name': 'Invalid Bak',
                'revision': 51,
                'objects': [{'id': 'u1', 'type': 'unrecognized-shape'}],
            }))
            source.write_text('{corrupt primary')
            pre_sha = sha256(prev6)
            v6_sha = sha256(v6bak)
            env = os.environ | {'XDG_CONFIG_HOME': str(root / 'config'),
                                'XDG_DATA_HOME': str(root / 'data')}
            with (root / 'stderr').open('w+') as log:
                process = subprocess.Popen([BIN, str(source)], env=env, stdout=subprocess.DEVNULL, stderr=log)
                state = None
                try:
                    sock, state = find_app_socket(process.pid, time.monotonic() + 5)
                    self.assertIsNotNone(state)
                    self.assertEqual(state['id'], 'original')
                    self.assertEqual(state['revision'], 50)
                    self.assertFalse(bak.exists())
                    self.assertFalse(preserved.exists())
                    self.assertEqual(sha256(v6bak), v6_sha)
                    self.assertEqual(sha256(prev6), pre_sha)
                finally:
                    if process.poll() is None:
                        os.kill(process.pid, signal.SIGKILL)
                    process.wait(timeout=3)
                    if state:
                        (SOCKET_DIR / f'live-{state["session"]}.sock').unlink(missing_ok=True)


if __name__ == '__main__':
    unittest.main(verbosity=2)
