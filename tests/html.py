"""Native HTML compiler and real-editor lifecycle checks; private drawings only."""
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time
import unittest
from unittest.mock import patch

from integration import RunningApp, Connection
from mcp import MCP

HELPER = str(Path(os.environ.get('SIDESKETCH_HTML_HELPER', 'build/sidesketch-html')).resolve())
SOURCE = '''<!doctype html><html><head><style>
body{background:#ffffff;padding:24px;display:flex;flex-direction:column;gap:12px}
h1{font-size:28px}button{height:48px;background:#2563eb;color:#ffffff;border-radius:16px}
</style></head><body><h1 id="title">Hello native HTML</h1><p id="body">A saved editable page.</p><button id="go">Continue</button></body></html>'''


def compile_html(source, **options):
    return subprocess.run([HELPER], input=json.dumps({'source': source, 'page_id': 'test',
        'width': 360, 'dpi': 96, **options}), text=True, capture_output=True, timeout=15)


class CompilerTests(unittest.TestCase):
    def objects(self, source, **opts):
        result = compile_html(source, **opts)
        self.assertEqual(result.returncode, 0, result.stderr)
        return [o for o in json.loads(result.stdout)['objects'] if o['_html_element'] != 'body']

    def test_default_page_is_readable_on_native_dark_canvas(self):
        result = compile_html('<html><body><p id="a">Visible</p></body></html>')
        self.assertEqual(result.returncode, 0, result.stderr)
        objects = json.loads(result.stdout)['objects']
        self.assertEqual(objects[0]['fill'], '#ffffff')
        self.assertEqual(objects[1]['text_color'], '#111827')

    def test_flex_geometry_and_hidden_gaps(self):
        source = '''<html><body style="display:flex;flex-direction:row;padding:16px;gap:8px">
        <div id="a" style="width:80px;height:60px;background:#ff0000"></div>
        <div style="display:none;width:1000px"></div>
        <div id="b" style="flex:1;height:40px;background:#0000ff"></div></body></html>'''
        a, b = self.objects(source)
        self.assertEqual((a['x'], a['y'], a['w'], a['h']), (16, 16, 80, 60))
        self.assertEqual((b['x'], b['y'], b['w'], b['h']), (104, 16, 240, 40))

    def test_cascade_inheritance_whitespace_and_stable_ids(self):
        source = '''<html><head><style>#a{color:#ff0000}.item{color:#00ff00}
        p{color:#0000ff}</style></head><body style="font-size:18px">
        <p id="a" class="item"> Hello   world<br>Again ☃ </p><p id="b" style="color:#222222">Second</p>
        </body></html>'''
        a, b = self.objects(source)
        self.assertEqual(a['text_color'], '#ff0000')
        self.assertEqual(a['font_size'], 13.5)
        self.assertEqual(a['label'], 'Hello world\nAgain ☃')
        self.assertEqual(b['text_color'], '#222222')
        updated = self.objects(source.replace(' Hello', ' Changed'))
        self.assertEqual([o['id'] for o in (a, b)], [o['id'] for o in updated])

    def test_native_font_metrics_and_alignment(self):
        objects = self.objects('''<html><body style="display:flex;flex-direction:column;justify-content:center;height:200px;gap:10px">
        <p id="a" style="font-size:16px">Words that wrap over several lines at this narrow width.</p>
        <p id="b" style="font-size:16px">Last</p></body></html>''', width=160)
        a, b = objects
        self.assertGreater(a['h'], b['h'])
        self.assertEqual(b['y'], a['y'] + a['h'] + 10)
        self.assertAlmostEqual(a['y'], (200 - a['h'] - b['h'] - 10) / 2)

    def test_unsupported_and_malformed_are_rejected(self):
        for source in ('<html><body style="display:grid"></body></html>',
                       '<html><body style="font-family:SideSketchDefinitelyMissing"></body></html>',
                       '<html><head><style>.unused{filter:blur(1px)}</style></head><body></body></html>',
                       '<html><body><script>alert(1)</script></body></html>',
                       '<html><body><img src="https://example.invalid/a.png"></body></html>',
                       '<html><body><p id="a">A</p><p id="a">B</p></body></html>',
                       '<html><body><p style="height:1px">Text</p></body></html>',
                       '<html><body><div style="width:400px">Too wide</div></body></html>',
                       '<html><body><p>Hello <span>mixed</span></p></body></html>',
                       '<!DOCTYPE html SYSTEM "file:///etc/passwd"><html><body></body></html>'):
            with self.subTest(source=source):
                result = compile_html(source)
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(result.stdout, '')
                self.assertIn('native-1 line', result.stderr)
                self.assertNotIn('CRITICAL', result.stderr)

    def test_flex_defaults_to_row_and_block_text_stays_top(self):
        objects = self.objects('<html><body style="display:flex;gap:8px"><div style="width:80px;height:40px;background:#ff0000"></div><p style="flex:1;height:60px;background:#ffffff">Text</p></body></html>')
        self.assertEqual(objects[1]['x'], 88)
        self.assertEqual(objects[1]['valign'], 'top')

    def test_logical_css_text_sizes_across_font_dpi(self):
        source = '<html><head><style>body{padding:8px}#page{font-size:24px}</style></head><body id="page"><p id="a">Same wrap across DPI.</p></body></html>'
        normal = self.objects(source, width=240, dpi=96)[0]
        scaled = self.objects(source, width=240, dpi=144)[0]
        self.assertEqual(normal['font_size'], 18)
        self.assertEqual(scaled['font_size'], 12)
        self.assertAlmostEqual(normal['h'], scaled['h'], delta=2)
        self.assertEqual(normal['w'], scaled['w'])

    def test_source_dom_and_depth_bounds(self):
        for source in ('x' * 65537,
                       '<html><body>' + '<div>' * 40 + '</div>' * 40 + '</body></html>',
                       '<html><body>' + '<p>A</p>' * 1100 + '</body></html>'):
            result = compile_html(source)
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(result.stdout, '')


