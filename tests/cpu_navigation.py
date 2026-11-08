"""Paired short navigation runs against a frozen build; no user files edited.

Run only after builds/correctness checks finish. Both binaries must use the same
tests/navigation_ui.c harness. Fixtures are copied by fullscreen_ui.py.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import statistics
import subprocess
import sys


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def study(args):
    args.output.parent.mkdir(parents=True, exist_ok=True)
    root = args.output.parent / (args.output.stem + '-artifacts')
    root.mkdir(exist_ok=True)
    fixtures = {'native': args.native.resolve(), 'native2': args.native2.resolve()}
    fixtures = {k: v for k, v in fixtures.items() if k in args.cases}
    binaries = {'before': args.before.resolve(), 'after': args.after.resolve()}
    config = {'runs': args.runs, 'zooms': args.zooms,
              'regression_only': args.regression_only, 'panel_after': args.panel_after,
              'fixtures': {k: {'path': str(p), 'sha256': digest(p)} for k, p in fixtures.items()},
              'binaries': {k: {'path': str(p), 'sha256': digest(p)} for k, p in binaries.items()},
              'harness_sha256': digest(Path('tests/navigation_ui.c'))}
    for path in fixtures.values():
        assert len(json.loads(path.read_text())['objects']) == 10000
    report = {'config': config, 'jobs': []}
    if args.resume and args.output.exists():
        report = json.loads(args.output.read_text())
        assert report['config'] == config, 'Resume inputs differ'

    def persist():
        args.output.write_text(json.dumps(report, indent=2) + '\n')

    for case, fixture in fixtures.items():
        for zoom in args.zooms:
            for run in range(args.runs):
                variants = ('before', 'after') if run % 2 == 0 else ('after', 'before')
                for variant in variants:
                    key = f'{case}-{zoom}-{run}-{variant}'
                    previous = next((j for j in report['jobs'] if j['key'] == key), None)
                    if previous and previous['returncode'] == 0 and len(previous['data']) == 5:
                        continue
                    if previous:
                        report.setdefault('failed_attempts', []).append(previous)
                        report['jobs'].remove(previous)
                    output = root / (key + '.json')
                    command = [sys.executable, 'tests/fullscreen_ui.py', str(fixture),
                               '--zoom', str(zoom), '--memory-limit-mb', '250',
                               '--output', str(output)]
                    if case == 'native2':
                        command += ['--x', '-1408', '--y', '0']
                    env = os.environ | {'SIDESKETCH_FULLSCREEN_BIN': str(binaries[variant]),
                                        'SIDESKETCH_BENCH_SHORT': '1',
                                        'SIDESKETCH_BENCH_IDLE_SECONDS': '10'}
                    env.pop('SIDESKETCH_BENCH_PANEL', None)
                    if args.panel_after and variant == 'after':
                        env['SIDESKETCH_BENCH_PANEL'] = '1'
                    print('Start ' + key, flush=True)
                    with output.with_suffix('.log').open('w') as log:
                        result = subprocess.run(command, env=env, stdout=log,
                                                stderr=subprocess.STDOUT, timeout=90)
                    data = json.loads(output.read_text()) if output.exists() else []
                    memory = output.with_suffix('.memory.json')
                    job = {'key': key, 'case': case, 'zoom': zoom, 'run': run,
                           'variant': variant, 'returncode': result.returncode,
                           'data': data,
                           'memory': json.loads(memory.read_text()) if memory.exists() else None}
                    report['jobs'].append(job)
                    persist()
                    assert result.returncode == 0 and len(data) == 5, output.with_suffix('.log')
                    assert all(s['objects'] == 10000 for s in data)
                    print('Finish ' + key, flush=True)
    summarize(report)
    assert all(digest(p) == config['fixtures'][k]['sha256'] for k, p in fixtures.items())
    persist()
    print(json.dumps(report['acceptance'], indent=2))
    ignored = {'aggregate_cpu_reduction_percent'}
    if args.regression_only:
        # Feature releases retain the 250 MB process-tree ceiling enforced by
        # fullscreen_ui.py; the old +5 MiB optimization-only gate is diagnostic.
        ignored.update(('cpu_reduction_gate', 'memory_gates'))
    if not all(value for key, value in report['acceptance'].items() if key not in ignored):
        raise SystemExit(1)


def summarize(report):
    rows = []
    for case in report['config'].get('fixtures', ('native', 'native2')):
        for zoom in report['config']['zooms']:
            for stage in range(5):
                row = {'case': case, 'zoom': zoom, 'stage': stage}
                for variant in ('before', 'after'):
                    jobs = [j for j in report['jobs'] if j['case'] == case and
                            j['zoom'] == zoom and j['variant'] == variant]
                    samples = [j['data'][stage] for j in jobs]
                    keys = ('cpu_percent_one_core', 'frame_interval_p95_ms',
                            'presentation_interval_p95_ms', 'settle_ms', 'draw_calls')
                    row[variant] = {k: statistics.median(s[k] for s in samples if k in s)
                                    for k in keys if any(k in s for s in samples)}
                row['cpu_regression'] = row['after']['cpu_percent_one_core'] > 1.05 * row['before']['cpu_percent_one_core']
                limit = 20 if stage in (2, 3) else 18.5
                row['frame_gate'] = all(row['after'].get(k, float('inf')) <= limit
                    for k in ('frame_interval_p95_ms', 'presentation_interval_p95_ms'))
                row['settle_gate'] = row['after'].get('settle_ms', float('inf')) <= max(500, 1.1 * row['before'].get('settle_ms', 0))
                rows.append(row)
    fullscreen = [r for r in rows if r['stage'] in (1, 2, 3)]
    before = sum(r['before']['cpu_percent_one_core'] for r in fullscreen)
    after = sum(r['after']['cpu_percent_one_core'] for r in fullscreen)
    memory_rows = []
    for case in report['config'].get('fixtures', ('native', 'native2')):
        for zoom in report['config']['zooms']:
            peaks = {}
            for variant in ('before', 'after'):
                jobs = [j for j in report['jobs'] if j['case'] == case and j['zoom'] == zoom and j['variant'] == variant]
                peaks[variant] = {k: statistics.median(j['memory'][k] for j in jobs)
                    for k in ('conservative_peak_bytes', 'peak_pss_bytes')}
                peaks[variant]['peak_rss_bytes'] = statistics.median(
                    j['memory']['peak']['rss_bytes'] for j in jobs)
            memory_rows.append({'case': case, 'zoom': zoom, **peaks,
                'within_5MiB': all(peaks['after'][k] <= peaks['before'][k] + 5 * 1048576 for k in peaks['before'])})
    final = [j['data'][-1] for j in report['jobs'] if j['variant'] == 'after']
    report['summary'] = rows
    report['memory_summary'] = memory_rows
    report['acceptance'] = {
        'aggregate_cpu_reduction_percent': 100 * (1 - after / before),
        'cpu_reduction_gate': after <= .85 * before,
        'no_cpu_regressions': not any(r['cpu_regression'] for r in rows),
        'frame_gates': all(r['frame_gate'] for r in rows),
        'settle_gates': all(r['settle_gate'] for r in rows),
        'memory_gates': all(r['within_5MiB'] for r in memory_rows),
        'evidence_gates': all(s.get('presentation_samples', 0) >=
            max(1, min(20, s.get('camera_updates', 0) // 2)) and
            s.get('draw_calls', 0) >= .8 * s.get('camera_updates', float('inf')) and
            s.get('raster_MiB', float('inf')) <= 32
            for j in report['jobs'] for s in j['data']),
        'idle_gates': all(s['idle_draws'] == 0 and s['idle_cpu_percent_one_core'] < 1 for s in final)}


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--native', type=Path, required=True)
    parser.add_argument('--native2', type=Path, required=True)
    parser.add_argument('--before', type=Path, required=True)
    parser.add_argument('--after', type=Path, default=Path('build/test-navigation-ui'))
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--runs', type=int, default=3, choices=(1, 3))
    parser.add_argument('--zooms', type=float, nargs='+', default=[.1, 1.])
    parser.add_argument('--resume', action='store_true')
    parser.add_argument('--cases', nargs='+', choices=('native', 'native2'), default=['native', 'native2'])
    parser.add_argument('--regression-only', action='store_true', help='Require regression gates without a further 15 percent CPU reduction')
    parser.add_argument('--panel-after', action='store_true', help='Open the candidate navigator; baseline remains closed')
    study(parser.parse_args())
