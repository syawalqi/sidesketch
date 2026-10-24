"""Measure real native process memory; uses temporary drawings and no installs."""
from integration import RunningApp, BIN
import json
import os
from pathlib import Path
import subprocess
import time

def sample(app):
    values={}
    for line in Path(f'/proc/{app.process.pid}/smaps_rollup').read_text().splitlines():
        if line.startswith(('Rss:','Pss:','Swap:','SwapPss:','Private_Dirty:')):values[line.split(':')[0]]=round(int(line.split()[1])/1024,2)
    for line in Path(f'/proc/{app.process.pid}/status').read_text().splitlines():
        if line.startswith('VmHWM:'):values['Peak_Rss']=round(int(line.split()[1])/1024,2)
    st=app.state();values['canvas']=[round(st['viewport']['width']*st['zoom']),round(st['viewport']['height']*st['zoom'])]
    return values

results={'idle_runs':[]}
for _ in range(3):
    app=RunningApp()
    try:
        time.sleep(2)
        run=[]
        for _ in range(3):run.append(sample(app));time.sleep(.2)
        results['idle_runs'].append(run)
    finally:app.close()
app=RunningApp()
try:
    cmds=[{'op':'create','shape':{'id':f's{i}','type':'rounded' if i%2 else 'ellipse','x':(i%40)*180,'y':(i//40)*130,'w':150,'h':100,'label':f'Idea {i}'}} for i in range(1000)]
    start=time.monotonic();r=app.apply(cmds,reveal=True);assert r['ok'],r
    results['create_1000_ms']=round((time.monotonic()-start)*1000,1)
    time.sleep(2);results['1000_shapes']=sample(app)
    points=[[round(10+i*.5,2),round(100+(i%100)*.4,2)] for i in range(8000)]
    start=time.monotonic();r=app.apply([{'op':'create','shape':{'id':'stroke','type':'pen','points':points,'x':10,'y':100,'w':4000,'h':40}}]);assert r['ok'],r
    results['long_stroke_ms']=round((time.monotonic()-start)*1000,1)
    time.sleep(1);results['1000_shapes_and_stroke']=sample(app)
    state=app.state();start=time.monotonic();r=app.apply([{'op':'move','id':'s0','dx':10,'expected_revision':next(s['revision'] for s in state['objects'] if s['id']=='s0')}]);assert r['ok']
    results['edit_with_1000_ms']=round((time.monotonic()-start)*1000,1)
    time.sleep(.2);results['after_edit']=sample(app)
    assert app.cli('undo').returncode==0
    assert app.cli('redo').returncode==0
    time.sleep(.2);results['after_undo_redo']=sample(app)
    assert app.cli('state').returncode==0
    with open(app.root/'cli-out','w') as out:
        p=subprocess.Popen([BIN,'bridge','list'],stdout=out,stderr=subprocess.DEVNULL)
        _,status,usage=os.wait4(p.pid,0);p.returncode=os.waitstatus_to_exitcode(status)
        results['temporary_cli_peak_RSS_MiB']=round(usage.ru_maxrss/1024,2)
finally:app.close()
Path(os.environ.get('SIDESKETCH_RESOURCE_REPORT','build/resource-measurements.json')).write_text(json.dumps(results,indent=2))
print(json.dumps(results,indent=2))
assert max(s['Rss'] for r in results['idle_runs'] for s in r)<80,'Idle RSS exceeds accepted ceiling'
