"""Check that repeated live previews replace their file and retain bounded RAM."""
import json
from pathlib import Path
import time
from integration import RunningApp


def memory(app):
    values={}
    for line in Path(f'/proc/{app.process.pid}/smaps_rollup').read_text().splitlines():
        if line.startswith(('Rss:','Pss:','Swap:','SwapPss:')):
            values[line.split(':')[0]]=round(int(line.split()[1])/1024,2)
    return values

app=RunningApp()
try:
    commands=[{'op':'create','shape':{'id':f'p{i}','type':'rectangle','x':i%40*180,
              'y':i//40*130,'w':150,'h':100,'label':f'Preview {i}'}} for i in range(1000)]
    assert app.apply(commands)['ok']
    time.sleep(.7)
    before=memory(app)
    paths=set()
    for _ in range(8):
        result=app.cli('render')
        assert result.returncode==0,result.stderr
        reply=json.loads(result.stdout)['result']
        assert reply['width']*reply['height']<=1000000
        paths.add(reply['path'])
    time.sleep(.2)
    after=memory(app)
    assert len(paths)==1,'Previews accumulated multiple paths'
    delta=round(after['Rss']+after['Swap']-before['Rss']-before['Swap'],2)
    assert delta<=5,f'Previews retained {delta} MiB'
    report={'before':before,'after':after,'renders':8,'preview_paths':len(paths),'resident_plus_swap_delta_MiB':delta}
finally:
    app.close()
for path in paths:assert not Path(path).exists(),'Preview survived shutdown'
Path('build/preview-resources.json').write_text(json.dumps(report,indent=2))
print(json.dumps(report,indent=2))
