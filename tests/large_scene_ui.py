"""Optional native benchmark: edits only an isolated copy of the given drawing."""
import argparse
import hashlib
import json
import time
from pathlib import Path
import integration

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('drawing', type=Path)
parser.add_argument('--binary', type=Path, required=True)
parser.add_argument('--output', type=Path, required=True)
args = parser.parse_args()
integration.BIN = str(args.binary.resolve())
original = hashlib.sha256(args.drawing.read_bytes()).hexdigest()


def memory(pid):
    result = {}
    for line in Path(f'/proc/{pid}/smaps_rollup').read_text().splitlines():
        if line.startswith(('Rss:', 'Pss:', 'Swap:', 'SwapPss:')):
            result[line.split(':')[0]] = round(int(line.split()[1]) / 1024, 3)
    return result


def p95(values):
    return round(sorted(values)[max(0, (len(values) * 95 - 1) // 100)], 3)


app = integration.RunningApp(drawing=args.drawing)
try:
    state = app.state()
    target = state['objects'][0]
    revision = target['revision']
    samples = []
    updates = []
    responsiveness = []
    for cycle in range(3):
        for i in range(8):
            reply = app.connection.request(method='viewport', document=state['id'],
                generation=state['generation'], zoom=(.1, .25, .633333, 1)[i % 4],
                x=5385 + i * 5, y=2281, compact=True)
            assert reply['ok'], reply
            time.sleep(.025)
        for i in range(6):
            start = time.monotonic()
            reply = app.connection.request(method='apply', document=state['id'],
                generation=state['generation'], compact=True, actor='benchmark',
                commands=[{'op': 'move', 'id': target['id'], 'dx': 1,
                           'expected_revision': revision}])
            updates.append((time.monotonic() - start) * 1000)
            assert reply['ok'], reply
            revision = next(x['revision'] for x in reply['result']['revisions']
                            if x['id'] == target['id'])
        # Poll across the normal autosave deadline to expose main-loop stalls.
        for _ in range(30):
            time.sleep(.04)
            start = time.monotonic()
            reply = app.connection.request(method='state', compact=True)
            responsiveness.append((time.monotonic() - start) * 1000)
            assert reply['ok'], reply
        assert not reply['result']['dirty'], 'Autosave did not finish'
        samples.append(memory(app.process.pid))
    final = app.state()
    assert len(final['objects']) == len(state['objects'])
    report = {'objects': len(state['objects']), 'cycles': samples,
              'edit_p95_ms': p95(updates[2:]),
              'main_loop_request_p95_ms': p95(responsiveness),
              'max_request_ms': round(max(responsiveness), 3)}
    for key, swap in (('Rss', 'Swap'), ('Pss', 'SwapPss')):
        report['retained_' + key + '_MiB'] = round(
            samples[-1][key] + samples[-1][swap] - samples[0][key] - samples[0][swap], 3)
    args.output.write_text(json.dumps(report, indent=2) + '\n')
    print(json.dumps(report), flush=True)
finally:
    app.close()
assert hashlib.sha256(args.drawing.read_bytes()).hexdigest() == original
