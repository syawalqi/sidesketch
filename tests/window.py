"""Size only a test process's windows; never install compositor rules."""
import json
import os
import shutil
import subprocess
import time


def size_test_window(pid):
    if not os.environ.get('HYPRLAND_INSTANCE_SIGNATURE') or not shutil.which('hyprctl'):
        return
    scale=max(1,min(3,int(os.environ.get('GDK_SCALE','1'))))
    try:
        for _ in range(12):
            clients=json.loads(subprocess.check_output(['hyprctl','-j','clients'],timeout=2))
            for client in clients:
                if client.get('pid')!=pid:
                    continue
                address='address:'+client['address']
                for code in [f'hl.dsp.window.float({{action="set",window="{address}"}})',
                             f'hl.dsp.window.resize({{x={1100*scale},y={800*scale},relative=false,window="{address}"}})']:
                    subprocess.run(['hyprctl','dispatch',code],capture_output=True,timeout=2,check=True)
                return
            time.sleep(.02)
    except (OSError,ValueError,subprocess.SubprocessError):
        pass
