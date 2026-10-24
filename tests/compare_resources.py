"""Enforce SideSketch's release resource gates against recorded, matched workloads."""
import json
from pathlib import Path
import statistics
import sys

before=json.loads(Path(sys.argv[1] if len(sys.argv)>1 else 'build/baseline-resources.json').read_text())
after=json.loads(Path(sys.argv[2] if len(sys.argv)>2 else 'build/after-resources.json').read_text())

def idle(report):
    samples=[sample for run in report['idle_runs'] for sample in run]
    return {key:statistics.median(sample.get(key,0) for sample in samples)
            for key in ['Rss','Pss','Swap','SwapPss']}

results={}
for name in ['idle','1000_shapes','1000_shapes_and_stroke','after_edit','after_undo_redo']:
    old=idle(before) if name=='idle' else before[name]
    new=idle(after) if name=='idle' else after[name]
    if name!='idle':assert old['canvas']==new['canvas'],f'{name}: mismatched canvas dimensions'
    rss_delta=round(new['Rss']+new.get('Swap',0)-old['Rss']-old.get('Swap',0),2)
    pss_delta=round(new['Pss']+new.get('SwapPss',0)-old['Pss']-old.get('SwapPss',0),2)
    assert rss_delta<=5 and pss_delta<=5,f'{name}: exceeded +5 MiB steady memory budget'
    result={'before':old,'after':new,'resident_plus_swap_delta_MiB':rss_delta,'proportional_plus_swap_delta_MiB':pss_delta}
    if name!='idle':
        peak_delta=round(new['Peak_Rss']-old['Peak_Rss'],2)
        assert peak_delta<=0,f'{name}: peak RSS increased by {peak_delta} MiB'
        result['peak_RSS_delta_MiB']=peak_delta
    results[name]=result
assert idle(after)['Rss']<80,'Idle RSS exceeds 80 MiB ceiling'
print(json.dumps(results,indent=2))
