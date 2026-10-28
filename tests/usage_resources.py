"""Repeated real-document workloads. Always opens a temporary copy of input."""
import argparse
import hashlib
import json
from pathlib import Path
import time
from integration import RunningApp
from process_memory import ProcessMemory

parser=argparse.ArgumentParser(description=__doc__)
parser.add_argument('drawing',type=Path)
parser.add_argument('--output',type=Path,required=True)
parser.add_argument('--runs',type=int,default=3)
parser.add_argument('--memory-limit-mb',type=float,default=0)
args=parser.parse_args()
original=args.drawing.read_bytes()

def sample(app):
    result={}
    for line in Path(f'/proc/{app.process.pid}/smaps_rollup').read_text().splitlines():
        if line.startswith(('Rss:','Pss:','Private_Clean:','Private_Dirty:','Swap:','SwapPss:')):
            result[line.split(':')[0]]=round(int(line.split()[1])/1024,3)
    for line in Path(f'/proc/{app.process.pid}/status').read_text().splitlines():
        if line.startswith('VmHWM:'):result['Peak_Rss']=round(int(line.split()[1])/1024,3)
    st=app.state()
    result['canvas']=[round(st['viewport'][key]*st['zoom']) for key in ('width','height')]
    return result

report={'input_sha256':hashlib.sha256(original).hexdigest(),'runs':[]}
for run in range(args.runs):
    app=RunningApp(drawing=args.drawing)
    monitor=ProcessMemory(app.process.pid)
    app.memory_monitor=monitor
    try:
        time.sleep(1)
        state=app.state()
        report['objects']=len(state['objects'])
        target=next(o for o in state['objects'] if o['type']=='text')
        result={'fresh':sample(app),'cycles':[]}
        for cycle in range(5):
            monitor.phase='cycle-'+str(cycle+1)
            phases={}
            # Continuous-ish wheel zoom also exercises fractional font transforms.
            for i in range(24):
                reply=app.connection.request(method='viewport',document=state['id'],generation=state['generation'],zoom=.3+i*.065,x=-400+i*25,y=-100+i*8)
                assert reply['ok'],reply
                time.sleep(.025)
            time.sleep(.2);phases['zoom_pan']=sample(app)
            for _ in range(10):
                obj=next(o for o in app.state()['objects'] if o['id']==target['id'])
                assert app.apply([{'op':'move','id':obj['id'],'dx':1,'expected_revision':obj['revision']}])['ok']
            for _ in range(10):assert app.cli('undo').returncode==0
            for _ in range(10):assert app.cli('redo').returncode==0
            time.sleep(.2);phases['edits_undo_redo']=sample(app)
            paths=set()
            for _ in range(4):
                rendered=app.cli('render');assert rendered.returncode==0,rendered.stderr
                paths.add(json.loads(rendered.stdout)['result']['path'])
            assert len(paths)==1
            time.sleep(.2);phases['previews']=sample(app)
            for format in ('svg','png','text'):
                path=app.root/f'export.{format}'
                exported=app.cli('export','--format',format,'--output',str(path))
                assert exported.returncode==0,exported.stderr
            time.sleep(.3);phases['exports']=sample(app)
            full_state=app.cli('state')
            assert full_state.returncode==0,full_state.stderr
            assert len(json.loads(full_state.stdout)['objects'])==report['objects']
            phases['temporary_bytes']=sum(p.stat().st_size for p in app.root.glob('export.*'))
            phases['preview_bytes']=sum(Path(p).stat().st_size for p in paths)
            result['cycles'].append(phases)
        time.sleep(2);result['settled']=sample(app)
        result['process_tree']=monitor.close()
        monitor=None
        # Preserve the measurements even if a resource gate fails.
        report['runs'].append(result)
        args.output.write_text(json.dumps(report,indent=2)+'\n')
        assert not result['process_tree']['unreadable_pids']
        if args.memory_limit_mb:
            assert result['process_tree']['conservative_peak_bytes'] <= args.memory_limit_mb*1000000,result['process_tree']
        # First cycle warms font/render caches; compare subsequent identical work.
        base=result['cycles'][0]['exports']
        retained={key:round(result['settled'][key]+result['settled'][swap]-base[key]-base[swap],3)
                  for key,swap in (('Rss','Swap'),('Pss','SwapPss'))}
        result['retained_MiB']=retained
        result['bounded']=all(value<=5 for value in retained.values())
        print(json.dumps({'run':run,'fresh':result['fresh'],'settled':result['settled'],'retained':retained}),flush=True)
    finally:
        if monitor:
            monitor.close()
        app.close()
    assert all(not Path(p).exists() for p in paths)
assert args.drawing.read_bytes()==original,'Source drawing changed'
args.output.write_text(json.dumps(report,indent=2)+'\n')
assert all(run['bounded'] for run in report['runs']),'Repeated workloads retained over 5 MiB'
