"""Size only a test process's windows; never install compositor rules."""
import json
import os
import shutil
import subprocess
import time


def size_test_window(pid, width=1100, height=800):
    if not os.environ.get('HYPRLAND_INSTANCE_SIGNATURE') or not shutil.which('hyprctl'):
        return True
    scale=max(1,min(3,int(os.environ.get('GDK_SCALE','1'))))
    try:
        for _ in range(12):
            clients=json.loads(subprocess.check_output(['hyprctl','-j','clients'],timeout=2))
            for client in clients:
                if client.get('pid')!=pid:
                    continue
                address='address:'+client['address']
                # "set" is not a float action in the Lua dispatcher. Check the
                # pinned window and toggle only when it is still tiled.
                code=(f'local w=hl.get_window("{address}"); '
                      f'if w and w.pid=={pid} then '
                      'if not w.floating then '
                      'hl.dispatch(hl.dsp.window.float({action="toggle",window=w})) end; '
                      f'hl.dispatch(hl.dsp.window.resize({{x={width*scale},y={height*scale},relative=false,window=w}})) end')
                reply=subprocess.run(['hyprctl','eval',code],capture_output=True,text=True,timeout=2,check=True)
                if 'error:' in reply.stdout:
                    raise ValueError(reply.stdout)
                return True
            time.sleep(.02)
    except (OSError,ValueError,subprocess.SubprocessError):
        pass
    return False
