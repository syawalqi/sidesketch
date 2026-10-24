"""Measure native editor and MCP adapter separately; all canvases are isolated."""
import json
from pathlib import Path
import time
from integration import RunningApp
from mcp import MCP

def sample(pid):
    values={}
    for line in Path(f'/proc/{pid}/smaps_rollup').read_text().splitlines():
        if line.startswith(('Rss:','Pss:','Swap:','SwapPss:','Private_Dirty:')):
            values[line.split(':')[0]]=round(int(line.split()[1])/1024,3)
    return values

report={'runs':[]}
for run in range(3):
    app=RunningApp();client=MCP(app.env);extras=[]
    try:
        client.rpc('tools/list',{});time.sleep(.2)
        idle=sample(client.process.pid)
        state=app.state()
        canvas={'session':state['session'],'document':state['id'],'generation':state['generation'],'revision':state['revision']}
        items=[{'id':f'item-{i}','kind':('button','input','card')[i%3],'label':f'Item {i}'} for i in range(60)]
        data=client.data('compose',canvas=canvas,items=items,layout={'mode':'grid','columns':10},include_image=False)
        canvas=data['canvas'];cycles=[]
        paths=set()
        for cycle in range(5):
            for _ in range(10):
                data=client.data('inspect_canvas',canvas=canvas,limit=200)
                canvas=data['canvas']
            data=client.data('style',canvas=canvas,targets=[{'group':'item-2'}],changes={'bold':bool(cycle%2)},include_image=False)
            canvas=data['canvas']
            time.sleep(.2)
            cycles.append({'editor':sample(app.process.pid),'adapter':sample(client.process.pid)})
            paths.update(app.socket_dir.glob(app.path.name+'.preview.png'))
        growth={key:round(cycles[-1]['adapter'][key]+cycles[-1]['adapter'][swap]-cycles[0]['adapter'][key]-cycles[0]['adapter'][swap],3)
                for key,swap in (('Rss','Swap'),('Pss','SwapPss'))}
        for _ in range(2):
            extra=MCP(app.env);extra.rpc('tools/list',{});extras.append(extra)
        time.sleep(.2)
        aggregate=sample(app.process.pid)['Pss']+sum(sample(c.process.pid)['Pss'] for c in [client,*extras])
        result={'idle_adapter':idle,'cycles':cycles,'adapter_growth_MiB':growth,'three_adapters_and_editor_Pss_MiB':round(aggregate,3),'preview_files':len(paths)}
        report['runs'].append(result)
        print(json.dumps({'run':run,'idle':idle,'last':cycles[-1],'growth':growth,'three_adapters_and_editor_Pss':round(aggregate,3)}),flush=True)
    finally:
        for extra in extras:extra.close()
        client.close();app.close()
    assert all(not p.exists() for p in paths)
Path('build/mcp-resources.json').write_text(json.dumps(report,indent=2)+'\n')
assert all(r['idle_adapter']['Rss']<40 for r in report['runs'])
assert all(v<=5 for r in report['runs'] for v in r['adapter_growth_MiB'].values())
assert all(r['preview_files']==1 for r in report['runs'])
