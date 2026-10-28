"""Benchmark an isolated native fullscreen window; never edit the input drawing."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import time
from window import size_test_window
from process_memory import ProcessMemory

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('drawing', type=Path)
parser.add_argument('--output', type=Path, required=True)
parser.add_argument('--x', type=float)
parser.add_argument('--y', type=float)
parser.add_argument('--zoom', type=float)
parser.add_argument('--memory-limit-mb', type=float, default=0)
parser.add_argument('--long-pan', action='store_true')
args = parser.parse_args()
original = hashlib.sha256(args.drawing.read_bytes()).hexdigest()
with tempfile.TemporaryDirectory(prefix='ss-fullscreen-') as root:
    root = Path(root)
    copy = root / 'drawing.ldv.json'
    shutil.copyfile(args.drawing, copy)
    env = os.environ | {'XDG_CONFIG_HOME': str(root/'config'),
                        'XDG_DATA_HOME': str(root/'data'),
                        'SIDESKETCH_BENCH_OUTPUT': str(args.output.resolve())}
    for name in ('x', 'y', 'zoom'):
        if (value := getattr(args, name)) is not None:
            env['SIDESKETCH_BENCH_'+name.upper()] = str(value)
    if args.long_pan:
        env['SIDESKETCH_BENCH_LONG_PAN'] = '1'
    binary = os.environ.get('SIDESKETCH_FULLSCREEN_BIN', 'build/test-fullscreen-ui')
    process = subprocess.Popen([binary, str(copy)], env=env)
    monitor = ProcessMemory(process.pid) if args.memory_limit_mb else None
    try:
        # Float/resize configure events are asynchronous. Reapply once they
        # settle instead of benchmarking the original tiled half-height.
        for _ in range(6):
            size_test_window(process.pid, width=764)
            time.sleep(.05)
        if process.wait(timeout=90):
            raise RuntimeError('Native benchmark failed')
    finally:
        if process.poll() is None:
            process.kill()
            process.wait()
        if monitor:
            memory = monitor.close()
            args.output.with_suffix('.memory.json').write_text(json.dumps(memory, indent=2))
            assert not memory['unreadable_pids'], 'Incomplete process-tree accounting'
            assert memory['conservative_peak_bytes'] <= args.memory_limit_mb * 1000000, memory
assert hashlib.sha256(args.drawing.read_bytes()).hexdigest() == original
reports = json.loads(args.output.read_text())
if 'scenario' in reports[0]:
    assert all(x['raster_MiB'] <= 32 for x in reports)
    assert reports[-1]['idle_draws'] == 0
    raise SystemExit(0)
assert all(x['pan_p95_ms'] <= 33 and x['drag_p95_ms'] <= 33 for x in reports)
assert all(x['edit_p95_ms'] <= 100 and x['raster_MiB'] <= 32 for x in reports)
assert reports[-1]['idle_cpu_percent_one_core'] < 1
assert reports[-1]['rss_MiB'] - reports[-3]['rss_MiB'] < 5
