"""Check an older editor against the current installed-protocol HTML helper.

python3 tests/helper_compat.py --baseline build/visual-before/sidesketch
Uses only a temporary old-editor window and private drawing.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
from unittest.mock import patch
from integration import RunningApp
from html import SOURCE


def check(baseline, helper):
    with patch.dict(os.environ, {'SIDESKETCH_HTML_HELPER': str(helper.resolve())}):
        app = RunningApp(binary=str(baseline.resolve()))
    try:
        def call(source, **options):
            state = app.state()
            ref = {k: state[k] for k in ('session', 'generation', 'revision')} | {'document': state['id']}
            return app.connection.request(method='agent', tool='compose_html', arguments={
                'canvas': ref, 'html': source, 'x': 0, 'y': 0, 'width': 360, **options})
        reply = call(SOURCE)
        assert reply['ok'], reply
        page = reply['result']['html_page']
        assert page['profile'] == 'native-1', page
        state = app.state()
        assert state['version'] == 3
        assert all('stroke_opacity' not in o and 'vector' not in o for o in state['objects'])
        rejected = call(SOURCE.replace('border-radius:16px', 'border-radius:24px'), page_id=page['id'])
        assert not rejected['ok'] and 'native-1' in rejected['error'], rejected
        after = app.state()
        assert after['revision'] == state['revision'] and after['objects'] == state['objects']
        return {'passed': True, 'profile': page['profile'], 'baseline_sha256': hashlib.sha256(baseline.read_bytes()).hexdigest(),
                'helper_sha256': hashlib.sha256(helper.read_bytes()).hexdigest()}
    finally:
        app.close()


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--baseline', type=Path, required=True)
    parser.add_argument('--helper', type=Path, default=Path('build/sidesketch-html'))
    args = parser.parse_args()
    print(json.dumps(check(args.baseline, args.helper), indent=2))
