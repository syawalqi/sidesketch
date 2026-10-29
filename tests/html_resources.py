"""Matched HTML/native RAM study. Private data, exact final counts, no installs.

make all build/test-html-resource build/test-html-resource20k
python3 tests/html_resources.py DRAWING --output build/html-study.json --resume
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import signal
import statistics
import subprocess
import sys
import tempfile
import time

from integration import RunningApp
from mcp import MCP
from process_memory import ProcessMemory
from stress import make_fixture, read_all, resident, write_json
from window import size_test_window

SOURCE = Path(__file__).with_name('fixtures') / 'html' / 'larger-page.html'
PAGE = 'resource-page'
ORIGIN = (-1408, 0)


def compiler(source):
    result = subprocess.run(['build/sidesketch-html'], input=json.dumps({
        'source': source, 'page_id': PAGE, 'profile':'native-2', 'width': 1280, 'x': ORIGIN[0], 'y': ORIGIN[1], 'dpi': 96}),
        text=True, capture_output=True, check=True, timeout=15)
    return json.loads(result.stdout)['objects']


def ref(app):
    s = app.connection.request(method='state', compact=True)['result']
    return {'session': s['session'], 'document': s['id'], 'generation': s['generation'], 'revision': s['revision']}


def current_bound(pid):
    values = resident(pid)
    hwm = next(int(line.split()[1]) * 1024 for line in Path(f'/proc/{pid}/status').read_text().splitlines() if line.startswith('VmHWM:'))
    return max(values['Rss'], hwm)


def worker(args):
    record = {'status': 'running', 'variant': args.variant, 'cycles': [], 'latency_ms': []}
    source = SOURCE.read_text()
    shapes = compiler(source)
    if args.variant == 'plain':
        for shape in shapes:
            if shape['type']=='vector':shape['type']='rectangle'
            for key in ('vector','fill_gradient','icon_color','corner_radius','stroke_opacity'):shape.pop(key,None)
    target = next(o['id'] for o in shapes if o['_html_element'] == '#primary')
    app, client, monitor = None, None, None
    captured = []

    def observe(current):
        nonlocal monitor
        captured.append(current)
        if monitor is None:
            monitor = ProcessMemory(current.process.pid, interval=.01)
        else:
            monitor.add(current.process.pid)
        current.memory_monitor = monitor

    def start(drawing):
        nonlocal app, client
        app = RunningApp(drawing=drawing, binary=args.binary, observe_start=observe, startup_timeout=30)
        app.connection.socket.settimeout(20)
        client = MCP(app.env, observe_start=lambda c: monitor.add(c.process.pid))
        time.sleep(.4)

    def view(zoom, x, y):
        r = ref(app)
        reply = app.connection.request(method='viewport', compact=True, document=r['document'], generation=r['generation'], zoom=zoom, x=x, y=y)
        assert reply['ok'], reply
        assert abs(reply['result']['zoom'] - zoom) < 1e-9

    def native(commands):
        r = ref(app)
        reply = app.connection.request(method='apply', compact=True, document=r['document'], generation=r['generation'], commands=commands)
        assert reply['ok'], reply
        return reply['result']

    def compose(html):
        before = current_bound(app.process.pid) + current_bound(client.process.pid)
        reply = client.data('compose_html', canvas=ref(app), page_id=PAGE, x=ORIGIN[0], y=ORIGIN[1], width=1280, html=html)
        stats = reply.get('compiler', {})
        if stats.get('launched'):
            bound = max(before, current_bound(app.process.pid) + current_bound(client.process.pid)) + stats['peak_rss_bytes']
            record['compiler_overlap_bound_bytes'] = max(record.get('compiler_overlap_bound_bytes', 0), bound)
            record['compiler_reported_peak_bytes'] = max(record.get('compiler_reported_peak_bytes', 0), stats['peak_rss_bytes'])
        return reply

    try:
        start(args.drawing)
        base = app.initial['object_count']
        total = base + len(shapes)
        record.update(base_objects=base, generated_objects=len(shapes), expected_objects=total)
        os.kill(app.process.pid, signal.SIGUSR2)
        # RunningApp initially sizes to 1100px. On Wayland that compositor
        # request overrides gtk_window_resize until explicitly resized again.
        for _ in range(6):
            size_test_window(app.process.pid, width=764)
            time.sleep(.05)
        time.sleep(.2)
        view(1, *ORIGIN)
        size = app.connection.request(method='state', compact=True)['result']
        record['windows'] = [{'mode': 'half', 'width': round(size['viewport']['width'] * size['zoom']), 'height': round(size['viewport']['height'] * size['zoom'])}]
        assert 700 <= record['windows'][-1]['width'] <= 900, record['windows']
        monitor.phase = 'create'
        if args.variant == 'html':
            compose(source)
        else:
            native([{'op': 'create', 'shape': {k: v for k, v in o.items() if not k.startswith('_')}} for o in shapes])
        state, objects = read_all(app, total)
        record['loaded_count'] = len(objects)
        revision = next(o['revision'] for o in objects if o['id'] == target)
        snapshots = []
        last_source = source
        for cycle in range(args.cycles):
            monitor.phase = f'cycle-{cycle + 1}'
            if cycle == args.cycles // 2:
                os.kill(app.process.pid, signal.SIGUSR1)
                time.sleep(.4)
                size = app.connection.request(method='state', compact=True)['result']
                record['windows'].append({'mode': 'full', 'width': round(size['viewport']['width'] * size['zoom']), 'height': round(size['viewport']['height'] * size['zoom'])})
                assert record['windows'][-1]['width'] >= 1200 and record['windows'][-1]['height'] >= 750, record['windows']
            label = f'Open {cycle:02}'
            last_source = source.replace('Open project', label, 1)
            started = time.monotonic()
            if args.variant == 'html':
                compose(last_source)
            else:
                result = native([{'op': 'update', 'id': target, 'expected_revision': revision, 'changes': {'label': label}}])
                revision = next(o['revision'] for o in result['revisions'] if o['id'] == target)
            record['latency_ms'].append((time.monotonic() - started) * 1000)
            for zoom in (.1, .25, 1, .6):
                x, y = ORIGIN if cycle % 2 == 0 or not base else (10291, 7372)
                view(zoom, x, y)
                time.sleep(.01)
            if cycle % 3 == 0:
                for action in ('undo', 'redo'):
                    reply = app.cli(action, '--compact');assert reply.returncode == 0, reply.stderr
                _, objects = read_all(app, total)
                revision = next(o['revision'] for o in objects if o['id'] == target)
            if cycle in (4, 9, args.cycles - 1):
                for fmt in ('svg', 'png', 'text'):
                    reply = app.cli('export', '--format', fmt, '--output', str(app.root / ('export.' + fmt)))
                    assert reply.returncode == 0, reply.stderr
                reply = app.cli('render');assert reply.returncode == 0, reply.stderr
                reply = app.cli('state');assert reply.returncode == 0, reply.stderr
                assert len(json.loads(reply.stdout)['objects']) == total
                assert app.cli('save', '--compact').returncode == 0
            if cycle in (0, 5, 11, args.cycles - 1):
                time.sleep(1.2)
                snapshots.append({'cycle': cycle + 1, 'memory': resident(app.process.pid)})
            record['cycles'].append(cycle + 1)
        record['settled_samples'] = snapshots
        assert app.cli('save', '--compact').returncode == 0
        state, objects = read_all(app, total)
        saved = Path(state['path']).read_bytes()
        doc = json.loads(saved)
        assert len(doc['objects']) == total
        if args.variant == 'html':
            assert doc['html_pages'][PAGE]['source'] == last_source
            assert not doc['html_pages'][PAGE]['paused']
        args.output.with_suffix('.saved.ldv.json').write_bytes(saved)
        record['saved_count'] = total
        with tempfile.TemporaryDirectory(prefix='ss-html-reopen-') as root:
            path = Path(root) / 'saved.ldv.json';path.write_bytes(saved)
            # Measure release in the SAME process that performed all imports.
            if args.variant == 'html':
                recovered = client.data('inspect_html', canvas=ref(app), page_id=PAGE)['html_page']
                assert recovered['source'] == last_source
                client.data('detach_html', canvas=ref(app), page_id=PAGE)
            revision = next(o['revision'] for o in objects if o['id'] == target)
            monitor.phase = 'detach-and-evict'
            for _ in range(101):
                result = native([{'op': 'move', 'id': target, 'expected_revision': revision, 'dx': .01}])
                revision = next(o['revision'] for o in result['revisions'] if o['id'] == target)
            assert app.cli('save', '--compact').returncode == 0
            assert app.cli('state').returncode == 0
            time.sleep(1.5)
            record['released_memory'] = resident(app.process.pid)
            record['release_in_original_process'] = True
            history = app.connection.request(method='history')['result']
            assert all('html_changes' not in h for h in history)
            assert 'html_pages' not in app.connection.request(method='state', compact=True)['result']
            if args.release_features:
                _,live=read_all(app,total)
                revisions={o['id']:o['revision'] for o in live}
                native([{'op':'delete','id':o['id'],'expected_revision':revisions[o['id']]} for o in shapes])
                remaining, base_objects=read_all(app,base)
                anchor=base_objects[0]
                for _ in range(101):
                    result=native([{'op':'move','id':anchor['id'],'expected_revision':anchor['revision'],'dx':.01}])
                    anchor['revision']=next(o['revision'] for o in result['revisions'] if o['id']==anchor['id'])
                app.cli('state');time.sleep(1.5)
                record['features_removed_memory']=resident(app.process.pid)
                state=app.connection.request(method='state',compact=True)['result']
                assert state['object_count']==base and state['version']<=2
                history=app.connection.request(method='history')['result']
                assert all('html_changes' not in h for h in history)
                record['remaining_feature_objects']=0
            client.close();client = None;app.close();app = None
            monitor.phase = 'reopen'
            start(path)
            state, reopened = read_all(app, total)
            assert {o['id']: o for o in reopened} == {o['id']: o for o in doc['objects']}
            record['reopened_count'] = len(reopened)
            if args.variant == 'html':
                recovered = client.data('inspect_html', canvas=ref(app), page_id=PAGE)['html_page']
                assert recovered['source'] == last_source
        record['status'] = 'complete'
    except Exception as error:
        import traceback
        record.update(status='error', error=str(error), traceback=traceback.format_exc())
    finally:
        if client:
            client.close()
        for current in reversed(captured):
            current.close()
        if monitor:
            record['process_tree'] = monitor.close()
            record['conservative_peak_bytes'] = max(record['process_tree']['conservative_peak_bytes'], record.get('compiler_overlap_bound_bytes', 0))
        write_json(args.output, record)
        print(record['status'], flush=True)


def idle_comparison(baseline):
    rows = {'before': [], 'after': []}
    for run in range(3):
        order = ('before', 'after') if run % 2 == 0 else ('after', 'before')
        for tag in order:
            binary = baseline if tag == 'before' else 'build/sidesketch'
            app = RunningApp(binary=binary)
            monitor = ProcessMemory(app.process.pid)
            try:
                time.sleep(1.2)
                assert app.initial['object_count'] == 0
                samples = []
                for _ in range(3):
                    samples.append(resident(app.process.pid));time.sleep(.1)
                rows[tag].append({'memory': {k: statistics.median(s[k] for s in samples) for k in samples[0]},
                                  'process_tree': monitor.close()})
            finally:
                app.close()
    delta = {k: statistics.median(j['memory'][k] for j in rows['after']) - statistics.median(j['memory'][k] for j in rows['before']) for k in ('Rss', 'Pss')}
    return {'runs': rows, 'delta_bytes': delta, 'within_1MiB': all(v <= 1048576 for v in delta.values())}


def study(args):
    original = args.drawing.read_bytes()
    source = json.loads(original)
    root = args.output.parent / (args.output.stem + '-artifacts');root.mkdir(parents=True, exist_ok=True)
    generated = len(compiler(SOURCE.read_text()))
    config = {'html_source_sha256':hashlib.sha256(SOURCE.read_bytes()).hexdigest(),'release_features':args.release_features,'variants':args.variants,'source_sha256': hashlib.sha256(original).hexdigest(), 'runs': args.runs, 'cycles': args.cycles,
              'binaries': {f: hashlib.sha256(Path(f).read_bytes()).hexdigest() for f in ('build/test-html-resource', 'build/test-html-resource20k', 'build/sidesketch-html')}}
    report = {'config': config, 'jobs': []}
    if args.resume and args.output.exists():
        report = json.loads(args.output.read_text());assert report['config'] == config, 'Resume binaries or workload differ'
    if 'idle' not in report and Path(args.baseline_binary).exists():
        print('Start native-only idle comparison', flush=True)
        report['idle'] = idle_comparison(args.baseline_binary)
        report['baseline_binary_sha256'] = hashlib.sha256(Path(args.baseline_binary).read_bytes()).hexdigest()
        write_json(args.output, report)
    cases = [('fresh', 0), ('real', len(source['objects'])), ('10000', 10000 - generated), ('20000', 20000 - generated)]
    for case, base_count in cases:
        if args.cases and case not in args.cases:
            continue
        fixture = root / (case + '.ldv.json')
        base = make_fixture(source, base_count, 'distributed') if base_count else {**source, 'objects': []}
        base.pop('html_pages', None);base['version'] = 2
        fixture.write_text(json.dumps(base, ensure_ascii=False, separators=(',', ':')))
        binary = 'build/test-html-resource20k' if case == '20000' else 'build/test-html-resource'
        for run in range(args.runs):
            for variant in args.variants:
                key = f'{case}-{run}-{variant}'
                if any(j['key'] == key for j in report['jobs']):
                    continue
                out = root / (key + '.json');print('Start ' + key, flush=True)
                with out.with_suffix('.log').open('w') as log:
                    process = subprocess.Popen([sys.executable, __file__, str(fixture), '--worker', '--variant', variant,
                        '--binary', binary, '--cycles', str(args.cycles), '--source',str(SOURCE),*(['--release-features'] if args.release_features else []),'--output', str(out)], stdout=log, stderr=subprocess.STDOUT, start_new_session=True)
                    try:
                        code = process.wait(timeout=240)
                    except subprocess.TimeoutExpired:
                        os.killpg(process.pid, signal.SIGTERM)
                        try:process.wait(timeout=3)
                        except subprocess.TimeoutExpired:os.killpg(process.pid, signal.SIGKILL);process.wait()
                        code = -1
                data = json.loads(out.read_text()) if out.exists() else {'status': 'error', 'error': 'Worker produced no result'}
                report['jobs'].append({'key': key, 'case': case, 'run': run, 'variant': variant, 'returncode': code, 'data': data})
                report['source_unchanged'] = args.drawing.read_bytes() == original
                assert report['source_unchanged']
                write_json(args.output, report);print('Finish ' + key + ': ' + data['status'], flush=True)
                if data['status'] != 'complete':
                    raise RuntimeError(data)
    rows = []
    for case, _ in cases:
        variants = {v: [j['data'] for j in report['jobs'] if j['case'] == case and j['variant'] == v] for v in ('native', 'html')}
        if not all(variants.values()):continue
        row = {'case': case}
        for variant, jobs in variants.items():
            row[variant] = {'peak_bound_bytes': max(j['conservative_peak_bytes'] for j in jobs),
                'observed_peak_rss_bytes': max(j['process_tree']['peak']['rss_bytes'] for j in jobs),
                'released_rss_median': statistics.median(j['released_memory']['Rss'] for j in jobs),
                'released_pss_median': statistics.median(j['released_memory']['Pss'] for j in jobs),
                'update_p95_ms': statistics.median(sorted(j['latency_ms'])[(len(j['latency_ms']) * 95 - 1) // 100] for j in jobs)}
        row['released_delta_bytes'] = {key: row['html'][key] - row['native'][key] for key in ('released_rss_median', 'released_pss_median')}
        row['released_2MiB'] = all(v <= 2 * 1048576 for v in row['released_delta_bytes'].values())
        rows.append(row)
    report['summary'] = rows
    write_json(args.output, report)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('drawing', type=Path)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--runs', type=int, default=3)
    parser.add_argument('--cycles', type=int, default=20)
    parser.add_argument('--resume', action='store_true')
    parser.add_argument('--cases', nargs='+')
    parser.add_argument('--baseline-binary', default='build/sidesketch-before-html')
    parser.add_argument('--worker', action='store_true')
    parser.add_argument('--source',type=Path,default=SOURCE)
    parser.add_argument('--release-features',action='store_true')
    parser.add_argument('--variants',nargs='+',default=['native','html'])
    parser.add_argument('--variant', choices=('native', 'html','plain'))
    parser.add_argument('--binary', default='build/test-html-resource')
    args = parser.parse_args()
    SOURCE=args.source
    worker(args) if args.worker else study(args)
