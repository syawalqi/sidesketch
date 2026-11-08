"""Exercise 10k/experimental 20k frame documents without touching input drawings."""
import argparse
import hashlib
import json
import os
import resource
from pathlib import Path
import subprocess
import tempfile
import time

from process_memory import ProcessMemory
from window import size_test_window


def framed(source, count):
    objects = source['objects'][:count - 3]
    assert len(objects) == count - 3
    present = {s['id'] for s in objects}
    for shape in objects:
        shape['screen'] = 'resource-screen-0'
        shape.pop('interaction', None)
        shape.pop('prototype_start', None)
        for ref in ('from', 'to'):
            if shape.get(ref) and shape[ref] not in present:
                shape[ref] = ''
    left = min(s.get('x', 0) for s in objects) - 24
    top = min(s.get('y', 0) for s in objects) - 24
    width = max(s.get('x', 0) + s.get('w', 0) for s in objects) - left + 24
    height = max(s.get('y', 0) + s.get('h', 0) for s in objects) - top + 24
    frames = [dict(id=f'resource-screen-{i}', type='frame', label=f'Screen {i+1}',
                   x=left, y=top, w=width, h=height, fill='#ffffff', fill_opacity=1)
              for i in range(3)]
    source.update(version=5, objects=[frames[0], *objects, *frames[1:]])
    # This synthetic membership does not modify HTML source/element mappings.
    for page in source.get('html_pages', {}).values():
        page['paused'] = True
    return source


def main():
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('drawing', type=Path)
    parser.add_argument('--count', type=int, choices=(10000, 20000), default=10000)
    parser.add_argument('--binary', type=Path, default=Path('build/test-prototype-resources'))
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    digest = hashlib.sha256(args.drawing.read_bytes()).hexdigest()
    with tempfile.TemporaryDirectory(prefix='ss-prototype-resources-') as temp:
        root = Path(temp)
        drawing = root / 'drawing.ldv.json'
        drawing.write_text(json.dumps(framed(json.loads(args.drawing.read_text()), args.count)))
        output = args.output.resolve()
        env = os.environ | dict(XDG_CONFIG_HOME=str(root/'config'), XDG_DATA_HOME=str(root/'data'),
                                SIDESKETCH_PROTOTYPE_RESOURCE_OUTPUT=str(output))
        process = subprocess.Popen([str(args.binary.resolve()), str(drawing)], env=env)
        monitor = ProcessMemory(process.pid)
        try:
            size_test_window(process.pid, width=1530, height=834)
            time.sleep(.05)
            size_test_window(process.pid, width=1530, height=834)
            assert process.wait(timeout=120) == 0, 'Resource harness failed'
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()
            memory = monitor.close()
        assert hashlib.sha256(args.drawing.read_bytes()).hexdigest() == digest
        report = json.loads(output.read_text())
        report['memory'] = memory
        report['binary_sha256'] = hashlib.sha256(args.binary.read_bytes()).hexdigest()
        report['fixture_sha256'] = digest
        output.write_text(json.dumps(report, indent=2) + '\n')
        assert report['objects'] == args.count
        assert report['cycles'] == 20
        assert report['preview_idle_draws'] == 0
        assert report['preview_idle_cpu_percent_one_core'] < 1
        assert report['idle_draws'] == 0
        assert report['idle_cpu_percent_one_core'] < 1
        assert all(s['raster_bytes'] <= 32 * 1024**2 for s in report['samples'])
        previews = [s['rss_bytes'] for s in report['samples'] if s['phase'] == 'preview']
        assert max(previews[-5:]) <= min(previews[5:10]) + 5 * 1024**2, 'Preview cycles keep growing memory'
        assert not memory['unreadable_pids']
        assert memory['conservative_peak_bytes'] < 250_000_000, memory
        print(json.dumps(dict(objects=report['objects'], idle_cpu=report['idle_cpu_percent_one_core'],
                              peak_bound_MB=memory['conservative_peak_bytes']/1e6), indent=2))


if __name__ == '__main__':
    main()