class EditorTests(unittest.TestCase):
    def setUp(self):
        self.app = RunningApp()
        self.app.connection.socket.settimeout(20)

    def tearDown(self):
        self.app.close()

    def ref(self):
        s = self.app.state()
        return {k: s[k] for k in ('session', 'generation', 'revision')} | {'document': s['id']}

    def call(self, tool, **args):
        return self.app.connection.request(method='agent', tool=tool, arguments={'canvas': self.ref(), **args})

    def create(self, **args):
        reply = self.call('compose_html', html=SOURCE, x=100, y=80, width=360, **args)
        self.assertTrue(reply['ok'], reply)
        return reply['result']['html_page']['id']

    def test_source_persistence_pause_resume_and_detach(self):
        page = self.create()
        state = self.app.state()
        self.assertEqual(state['version'], 3)
        self.assertNotIn('source', state['html_pages'][page])
        read = self.call('inspect_html', page_id=page)['result']['html_page']
        self.assertEqual(read['source'], SOURCE)
        target = next(k for k, v in read['members'].items() if v == '#go')
        revision = next(o['revision'] for o in self.app.state()['objects'] if o['id'] == target)
        result = self.app.apply([{'op': 'move', 'id': target, 'dx': 20, 'expected_revision': revision}])
        self.assertTrue(result['ok'], result)
        self.assertTrue(self.app.state()['html_pages'][page]['paused'])
        before = self.app.state()
        rejected = self.call('compose_html', page_id=page, html=SOURCE.replace('Continue', 'Next'))
        self.assertFalse(rejected['ok']);self.assertEqual(rejected['code'], 'CONFLICT')
        self.assertEqual(before, self.app.state())
        self.assertEqual(self.app.cli('save', '--compact').returncode, 0)
        saved = Path(self.app.state()['path'])
        data = json.loads(saved.read_text())
        self.assertEqual(data['html_pages'][page]['source'], SOURCE)
        with tempfile.TemporaryDirectory() as root:
            copy_path = Path(root) / 'drawing.ldv.json';copy_path.write_bytes(saved.read_bytes())
            self.app.close();self.app = RunningApp(drawing=copy_path)
            self.assertTrue(self.app.state()['html_pages'][page]['paused'])
            reply = self.call('compose_html', page_id=page, html=SOURCE.replace('Continue', 'Next'), resume=True)
            self.assertTrue(reply['ok'], reply)
            self.assertFalse(self.app.state()['html_pages'][page]['paused'])
            self.assertTrue(any(o['label'] == 'Next' for o in self.app.state()['objects']))
            self.assertEqual(self.app.cli('undo', '--compact').returncode, 0)
            self.assertTrue(self.app.state()['html_pages'][page]['paused'])
            geometry = [{k: v for k, v in o.items() if k != 'revision'} for o in self.app.state()['objects']]
            detached = self.call('detach_html', page_id=page);self.assertTrue(detached['ok'], detached)
            self.assertNotIn('html_pages', self.app.state())
            self.assertEqual(geometry, [{k: v for k, v in o.items() if k != 'revision'} for o in self.app.state()['objects']])

    def test_dry_run_noop_unrelated_edits_and_invalid_source(self):
        before = self.app.state()
        self.create(dry_run=True)
        self.assertEqual(before, self.app.state())
        page = self.create();before = self.app.state()
        noop = self.call('compose_html', page_id=page, html=SOURCE)
        self.assertTrue(noop['ok']);self.assertFalse(noop['result']['changed'])
        self.assertEqual(before, self.app.state())
        self.assertTrue(self.app.apply([{'op': 'create', 'shape': {'id': 'note', 'type': 'text', 'label': 'Manual note', 'x': 1000}}])['ok'])
        self.assertFalse(self.app.state()['html_pages'][page]['paused'])
        before = self.app.state()
        bad = self.call('compose_html', page_id=page, html='<html><body style="display:grid"></body></html>')
        self.assertFalse(bad['ok']);self.assertEqual(before, self.app.state())
        changed = self.call('compose_html', page_id=page, html=SOURCE.replace('Continue', 'Next'))
        self.assertTrue(changed['ok'], changed)
        self.assertTrue(any(o['id'] == 'note' for o in self.app.state()['objects']))

    def test_mcp_cli_scopes_and_exports(self):
        client = MCP(self.app.env)
        try:
            reply = client.data('compose_html', canvas=self.ref(), html=SOURCE, x=0, y=0, width=360)
            page = reply['html_page']['id']
            source = client.data('inspect_html', canvas=self.ref(), page_id=page)['html_page']
            self.assertEqual(source['source'], SOURCE)
            view = client.data('inspect_canvas', canvas=self.ref(), scope={'kind': 'html_page', 'id': page}, limit=200, include_image=True)
            self.assertEqual(len(view['objects']), source['object_count'])
            self.assertFalse(view['warnings'], view['warnings'])
            for fmt in ('svg', 'png', 'text'):
                out = self.app.root / ('export.' + fmt)
                result = self.app.cli('export', '--format', fmt, '--output', str(out))
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertGreater(out.stat().st_size, 100)
            args = json.dumps({'canvas': self.ref(), 'page_id': page})
            result = subprocess.run(
                [self.app.binary, 'bridge', 'inspect-html'], input=args, text=True, capture_output=True, env=self.app.env, timeout=15)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(json.loads(result.stdout)['html_page']['source'], SOURCE)
        finally:
            client.close()


