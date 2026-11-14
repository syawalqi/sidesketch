"""Run native UI checks against temporary files on the existing display."""
import os
import json
import resource
import pathlib
import subprocess
import tempfile
import time
from window import size_test_window

resource.setrlimit(resource.RLIMIT_CORE,(0,0))

with tempfile.TemporaryDirectory(prefix="ld-ui-test-") as root:
    env=os.environ | {"XDG_CONFIG_HOME":root+"/config", "XDG_DATA_HOME":root+"/data"}
    config_dir=pathlib.Path(root)/'config'
    config_dir.mkdir(parents=True,exist_ok=True)
    (config_dir/'user-dirs.dirs').write_text('XDG_DOCUMENTS_DIR="'+root+'/Documents"\n')
    if os.environ.get('SIDESKETCH_TEST_TOOLBAR_HIDDEN'):
        config=pathlib.Path(root)/'config/lazydraw-desktop/settings.json'
        config.parent.mkdir(parents=True)
        config.write_text(json.dumps({'toolbar_hidden':True}))
    process=subprocess.Popen([os.environ.get('SIDESKETCH_UI_TEST_BIN','./build/test-ui')],env=env)
    try:
        deadline=time.monotonic()+25.0
        while process.poll() is None and time.monotonic()<deadline:
            if size_test_window(process.pid):
                break
            time.sleep(.05)
        raise SystemExit(process.wait(timeout=60))
    finally:
        if process.poll() is None:
            process.kill();process.wait()
