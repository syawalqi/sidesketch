"""Compare offline export peaks using identical v1 input and PNG settings."""
import json
import os
from pathlib import Path
import subprocess
import tempfile
import struct
import statistics

with tempfile.TemporaryDirectory(prefix='ss-export-resources-') as root:
    root=Path(root)
    scene={'version':1,'id':'resource-export','name':'Export workload','revision':1,
           'objects':[{'id':f's{i}','type':'rectangle','x':(i%40)*180,'y':(i//40)*130,
                       'w':150,'h':100,'label':f'Idea {i}'} for i in range(1000)]}
    source=root/'drawing.ldv.json';source.write_text(json.dumps(scene))
    results={}
    for name,binary in [('before','build/sidesketch-before'),('after','build/sidesketch')]:
        peaks=[]
        sizes=[]
        dimensions=[]
        for run in range(3):
            with (root/'stdout').open('w') as output:
                process=subprocess.Popen([str(Path(binary).resolve()),'export',str(source),'--format','png','--output',str(root/'export.png')],stdout=output,stderr=subprocess.PIPE)
                _,status,usage=os.wait4(process.pid,0);process.returncode=os.waitstatus_to_exitcode(status)
                error=process.stderr.read().decode();process.stderr.close()
                assert process.returncode==0,error
                peaks.append(round(usage.ru_maxrss/1024,2))
            png=root/'export.png'
            with png.open('rb') as file:
                header=file.read(24)
                assert header[:8]==b'\x89PNG\r\n\x1a\n'
                dimensions.append(list(struct.unpack('>II',header[16:24])))
            sizes.append(png.stat().st_size)
        results[name]={'peak_RSS_MiB':peaks,'dimensions':dimensions,'png_bytes':sizes}
    assert results['before']['dimensions']==results['after']['dimensions'],'Export dimensions changed'
    assert max(results['after']['peak_RSS_MiB'])<=max(results['before']['peak_RSS_MiB']),'Export peak increased'
    print(json.dumps(results,indent=2))
    Path('build/export-resources.json').write_text(json.dumps(results,indent=2))
