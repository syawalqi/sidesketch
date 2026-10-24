"""Measure repeated native export dialogs against a temporary drawing copy."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
from window import size_test_window

parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument('drawing',type=Path)
parser.add_argument('--binary',default='build/test-dialog-resources')
parser.add_argument('--output',type=Path,required=True)
parser.add_argument('--runs',type=int,default=3)
args=parser.parse_args()
original=args.drawing.read_bytes()
runs=[]
for _ in range(args.runs):
    with tempfile.TemporaryDirectory(prefix='ss-dialog-') as root:
        root=Path(root)
        drawing=root/'workload.ldv.json'
        shutil.copyfile(args.drawing,drawing)
        env=os.environ|{'XDG_CONFIG_HOME':str(root/'config'),'XDG_DATA_HOME':str(root/'data'),
                        'SIDESKETCH_USAGE_DRAWING':str(drawing)}
        with (root/'stdout').open('w+') as output, (root/'stderr').open('w+') as errors:
            process=subprocess.Popen([args.binary],env=env,stdout=output,stderr=errors)
            try:
                size_test_window(process.pid)
                assert process.wait(timeout=35)==0
            finally:
                if process.poll() is None:process.kill();process.wait()
            errors.seek(0);assert not errors.read().strip(),'Native dialog emitted warnings'
            output.seek(0)
            lines=output.readlines()
            samples=[json.loads(line) for line in lines if line.startswith('{')]
            trim_times=[int(line.split('=')[1]) for line in lines if line.startswith('trim_us=')]
        assert len(samples)==9
        # Recreated GTK windows warm allocator/back-buffer pools over several
        # opens. Keep all samples, including the first-open rise, in the report.
        retained={key:round(samples[-1][key]-samples[3][key],3) for key in ('Rss','Pss','allocated')}
        runs.append({'samples':samples,'warmup_dialogs':3,'retained_MiB':retained,
                     'diagnostic_trim_microseconds':trim_times,
                     'since_first_open_Pss_MiB':round(samples[-1]['Pss']-samples[1]['Pss'],3),
                     'since_first_open_MiB':round(samples[-1]['Rss']-samples[1]['Rss'],3)})
        print(json.dumps({'fresh':samples[0],'settled':samples[-1],'retained':retained}),flush=True)
assert args.drawing.read_bytes()==original
args.output.write_text(json.dumps({'runs':runs},indent=2)+'\n')
assert all(run['retained_MiB'][key]<=5 for run in runs for key in ('Rss','Pss'))
assert all(run['since_first_open_MiB']<=5 and run['since_first_open_Pss_MiB']<=5 for run in runs)
