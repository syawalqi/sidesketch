"""Run the same navigation stages on saved feature-rich native-2 pages."""
import argparse,json,os,sys
from pathlib import Path
from stress import run_process,write_json

def study(args):
    source=json.loads(args.resources.read_text());root=args.output.parent/(args.output.stem+'-artifacts');root.mkdir(parents=True,exist_ok=True)
    fixtures=args.resources.parent/(args.resources.stem+'-artifacts');report={'jobs':[]}
    if args.resume and args.output.exists():report=json.loads(args.output.read_text())
    for case in ('real','10000','20000'):
        for run in range(3):
            fixture=fixtures/f'{case}-{run}-html.saved.ldv.json';count=len(json.loads(fixture.read_text())['objects'])
            binary='build/test-navigation-stress20k' if case=='20000' else 'build/test-navigation-ui'
            key=f'{case}-{run}'
            if any(j['key']==key for j in report['jobs']):continue
            out=root/(key+'.json');print('Start rich '+key,flush=True)
            execution=run_process([sys.executable,'tests/fullscreen_ui.py',str(fixture),'--x','-1408','--y','0','--zoom','1','--output',str(out)],os.environ|{'SIDESKETCH_FULLSCREEN_BIN':binary},out.with_suffix('.log'),105)
            data=json.loads(out.read_text()) if out.exists() else []
            valid=len(data)==7 and all(d['objects']==count and d['raster_MiB']<=32 for d in data)
            report['jobs'].append({'key':key,'case':case,'run':run,**execution,'status':'complete' if valid and execution['returncode']==0 else 'error','data':data});write_json(args.output,report);print('Finish rich '+key+': '+report['jobs'][-1]['status'],flush=True)
    write_json(args.output,report)

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('resources',type=Path);p.add_argument('--output',type=Path,required=True);p.add_argument('--resume',action='store_true');study(p.parse_args())
