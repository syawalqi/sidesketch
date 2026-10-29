"""Compare saved HTML pages and visually identical native-only scenes."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import statistics
import subprocess
import sys

from stress import run_process, write_json


def study(args):
    resources = json.loads(args.resources.read_text())
    fixtures = args.resources.parent / (args.resources.stem + '-artifacts')
    root = args.output.parent / (args.output.stem + '-artifacts');root.mkdir(parents=True, exist_ok=True)
    config = {'resource_sha256': hashlib.sha256(args.resources.read_bytes()).hexdigest(),
              'binaries': {p: hashlib.sha256(Path(p).read_bytes()).hexdigest() for p in ('build/test-navigation-ui', 'build/test-navigation-stress20k')}}
    report = {'config': config, 'jobs': []}
    if args.resume and args.output.exists():
        report = json.loads(args.output.read_text());assert report['config'] == config, 'Resume inputs or binaries differ'
    for case in args.cases:
        for run in range(resources['config']['runs']):
            files = {v: fixtures / f'{case}-{run}-{v}.saved.ldv.json' for v in ('native', 'html')}
            scenes = {v: json.loads(p.read_text()) for v, p in files.items()}
            objects = {v: [{k: value for k, value in o.items() if k != 'revision'} for o in d['objects']] for v, d in scenes.items()}
            assert objects['native'] == objects['html'], f'Visual input differs: {case}, run {run}'
            count = len(objects['html'])
            binary = 'build/test-navigation-stress20k' if count > 10000 else 'build/test-navigation-ui'
            for zoom in (.1, 1):
                for variant in (('native', 'html') if run % 2 == 0 else ('html', 'native')):
                    key = f'{case}-{run}-{zoom}-{variant}'
                    if any(j['key'] == key for j in report['jobs']):continue
                    output = root / (key + '.json');print('Start ' + key, flush=True)
                    execution = run_process([sys.executable, 'tests/fullscreen_ui.py', str(files[variant]),
                        '--zoom', str(zoom), '--memory-limit-mb', '0', '--output', str(output)],
                        os.environ | {'SIDESKETCH_FULLSCREEN_BIN': binary}, output.with_suffix('.log'), 105)
                    data = json.loads(output.read_text()) if output.exists() else []
                    valid = len(data) == 7 and all(s['objects'] == count for s in data)
                    valid = valid and all(abs(data[i][k] - zoom) < 1e-9 for i in (0, 1, 4) for k in ('stage_start_zoom', 'stage_end_zoom'))
                    job = {'key': key, 'case': case, 'run': run, 'zoom': zoom, 'variant': variant,
                           **execution, 'status': 'complete' if valid and execution['returncode'] == 0 else 'error', 'data': data}
                    report['jobs'].append(job);write_json(args.output, report)
                    print('Finish ' + key + ': ' + job['status'], flush=True)
                    if job['status'] != 'complete':raise RuntimeError(output.with_suffix('.log').read_text()[-3000:])
    rows = []
    for case in args.cases:
        for zoom in (.1, 1):
            for stage in (0, 1, 4):
                row = {'case': case, 'zoom': zoom, 'stage': stage}
                for variant in ('native', 'html'):
                    jobs = [j['data'][stage] for j in report['jobs'] if j['case'] == case and j['zoom'] == zoom and j['variant'] == variant]
                    row[variant] = {k: statistics.median(j[k] for j in jobs) for k in ('frame_interval_p95_ms', 'presentation_interval_p95_ms', 'cpu_percent_one_core')}
                row['within_10percent'] = all(row['html'][k] <= row['native'][k] * 1.1 for k in ('frame_interval_p95_ms', 'presentation_interval_p95_ms'))
                rows.append(row)
    report['summary'] = rows;report['all_pan_gates'] = all(r['within_10percent'] for r in rows)
    write_json(args.output, report)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('resources', type=Path)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--cases', nargs='+', default=['real', '10000', '20000'])
    parser.add_argument('--resume', action='store_true')
    study(parser.parse_args())
