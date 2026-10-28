"""Real-document capacity study. All editor files/configuration are private copies.

Build the regular and explicitly experimental targets, then run:
  python3 tests/stress.py DRAWING --output build/stress-study.json --resume
Results retain failed budgets, partial native stages, timeouts and retries.
"""
import argparse
import copy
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
import traceback



def write_json(path, value):
    temporary = path.with_name(path.name + '.tmp')
    temporary.write_text(json.dumps(value, indent=2) + '\n')
    temporary.replace(path)


def digest(value):
    return hashlib.sha256(json.dumps(value, ensure_ascii=False, sort_keys=True,
                                     separators=(',', ':')).encode()).hexdigest()


def identity(objects):
    return digest([(o['id'], o.get('parent', ''), o.get('from', ''),
                    o.get('to', ''), o.get('label', '')) for o in objects])


def percentile(values):
    return sorted(values)[max(0, (len(values) * 95 - 1) // 100)] if values else None


def validate(objects):
    ids = {o['id'] for o in objects}
    assert len(ids) == len(objects), 'Duplicate IDs'
    for obj in objects:
        assert all(len(obj.get(k, '').encode()) <= 128 for k in ('id', 'parent', 'from', 'to'))
        for key in ('from', 'to'):
            assert not obj.get(key) or obj[key] in ids
        for key in ('x', 'y', 'w', 'h'):
            assert abs(obj.get(key, 0)) <= 1000000
        for x, y in obj.get('points', []):
            assert abs(x) <= 1000000 and abs(y) <= 1000000


def make_fixture(base, count, layout):
    """Clone intact geometry/styles, closing reference dependencies in partial copies."""
    source = base['objects']
    assert source, 'Capacity fixtures require a non-empty source drawing'
    by_id = {obj['id']: obj for obj in source}
    xs = [x for o in source for x in (o.get('x', 0), o.get('x', 0) + o.get('w', 0))]
    xs += [x for o in source for x, _ in o.get('points', [])]
    width = max(xs) - min(xs)
    result = []
    generation = 0
    while len(result) < count:
        remaining = min(len(source), count - len(result))
        selected = set()
        for obj in source:
            pending, closure = [obj['id']], set()
            while pending:
                id = pending.pop()
                if id in closure or id in selected:
                    continue
                closure.add(id)
                pending.extend(by_id[id][k] for k in ('from', 'to') if by_id[id].get(k))
            if len(selected | closure) <= remaining:
                selected.update(closure)
            if len(selected) == remaining:
                break
        assert len(selected) == remaining, 'Cannot construct a closed partial copy'
        prefix = f's{generation}/'
        dx = generation * (width + 100) if layout == 'distributed' else 0
        for original in source:
            if original['id'] not in selected:
                continue
            obj = copy.deepcopy(original)
            for key in ('id', 'parent', 'from', 'to'):
                if obj.get(key):
                    obj[key] = prefix + obj[key]
            obj['x'] = obj.get('x', 0) + dx
            obj['points'] = [[x + dx, y] for x, y in obj.get('points', [])]
            result.append(obj)
        generation += 1
    validate(result)
    fixture = copy.deepcopy({k: v for k, v in base.items() if k != 'objects'})
    fixture.update(id=f'stress-{count}-{layout}', name=f'Stress {count} {layout}',
                   objects=result)
    return fixture


def read_all(app, expected):
    meta = app.connection.request(method='state', compact=True)['result']
    objects, offset = [], 0
    while offset >= 0:
        reply = app.connection.request(method='state', document=meta['id'],
            generation=meta['generation'], expected_document_revision=meta['revision'],
            offset=offset, limit=500)
        assert reply['ok'], reply
        page = reply['result']
        assert page['object_count'] == expected
        objects.extend(page['objects'])
        offset = page['next_offset']
    assert len(objects) == len({o['id'] for o in objects}) == expected
    validate(objects)
    return meta, objects


def resident(pid):
    values = {}
    for line in Path(f'/proc/{pid}/smaps_rollup').read_text().splitlines():
        key, _, value = line.partition(':')
        if key in ('Rss', 'Pss', 'Swap', 'SwapPss'):
            values[key] = int(value.split()[0]) * 1024
    return values


def heavy_worker(args):
    from integration import RunningApp
    from process_memory import ProcessMemory
    original = args.drawing.read_bytes()
    expected = json.loads(original)
    count = len(expected['objects'])
    signature = identity(expected['objects'])
    record = {'count': count, 'cycles': [], 'status': 'running'}
    app, monitor = None, None
    captured = []

    def observe(current):
        nonlocal monitor
        captured.append(current)
        if monitor is None:
            monitor = ProcessMemory(current.process.pid)
        else:
            monitor.add(current.process.pid)
        current.memory_monitor = monitor

    def persist():
        write_json(args.output, record)

    try:
        start = time.monotonic()
        app = RunningApp(drawing=args.drawing, binary=args.binary,
                         observe_start=observe, startup_timeout=30)
        app.connection.socket.settimeout(15)
        record['startup_bridge_ready_ms'] = (time.monotonic() - start) * 1000
        assert app.initial['object_count'] == count
        caps = app.connection.request(method='capabilities')['result']
        record['capabilities'] = caps
        assert caps['max_objects'] == args.expected_limit
        state, objects = read_all(app, count)
        assert identity(objects) == signature
        record['loaded_count'] = record['paginated_count'] = len(objects)
        target = next(o['id'] for o in objects if o['type'] == 'text')
        times = {key: [] for key in ('edit', 'undo', 'redo', 'render', 'export', 'full_state', 'save')}

        def cli(kind, *parts):
            started = time.monotonic()
            result = app.cli(*parts)
            times[kind].append((time.monotonic() - started) * 1000)
            return result

        preview_paths = set()
        for cycle in range(args.cycles):
            monitor.phase = f'cycle-{cycle + 1}'
            phase = {'number': cycle + 1}
            record['cycles'].append(phase)
            for i in range(24):
                reply = app.connection.request(method='viewport', compact=True,
                    document=state['id'], generation=state['generation'],
                    zoom=(.1, .2, .24, .25, .45, 1, 1.8, .6)[i % 8],
                    x=10291 + i * 5, y=7372 + i * 2)
                assert reply['ok'], reply
                time.sleep(.025)
            _, objects = read_all(app, count)
            revision = next(o['revision'] for o in objects if o['id'] == target)
            for _ in range(6):
                start = time.monotonic()
                reply = app.connection.request(method='apply', compact=True,
                    document=state['id'], generation=state['generation'],
                    commands=[{'op': 'move', 'id': target, 'dx': 1,
                               'expected_revision': revision}])
                times['edit'].append((time.monotonic() - start) * 1000)
                assert reply['ok'], reply
                revision = next(o['revision'] for o in reply['result']['revisions'] if o['id'] == target)
            for action in ('undo', 'redo'):
                for _ in range(6):
                    reply = cli(action, action, '--compact')
                    assert reply.returncode == 0, reply.stderr
            deadline = time.monotonic() + 15
            while True:
                current = app.connection.request(method='state', compact=True)['result']
                if not current['dirty']:
                    break
                assert time.monotonic() < deadline, 'Autosave did not finish'
                time.sleep(.05)
            phase['autosave_finished'] = True
            for _ in range(2):
                reply = cli('render', 'render')
                assert reply.returncode == 0, reply.stderr
                image = json.loads(reply.stdout)['result']
                assert image['width'] * image['height'] <= 1000000
                preview_paths.add(image['path'])
            for format in ('svg', 'png', 'text'):
                path = app.root / f'export.{format}'
                reply = cli('export', 'export', '--format', format, '--output', str(path))
                assert reply.returncode == 0, reply.stderr
                phase.setdefault('export_bytes', {})[format] = path.stat().st_size
            reply = cli('save', 'save', '--compact')
            assert reply.returncode == 0, reply.stderr
            saved = (app.root / 'workload.ldv.json').read_bytes()
            saved_doc = json.loads(saved)
            assert len(saved_doc['objects']) == count and identity(saved_doc['objects']) == signature
            record['saved_count'] = count
            compact = app.cli('state', '--compact')
            assert compact.returncode == 0, compact.stderr
            # Saved canonical object bytes are exactly those used in state replies.
            body = saved[saved.index(b',"objects":[') + len(b',"objects":'): -1]
            predicted = len(compact.stdout.rstrip().encode()) + len(body) - 2
            predicted += len('{"id":"cli","ok":true,"result":}') + 1
            reply = cli('full_state', 'state')
            phase['full_state'] = {'returncode': reply.returncode,
                                   'predicted_envelope_bytes': predicted}
            if reply.returncode:
                phase['full_state']['stderr'] = reply.stderr
                assert predicted > 8 * 1024 * 1024, 'Unexpected full-state failure: ' + reply.stderr
                phase['full_state']['queue_limit_hit'] = True
            else:
                whole = json.loads(reply.stdout)
                assert len(whole['objects']) == count
                assert identity(whole['objects']) == signature
                phase['full_state']['count'] = count
            _, objects = read_all(app, count)
            assert identity(objects) == signature
            # Allow refinement, save completion and the real quiet-time cleanup.
            time.sleep(1.5)
            phase['settled_memory'] = resident(app.process.pid)
            persist()
        base = record['cycles'][0]['settled_memory']
        last = record['cycles'][-1]['settled_memory']
        record['retained_bytes'] = {key: last[key] + last[swap] - base[key] - base[swap]
                                   for key, swap in [('Rss', 'Swap'), ('Pss', 'SwapPss')]}
        assert len(preview_paths) == 1, 'Preview files accumulated'
        record['latency_ms'] = {k: {'p95': percentile(v), 'max': max(v)} for k, v in times.items()}
        with tempfile.TemporaryDirectory(prefix='ss-stress-reopen-') as tmp:
            copy_path = Path(tmp) / 'saved.ldv.json'
            copy_path.write_bytes(saved)
            app.close();app = None
            assert all(not Path(p).exists() for p in preview_paths)
            monitor.phase = 'reopen'
            app = RunningApp(drawing=copy_path, binary=args.binary, observe_start=observe, startup_timeout=30)
            app.connection.socket.settimeout(15)
            _, objects = read_all(app, count)
            assert identity(objects) == signature
            expected_objects = {o['id']: o for o in saved_doc['objects']}
            assert {o['id']: o for o in objects} == expected_objects, 'Reopened object data changed'
            record['reopened_count'] = len(objects)
        record['status'] = 'complete'
    except Exception as error:
        record.update(status='error', error=str(error), traceback=traceback.format_exc())
    finally:
        for current in reversed(captured):
            try:
                current.close()
            except Exception as error:
                record.setdefault('cleanup_errors', []).append(str(error))
        if monitor:
            record['process_tree'] = monitor.close()
        assert args.drawing.read_bytes() == original, 'Input fixture changed'
        record['gates'] = {
            'memory_200MB': record.get('process_tree', {}).get('conservative_peak_bytes', float('inf')) <= 200000000,
            'retained_5MiB': bool(record.get('retained_bytes')) and all(v <= 5 * 1048576 for v in record['retained_bytes'].values()),
            'counts': all(record.get(k) == count for k in ('loaded_count', 'paginated_count', 'saved_count', 'reopened_count')),
            'default_full_state': all(c.get('full_state', {}).get('count') == count for c in record['cycles']),
            'accounting': not record.get('process_tree', {}).get('unreadable_pids', [1]),
        }
        persist()


def run_process(command, env, log, timeout):
    with log.open('w') as output:
        process = subprocess.Popen(command, env=env, stdout=output, stderr=subprocess.STDOUT,
                                   start_new_session=True)
        try:
            return {'returncode': process.wait(timeout=timeout)}
        except subprocess.TimeoutExpired:
            os.killpg(process.pid, signal.SIGTERM)
            try:
                process.wait(timeout=3)
            except subprocess.TimeoutExpired:
                os.killpg(process.pid, signal.SIGKILL);process.wait()
            return {'returncode': process.returncode, 'timeout': True}


def summarize(report):
    rows = []
    for case in report['cases']:
        jobs = [j for j in report['jobs'] if j['case'] == case['name']]
        heavy = [j['data'] for j in jobs if j['kind'] == 'heavy' and 'data' in j]
        nav = [j for j in jobs if j['kind'] == 'navigation']
        pools = [h['process_tree'] for h in heavy if 'process_tree' in h]
        pools += [j['memory'] for j in nav if 'memory' in j]
        row = dict(case, completed_heavy=sum(h.get('status') == 'complete' for h in heavy),
                   completed_navigation=sum(j['status'] == 'complete' for j in nav),
                   errors=sum(j['status'] != 'complete' for j in jobs))
        if pools:
            row['peak_rss_bytes'] = max(m['peak']['rss_bytes'] for m in pools)
            row['conservative_peak_bytes'] = max(m['conservative_peak_bytes'] for m in pools)
            row['memory_200MB'] = row['conservative_peak_bytes'] <= 200000000
        retained = [max(h['retained_bytes'].values()) for h in heavy if 'retained_bytes' in h]
        if retained:
            row['max_retained_bytes'] = max(retained)
            row['retained_5MiB'] = max(retained) <= 5 * 1048576
        row['navigation'] = {}
        for zoom in (.1, 1):
            current = [j for j in nav if j['zoom'] == zoom and j['status'] == 'complete']
            control = [j for j in report['jobs'] if j['case'] == 'real' and j['kind'] == 'navigation'
                       and j['zoom'] == zoom and j['status'] == 'complete']
            for stage in (0, 1, 4):
                key = f'{zoom}:{stage}'
                if not current:
                    continue
                values = [j['data'][stage] for j in current]
                item = {'frame_interval_p95_median_ms': statistics.median(v['frame_interval_p95_ms'] for v in values),
                        'max_stall_ms': max(v['frame_interval_max_ms'] for v in values),
                        'visible_candidates_min_sampled': min(v['visible_candidates_min_sampled'] for v in values),
                        'visible_candidates_max_sampled': max(v['visible_candidates_max_sampled'] for v in values),
                        'cpu_percent_one_core_median': statistics.median(v['cpu_percent_one_core'] for v in values)}
                presentation = [v['presentation_interval_p95_ms'] for v in values
                                if v.get('presentation_samples', 0)]
                if len(presentation) == len(values):
                    item['presentation_interval_p95_median_ms'] = statistics.median(presentation)
                if len(current) == len(control) == report['config']['runs']:
                    baseline = statistics.median(j['data'][stage]['frame_interval_p95_ms'] for j in control)
                    item['frame_within_10percent_control'] = item['frame_interval_p95_median_ms'] <= baseline * 1.1
                    baseline_presentation = [j['data'][stage]['presentation_interval_p95_ms'] for j in control
                                             if j['data'][stage].get('presentation_samples', 0)]
                    item['presentation_within_10percent_control'] = (
                        len(baseline_presentation) == len(control) and len(presentation) == len(values)
                        and statistics.median(presentation) <= statistics.median(baseline_presentation) * 1.1)
                    item['within_10percent_control'] = (item['frame_within_10percent_control']
                                                       and item['presentation_within_10percent_control'])
                row['navigation'][key] = item
        rows.append(row)
    return rows


def study(args):
    original = args.drawing.read_bytes()
    source = json.loads(original)
    root = args.output.parent / (args.output.stem + '-artifacts')
    root.mkdir(parents=True, exist_ok=True)
    config = {'source_sha256': hashlib.sha256(original).hexdigest(), 'runs': args.runs, 'cycles': args.cycles}
    report = {'config': config, 'cases': [], 'jobs': []}
    if args.resume and args.output.exists():
        report = json.loads(args.output.read_text())
        assert report['config'] == config, 'Resume configuration differs'
    fixtures = [('real', len(source['objects']), 'original')]
    fixtures += [(f'{n}-{layout}', n, layout) for n in (10000, 20000) for layout in ('distributed', 'overlap')]
    for name, count, layout in fixtures:
        if args.cases and name not in args.cases:
            continue
        path = root / f'{name}.ldv.json'
        data = original if name == 'real' else json.dumps(make_fixture(source, count, layout), ensure_ascii=False,
                                                         separators=(',', ':'), allow_nan=False).encode()
        assert len(data) <= 32 * 1048576
        path.write_bytes(data)
        info = {'name': name, 'count': count, 'layout': layout, 'bytes': len(data),
                'sha256': hashlib.sha256(data).hexdigest(), 'experimental': count > 10000}
        if not any(c['name'] == name for c in report['cases']):
            report['cases'].append(info)
        binary = 'build/sidesketch-stress20k' if count > 10000 else 'build/sidesketch'
        native = 'build/test-navigation-stress20k' if count > 10000 else 'build/test-navigation-ui'
        for run in range(args.runs):
            kinds = [('heavy', None)] if args.phase == 'heavy' else []
            if args.phase in ('all', 'navigation'):
                kinds += [('navigation', .1), ('navigation', 1)]
            if args.phase == 'all':
                kinds.insert(0, ('heavy', None))
            for kind, zoom in kinds:
                key = f'{name}-{kind}-{run}-{zoom}'
                prior = [j for j in report['jobs'] if j['key'] == key]
                if prior and not (args.retry_errors and prior[-1]['status'] == 'error'):
                    continue
                output = root / (key + '.json')
                if kind == 'heavy':
                    command = [sys.executable, __file__, str(path), '--worker', '--binary', binary,
                               '--expected-limit', str(20000 if count > 10000 else 10000),
                               '--cycles', str(args.cycles), '--output', str(output)]
                    env = os.environ.copy()
                else:
                    command = [sys.executable, str(Path(__file__).with_name('fullscreen_ui.py')), str(path),
                               '--zoom', str(zoom), '--memory-limit-mb', '200', '--output', str(output)]
                    env = os.environ | {'SIDESKETCH_FULLSCREEN_BIN': native}
                print(f'Start {key}', flush=True)
                started = time.monotonic()
                execution = run_process(command, env, output.with_suffix('.log'), 240 if kind == 'heavy' else 105)
                job = {'key': key, 'case': name, 'kind': kind, 'run': run, 'zoom': zoom,
                       'wall_seconds': time.monotonic() - started, **execution}
                if output.exists():
                    try:
                        job['data'] = json.loads(output.read_text())
                    except (OSError,json.JSONDecodeError) as error:
                        job.setdefault('artifact_errors',[]).append(str(error))
                memory = output.with_suffix('.memory.json')
                if memory.exists():
                    try:
                        job['memory'] = json.loads(memory.read_text())
                    except (OSError,json.JSONDecodeError) as error:
                        job.setdefault('artifact_errors',[]).append(str(error))
                if kind == 'heavy':
                    job['status'] = 'complete' if job.get('data', {}).get('status') == 'complete' and not execution.get('timeout') else 'error'
                else:
                    stages = job.get('data', [])
                    valid = len(stages) == 7 and all(x['objects'] == count and x['compiled_object_limit'] == (20000 if count > 10000 else 10000) for x in stages)
                    valid = valid and all(abs(stages[i].get(k, float('inf')) - zoom) < 1e-9
                                          for i in (0, 1, 4)
                                          for k in ('requested_initial_zoom', 'stage_start_zoom', 'stage_end_zoom'))
                    job['status'] = 'complete' if valid and not execution.get('timeout') else 'error'
                    job['gates'] = {'counts': valid, 'raster_32MiB': bool(stages) and all(x['raster_MiB'] <= 32 for x in stages),
                                    'idle': bool(stages) and stages[-1].get('idle_draws') == 0,
                                    'memory_200MB': job.get('memory', {}).get('conservative_peak_bytes', float('inf')) <= 200000000}
                if job['status'] == 'error':
                    job['log_tail'] = output.with_suffix('.log').read_text()[-5000:]
                job['binary_sha256'] = hashlib.sha256(Path(binary if kind == 'heavy' else native).read_bytes()).hexdigest()
                report['jobs'].append(job)
                report['summary'] = summarize(report)
                report['source_unchanged'] = args.drawing.read_bytes() == original
                assert report['source_unchanged']
                write_json(args.output, report)
                print(f'Finish {key}: {job["status"]}', flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('drawing', type=Path)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--runs', type=int, default=3)
    parser.add_argument('--cycles', type=int, default=3)
    parser.add_argument('--cases', nargs='+')
    parser.add_argument('--phase', choices=('all', 'heavy', 'navigation'), default='all')
    parser.add_argument('--resume', action='store_true')
    parser.add_argument('--retry-errors', action='store_true')
    parser.add_argument('--worker', action='store_true', help=argparse.SUPPRESS)
    parser.add_argument('--binary', default='build/sidesketch', help=argparse.SUPPRESS)
    parser.add_argument('--expected-limit', type=int, default=10000, help=argparse.SUPPRESS)
    args = parser.parse_args()
    assert args.runs >= 1 and args.cycles >= 1
    if args.worker:
        heavy_worker(args)
    else:
        study(args)


if __name__ == '__main__':
    main()