class AsyncTests(unittest.TestCase):
    def run_pending(self, action):
        with tempfile.TemporaryDirectory(prefix='ss-html-cancel-') as root:
            root = Path(root);ready = root / 'ready';helper = root / 'helper'
            helper.write_text('#!/usr/bin/env python3\nimport os,sys,time\nfrom pathlib import Path\nsys.stdin.buffer.read()\nPath(' + repr(str(ready)) + ').write_text(str(os.getpid()))\ntime.sleep(30)\n')
            helper.chmod(0o700)
            with patch.dict(os.environ, {'SIDESKETCH_HTML_HELPER': str(helper)}):
                app = RunningApp()
            try:
                state = app.state();ref = {k: state[k] for k in ('session', 'generation', 'revision')} | {'document': state['id']}
                request = {'id': 'pending', 'method': 'agent', 'tool': 'compose_html', 'arguments': {'canvas': ref, 'html': SOURCE, 'x': 0, 'y': 0, 'width': 360}}
                app.connection.file.write((json.dumps(request) + '\n').encode());app.connection.file.flush()
                deadline = time.monotonic() + 5
                while not ready.exists():
                    self.assertLess(time.monotonic(), deadline);time.sleep(.01)
                pid = int(ready.read_text())
                other = Connection(app.path)
                try:
                    start = time.monotonic();current = other.request(method='state', compact=True)
                    self.assertTrue(current['ok']);self.assertLess(time.monotonic() - start, .5)
                    if action == 'edit':
                        changed = other.request(method='apply', document=state['id'], generation=state['generation'], compact=True,
                            commands=[{'op': 'create', 'shape': {'id': 'manual', 'type': 'rectangle'}}])
                        self.assertTrue(changed['ok'], changed)
                        app.connection.socket.settimeout(15);reply = app.connection.read()
                        self.assertFalse(reply['ok']);self.assertEqual(reply['code'], 'CONFLICT')
                    elif action == 'disconnect':
                        app.connection.close()
                    elif action == 'close':
                        app.close()
                    else:
                        app.connection.socket.settimeout(15);reply = app.connection.read()
                        self.assertFalse(reply['ok']);self.assertIn('10 seconds', reply['error'])
                    deadline = time.monotonic() + 3
                    while Path(f'/proc/{pid}').exists():
                        self.assertLess(time.monotonic(), deadline, 'Compiler process survived cancellation');time.sleep(.01)
                    if action != 'close':
                        self.assertNotIn('html_pages', other.request(method='state', compact=True)['result'])
                finally:
                    other.close()
            finally:
                app.close()

    def test_edit_during_compile_is_responsive_and_conflicts(self):
        self.run_pending('edit')

    def test_disconnect_cancels_and_reaps(self):
        self.run_pending('disconnect')

    def test_shutdown_cancels_and_reaps(self):
        self.run_pending('close')

    def test_timeout_cancels_and_reaps(self):
        self.run_pending('timeout')


if __name__ == '__main__':
    unittest.main(verbosity=2)
