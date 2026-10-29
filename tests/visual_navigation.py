"""Paired 0.4/0.5 unchanged-scene navigation; separate rich scene samples.

Run only after correctness/sanitizer builds finish (no concurrent UI workloads).
All failures and all stages are retained. No total RSS ceiling is imposed.
"""
import argparse,hashlib,json,os,statistics,sys
from pathlib import Path
from stress import make_fixture,write_json,run_process


def study(args):
    original=args.drawing.read_bytes();base=json.loads(original)
    root=args.output.parent/(args.output.stem+'-artifacts');root.mkdir(parents=True,exist_ok=True)
    binaries={tag:{case:Path('build/visual-before' if tag=='before' else 'build')/('test-navigation-stress20k' if case=='20000' else 'test-navigation-ui') for case in ('real','10000','20000')} for tag in ('before','after')}
    config={'source_sha256':hashlib.sha256(original).hexdigest(),'runs':3,'binaries':{str(p):hashlib.sha256(p.read_bytes()).hexdigest() for paths in binaries.values() for p in paths.values()}}
    report={'config':config,'jobs':[]}
    if args.resume and args.output.exists():
        report=json.loads(args.output.read_text());assert report['config']==config
    for case in ('real','10000','20000'):
        count=len(base['objects']) if case=='real' else int(case)
        fixture=root/(case+'.ldv.json');doc=make_fixture(base,count,'distributed');doc.pop('html_pages',None);doc['version']=2;write_json(fixture,doc)
        for run in range(3):
            for zoom in (.1,1):
                for tag in (('before','after') if run%2==0 else ('after','before')):
                    key=f'{case}-{run}-{zoom}-{tag}'
                    if any(j['key']==key for j in report['jobs']):continue
                    out=root/(key+'.json');print('Start '+key,flush=True)
                    execution=run_process([sys.executable,'tests/fullscreen_ui.py',str(fixture),'--zoom',str(zoom),'--output',str(out)],os.environ|{'SIDESKETCH_FULLSCREEN_BIN':str(binaries[tag][case])},out.with_suffix('.log'),105)
                    data=json.loads(out.read_text()) if out.exists() else []
                    valid=len(data)==7 and all(d['objects']==count and d['raster_MiB']<=32 for d in data)
                    report['jobs'].append({'key':key,'case':case,'run':run,'zoom':zoom,'variant':tag,**execution,'status':'complete' if valid and execution['returncode']==0 else 'error','data':data})
                    report['source_unchanged']=args.drawing.read_bytes()==original
                    write_json(args.output,report);print('Finish '+key+': '+report['jobs'][-1]['status'],flush=True)
    summary=[]
    for case in ('real','10000','20000'):
        for zoom in (.1,1):
            for stage in (0,1,4):
                row={'case':case,'zoom':zoom,'stage':stage}
                for tag in ('before','after'):
                    data=[j['data'][stage] for j in report['jobs'] if j['status']=='complete' and j['case']==case and j['zoom']==zoom and j['variant']==tag]
                    row[tag]={k:statistics.median(d[k] for d in data) for k in ('frame_interval_p95_ms','presentation_interval_p95_ms','cpu_percent_one_core','rss_MiB')}
                row['within_10percent']=all(row['after'][k]<=1.1*row['before'][k] for k in ('frame_interval_p95_ms','presentation_interval_p95_ms'));summary.append(row)
    report['summary']=summary;report['all_pan_gates']=all(r['within_10percent'] for r in summary)
    write_json(args.output,report)

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__);p.add_argument('drawing',type=Path);p.add_argument('--output',type=Path,required=True);p.add_argument('--resume',action='store_true');study(p.parse_args())
