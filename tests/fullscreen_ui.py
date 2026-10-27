"""Benchmark an isolated native fullscreen window; never edit the input drawing."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
from window import size_test_window

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('drawing', type=Path)
parser.add_argument('--output', type=Path, required=True)
args = parser.parse_args()
original = hashlib.sha256(args.drawing.read_bytes()).hexdigest()
with tempfile.TemporaryDirectory(prefix='ss-fullscreen-') as root:
    root = Path(root)
    copy = root / 'drawing.ldv.json'
    shutil.copyfile(args.drawing, copy)
    env = os.environ | {'XDG_CONFIG_HOME': str(root/'config'),
                        'XDG_DATA_HOME': str(root/'data'),
                        'SIDESKETCH_BENCH_OUTPUT': str(args.output.resolve())}
    process = subprocess.Popen(['build/test-fullscreen-ui', str(copy)], env=env)
    try:
        size_test_window(process.pid, width=764)
        if process.wait(timeout=90):
            raise RuntimeError('Native benchmark failed')
    finally:
        if process.poll() is None:
            process.kill()
            process.wait()
assert hashlib.sha256(args.drawing.read_bytes()).hexdigest() == original
reports = json.loads(args.output.read_text())
assert all(x['pan_p95_ms'] <= 33 and x['drag_p95_ms'] <= 33 for x in reports)
assert all(x['edit_p95_ms'] <= 100 and x['raster_MiB'] <= 128 for x in reports)
assert reports[-1]['idle_cpu_percent_one_core'] < 1
assert reports[-1]['rss_MiB'] - reports[-3]['rss_MiB'] < 5
