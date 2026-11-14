"""Real Unix-socket/CLI checks; all app data lives in temporary directories."""
import json
import os
from pathlib import Path
import socket
import shutil
import stat
import subprocess
import tempfile
import time
import unittest
from window import size_test_window

BIN=str(Path(os.environ.get('SIDESKETCH_TEST_BIN','build/sidesketch')).resolve())
SOCKET_DIR=Path(os.environ['XDG_RUNTIME_DIR'])/'sidesketch'

class Connection:
    def __init__(self,path):
        self.socket=socket.socket(socket.AF_UNIX)
        self.socket.settimeout(5)
        try:self.socket.connect(str(path))
        except BaseException:self.socket.close();raise
        self.file=self.socket.makefile('rwb')
    def request(self,**body):
        self.file.write((json.dumps({'id':'test',**body})+'\n').encode());self.file.flush()
        return self.read()
    def read(self):
        line=self.file.readline()
        if not line: raise EOFError('bridge disconnected')
        return json.loads(line)
    def close(self):
        self.file.close();self.socket.close()

class RunningApp:
    def __init__(self,runtime=None,drawing=None,binary=None,observe_start=None,startup_timeout=5,editor=True):
        self.temp=tempfile.TemporaryDirectory(prefix='ld-integration-')
        self.root=Path(self.temp.name)
        self.env=os.environ|{'XDG_CONFIG_HOME':str(self.root/'config'),'XDG_DATA_HOME':str(self.root/'data')}
        self.socket_dir=SOCKET_DIR if runtime is None else Path(runtime)/'sidesketch'
        if runtime is not None:self.env['XDG_RUNTIME_DIR']=str(runtime)
        self.log=open(self.root/'stderr','w+')
        self.binary=str(Path(binary or BIN).resolve())
        args=[self.binary]
        if drawing is not None:
            copy=self.root/'workload.ldv.json'
            shutil.copyfile(drawing,copy)
            args.append(str(copy))
        elif editor:
            args.append('--new')
        self.process=subprocess.Popen(args,env=self.env,stdout=subprocess.DEVNULL,stderr=self.log)
        self.path=None
        if observe_start:observe_start(self)
        deadline=time.monotonic()+startup_timeout
        while time.monotonic()<deadline:
            if self.process.poll() is not None:
                self.log.seek(0);raise RuntimeError(self.log.read())
            for path in self.socket_dir.glob('*.sock'):
                c=None
                try:
                    c=Connection(path)
                    r=c.request(method='state',compact=True)
                    if r['result']['pid']==self.process.pid:
                        self.path=path;self.initial=r['result'];break
                except (OSError,EOFError,KeyError): pass
                finally:
                    if c is not None:c.close()
            if self.path:break
            time.sleep(.05)
        if not self.path: self.close();raise RuntimeError('No desktop socket')
        size_test_window(self.process.pid)
        self.connection=Connection(self.path)
        self.session=self.initial['session']
        time.sleep(.2)
    def state(self):return self.connection.request(method='state')['result']
    def apply(self,commands,**overrides):
        state=self.state()
        return self.connection.request(method='apply',document=state['id'],generation=state['generation'],commands=commands,**overrides)
    def cli(self,*args,input=None):
        monitor=getattr(self,'memory_monitor',None)
        if monitor:
            command=[self.binary,'bridge',*args,'--session',self.session]
            process=subprocess.Popen(command,stdin=subprocess.PIPE if input is not None else None,
                                     stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True,env=self.env)
            monitor.add(process.pid)
            try:
                out,err=process.communicate(input=input,timeout=15)
            except BaseException:
                process.kill();process.communicate();raise
            return subprocess.CompletedProcess(command,process.returncode,out,err)
        return subprocess.run([self.binary,'bridge',*args,'--session',self.session],input=input,text=True,capture_output=True,timeout=15,env=self.env)
    def close(self):
        if hasattr(self,'connection'):self.connection.close()
        if self.process.poll() is None:
            self.process.terminate()
            try:self.process.wait(timeout=5)
            except subprocess.TimeoutExpired:self.process.kill();self.process.wait()
        if self.path and self.path.exists():self.path.unlink()
        self.log.close();self.temp.cleanup()

class BridgeTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):cls.app=RunningApp()
    @classmethod
    def tearDownClass(cls):
        preview=getattr(cls.app,'preview_path',None)
        cls.app.close()
        if preview is not None:assert not preview.exists(),'Preview was not cleaned up'
    def create(self,id,**fields):
        r=self.app.apply([{'op':'create','shape':{'id':id,'type':'rectangle','x':100,'y':100,'w':160,'h':100,**fields}}])
        self.assertTrue(r['ok'],r)
        return next(s for s in r['result']['objects'] if s['id']==id)
    def test_01_private_socket(self):
        self.assertEqual(stat.S_IMODE(self.app.path.stat().st_mode),0o600)
        self.assertEqual(stat.S_IMODE(SOCKET_DIR.stat().st_mode),0o700)
        self.assertEqual(self.app.state()['version'],1)
    def test_02_atomic_failure(self):
        self.create('atomic')
        rev=self.app.state()['revision']
        r=self.app.apply([{'op':'move','id':'atomic','dx':42,'expected_revision':1},{'op':'delete','id':'missing','expected_revision':1}])
        self.assertFalse(r['ok'])
        st=self.app.state();self.assertEqual(st['revision'],rev)
        self.assertEqual(next(s for s in st['objects'] if s['id']=='atomic')['x'],100)
    def test_03_revision_and_generation(self):
        obj=self.create('revision')
        r=self.app.apply([{'op':'move','id':obj['id'],'dx':10,'expected_revision':obj['revision']}]);self.assertTrue(r['ok'])
        r=self.app.apply([{'op':'move','id':obj['id'],'dx':10,'expected_revision':obj['revision']}]);self.assertEqual(r['code'],'CONFLICT')
        st=self.app.state();r=self.app.connection.request(method='apply',document=st['id'],generation=999,commands=[])
        self.assertEqual(r['code'],'DRAWING_CHANGED')
        r=self.app.apply([{'op':'delete','id':obj['id']}]);self.assertEqual(r['code'],'CONFLICT')
    def test_04_watch_deltas_and_reconnect(self):
        watch=Connection(self.app.path);r=watch.request(method='watch');self.assertTrue(r['ok'])
        self.create('watched',label='Live')
        for _ in range(10):
            event=watch.read()
            if event.get('event')=='changed':break
        self.assertEqual(event['actor'],'agent')
        self.assertEqual(event['created'][0]['id'],'watched')
        watch.close();watch=Connection(self.app.path)
        r=watch.request(method='watch');self.assertIn('watched',[s['id'] for s in r['result']['objects']]);watch.close()
    def test_05_utf8_partial_frames_and_malformed(self):
        c=Connection(self.app.path);payload=json.dumps({'id':'u','method':'find','label':'café'},ensure_ascii=False).encode()+b'\n';cut=payload.index('é'.encode())+1
        c.socket.sendall(payload[:cut]);time.sleep(.02);c.socket.sendall(payload[cut:]);self.assertTrue(c.read()['ok'])
        c.socket.sendall(b'not json\n');self.assertFalse(c.read()['ok']);self.assertTrue(c.request(method='state')['ok']);c.close()
    def test_06_oversized_disconnect(self):
        c=Connection(self.app.path)
        try:c.socket.sendall(b'x'*(256*1024+1));self.assertEqual(c.socket.recv(1),b'')
        except ConnectionResetError:pass
        c.close();self.assertTrue(self.app.connection.request(method='state')['ok'])
    def test_07_cli_stream_find_undo(self):
        commands='\n'.join(json.dumps(c) for c in [{'op':'create','shape':{'id':'cli','type':'ellipse','label':'Find Me','x':20,'y':30,'w':80,'h':80}},{'op':'move','id':'cli','dx':22}])+'\n'
        r=self.app.cli('apply','--actor','integration',input=commands);self.assertEqual(r.returncode,0,r.stderr)
        replies=[json.loads(l) for l in r.stdout.splitlines()];self.assertEqual(len(replies),2)
        r=self.app.cli('find','--label','find me');self.assertEqual(json.loads(r.stdout)['result'][0]['x'],42)
        self.assertEqual(self.app.cli('undo').returncode,0)
        self.assertEqual(self.app.cli('redo').returncode,0)
    def test_08_autosave_and_offline_export(self):
        self.create('saved',label='Saved drawing');time.sleep(.7)
        st=self.app.state();self.assertFalse(st['dirty']);self.assertTrue(Path(st['path']).exists())
        doc=json.loads(Path(st['path']).read_text());self.assertIn('saved',[s['id'] for s in doc['objects']])
    def test_09_multiple_sessions(self):
        second=RunningApp()
        try:
            r=subprocess.run([BIN,'bridge','state'],text=True,capture_output=True,timeout=10)
            self.assertNotEqual(r.returncode,0);self.assertIn('Multiple sessions',r.stderr)
            self.assertEqual(self.app.cli('state').returncode,0)
        finally:second.close()
    def test_10_invalid_geometry_keeps_state(self):
        rev=self.app.state()['revision']
        r=self.app.apply([{'op':'create','shape':{'type':'ellipse','x':1000001}}]);self.assertFalse(r['ok']);self.assertEqual(self.app.state()['revision'],rev)

    def test_11_compact_pages_filters_and_facts(self):
        self.create('facts',label='A word far too long for this tiny box',w=24,h=12)
        summary=self.app.cli('state','--compact');self.assertEqual(summary.returncode,0,summary.stderr)
        st=json.loads(summary.stdout);self.assertEqual(st['objects'],[]);self.assertGreater(st['object_count'],0)
        page=self.app.connection.request(method='state',offset=0,limit=2,facts=True)
        self.assertTrue(page['ok']);self.assertEqual(len(page['result']['objects']),2)
        self.assertIn('render',page['result']['objects'][0]);self.assertGreaterEqual(page['result']['next_offset'],2)
        found=self.app.cli('find','--id','facts','--facts');self.assertEqual(found.returncode,0,found.stderr)
        fact=json.loads(found.stdout)['result'][0]['render'];self.assertTrue(fact['overflow']);self.assertFalse(fact['ellipsized'])
        self.assertGreaterEqual(fact['effective_font_size'],10)
        stale=self.app.connection.request(method='state',offset=2,limit=2,expected_document_revision=-1)
        self.assertEqual(stale['code'],'CONFLICT')
        self.assertEqual(self.app.cli('find','--help').returncode,0)
        self.assertEqual(self.app.cli('capabilities').returncode,0)
        current=self.app.state()
        pinned=self.app.cli('state','--document',current['id'],'--generation',str(current['generation']),'--revision',str(current['revision']),'--limit','1')
        self.assertEqual(pinned.returncode,0,pinned.stderr);self.assertEqual(len(json.loads(pinned.stdout)['objects']),1)
        switched=self.app.cli('state','--document','wrong','--generation','0','--limit','1')
        self.assertNotEqual(switched.returncode,0);self.assertEqual(json.loads(switched.stdout)['code'],'DRAWING_CHANGED')
        self.assertEqual(self.app.cli('find','tiny box').returncode,0)
    def test_12_multiline_dry_run_and_error_index(self):
        cmd={'op':'create','shape':{'id':'multiline','type':'rectangle','label':'quoted "text" and slash \\ end'}}
        before=self.app.state()['revision']
        result=self.app.cli('apply','--compact','--dry-run',input=json.dumps(cmd,indent=2))
        self.assertEqual(result.returncode,0,result.stderr);self.assertEqual(self.app.state()['revision'],before)
        result=self.app.cli('apply','--compact',input=json.dumps(cmd,indent=2))
        self.assertEqual(result.returncode,0,result.stderr);self.assertEqual(json.loads(result.stdout)['result']['objects'],[])
        failed=self.app.apply([{'op':'move','id':'multiline','dx':12,'expected_revision':next(o['revision'] for o in self.app.state()['objects'] if o['id']=='multiline')},{'op':'delete','id':'absent','expected_revision':1}])
        self.assertFalse(failed['ok']);self.assertEqual(failed['command_index'],1)
        found=self.app.cli('find','--id','multiline');self.assertEqual(json.loads(found.stdout)['result'][0]['x'],0)
        st=self.app.state();mrev=next(o['revision'] for o in st['objects'] if o['id']=='multiline')
        for bad in ({'dx':'bad'},{'dy':None}):
            rejected=self.app.apply([{'op':'move','id':'multiline','dx':12,'expected_revision':mrev},{'op':'move','id':'multiline','expected_revision':mrev,**bad}])
            self.assertFalse(rejected['ok']);self.assertEqual(rejected['command_index'],1)
            after=self.app.state();self.assertEqual(after['revision'],st['revision'])
            obj=next(o for o in after['objects'] if o['id']=='multiline')
            self.assertEqual((obj['x'],obj['y'],obj['revision']),(0,0,mrev))
    def test_13_watch_undo_order_and_authors(self):
        self.app.apply([{'op':'create','shape':{'id':'order-'+letter,'type':'rectangle'}} for letter in 'ABC'])
        watch=Connection(self.app.path)
        try:
            state=watch.request(method='watch')['result'];ordered=state['objects']
            def changed():
                for _ in range(30):
                    event=watch.read()
                    if event.get('event')=='changed':return event
                self.fail('No changed event')
            def consume(event):
                nonlocal ordered
                changed_objects=event['created']+event['updated']
                removed=set(event['deleted'])|{o['id'] for o in changed_objects}
                ordered=[o for o in ordered if o['id'] not in removed]
                for o in sorted(changed_objects,key=lambda o:o['_index']):ordered.insert(o['_index'],o)
                self.assertEqual([o['id'] for o in ordered],[o['id'] for o in self.app.state()['objects']])
            obj=next(o for o in state['objects'] if o['id']=='order-B')
            self.app.apply([{'op':'delete','id':'order-B','expected_revision':obj['revision']}],actor='original-author')
            consume(changed());self.assertEqual(self.app.cli('undo','--actor','undo-invoker').returncode,0)
            event=changed();self.assertEqual(event['actor'],'undo-invoker');self.assertEqual(event['transaction_actor'],'original-author');consume(event)
            history=self.app.cli('history');self.assertEqual(history.returncode,0,history.stderr)
            self.assertIn('original-author',[h['actor'] for h in json.loads(history.stdout)['result']])
        finally:watch.close()
    def test_14_live_exports_viewport_and_preview_cleanup(self):
        output=self.app.root/'live.svg'
        result=self.app.cli('export','--output',str(output),'--theme','light','--background','canvas','--frame','--title','Live')
        self.assertEqual(result.returncode,0,result.stderr);self.assertIn('<svg',output.read_text())
        result=self.app.cli('render','--viewport');self.assertEqual(result.returncode,0,result.stderr)
        first=json.loads(result.stdout)['result'];self.assertLessEqual(first['width']*first['height'],1000000)
        path=Path(first['path']);self.assertTrue(path.exists());self.assertEqual(stat.S_IMODE(path.stat().st_mode),0o600)
        result=self.app.cli('render','--id','facts');self.assertEqual(json.loads(result.stdout)['result']['path'],str(path))
        self.app.preview_path=path
        state=self.app.state();zoom=state['zoom']
        result=self.app.cli('highlight','--id','facts','--compact');self.assertEqual(result.returncode,0,result.stderr)
        self.assertEqual(self.app.state()['zoom'],zoom)
        self.assertEqual(self.app.cli('viewport','--id','facts','--compact').returncode,0)
        self.assertEqual(self.app.cli('save','--compact').returncode,0)
        self.assertFalse(self.app.state()['dirty'])
    def test_15_style_and_raster_limits(self):
        self.create('big-render',w=100000,h=100000,label='Large',fill='#ffffff',fill_opacity=1,text_color='auto',font_size=18,bold=True)
        result=self.app.cli('render');self.assertEqual(result.returncode,0,result.stderr)
        image=json.loads(result.stdout)['result'];self.assertLessEqual(image['width']*image['height'],1000000)
        bad=self.app.apply([{'op':'create','shape':{'type':'rectangle','fill_opacity':2}}]);self.assertFalse(bad['ok'])

    def test_16_full_stream_preserves_output_and_revisions(self):
        label='quotes " and slash \\ , } ] { [ "result": true'
        commands=[{'op':'create','shape':{'id':'full-stream','type':'pen',
                    'label':label,'points':[[0,0],[20,10]]}},
                  {'op':'move','id':'full-stream','dx':3},
                  {'op':'move','id':'full-stream','dx':4}]
        reply=self.app.cli('apply',input='\n'.join(map(json.dumps,commands)))
        self.assertEqual(reply.returncode,0,reply.stderr)
        results=[json.loads(line) for line in reply.stdout.splitlines()]
        self.assertEqual(len(results),3)
        for i,result in enumerate(results):
            self.assertTrue(result['ok'],result)
            obj=next(o for o in result['result']['objects'] if o['id']=='full-stream')
            dx=[0,3,7][i]
            self.assertEqual(obj['points'],[[dx,0],[20+dx,10]])
            self.assertEqual(obj['label'],label)
            self.assertEqual(obj['x'],dx)
        state_reply=self.app.cli('state')
        self.assertEqual(state_reply.returncode,0,state_reply.stderr)
        state=json.loads(state_reply.stdout)
        obj=next(o for o in state['objects'] if o['id']=='full-stream')
        self.assertEqual(obj['points'],[[7,0],[27,10]])
        self.assertEqual(obj['label'],label)

    def test_16_compact_stream_keeps_conflicts(self):
        process=subprocess.Popen([BIN,'bridge','apply','--session',self.app.session,'--compact'],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True,env=self.app.env)
        try:
            process.stdin.write(json.dumps({'op':'create','shape':{'id':'stream-guard','type':'rectangle','label':'original'}})+'\n');process.stdin.flush()
            first=json.loads(process.stdout.readline());self.assertTrue(first['ok'],first)
            obj=next(o for o in self.app.state()['objects'] if o['id']=='stream-guard')
            result=self.app.apply([{'op':'update','id':'stream-guard','expected_revision':obj['revision'],'changes':{'label':'human change'}}],actor='human')
            self.assertTrue(result['ok'])
            process.stdin.write(json.dumps({'op':'update','id':'stream-guard','changes':{'label':'stale stream'}})+'\n');process.stdin.flush()
            reply=json.loads(process.stdout.readline());self.assertFalse(reply['ok']);self.assertEqual(reply['code'],'CONFLICT')
            process.stdin.close();self.assertEqual(process.wait(timeout=5),1)
            self.assertEqual(next(o['label'] for o in self.app.state()['objects'] if o['id']=='stream-guard'),'human change')
        finally:
            if process.poll() is None:process.kill();process.wait()
            process.stdout.close();process.stderr.close()
            if not process.stdin.closed:process.stdin.close()
    def test_17_numeric_validation_and_regions(self):
        state=self.app.state()
        for key,value in [('scale',1e100),('columns',1e100),('limit',1e100)]:
            reply=self.app.connection.request(method='render',document=state['id'],generation=state['generation'],**{key:value})
            self.assertFalse(reply['ok'])
        target=self.app.root/'region.txt'
        result=self.app.cli('export','--format','text','--output',str(target),'--region','0','0','200','100')
        self.assertEqual(result.returncode,0,result.stderr);self.assertTrue(target.exists())
        self.assertEqual(subprocess.run([BIN,'bridge','--help'],capture_output=True).returncode,0)

    def test_18_stale_socket_cleanup_and_session_prefixes(self):
        with tempfile.TemporaryDirectory(prefix='ss-runtime-') as runtime:
            active=RunningApp(runtime)
            second=None
            try:
                directory=Path(runtime)/'sidesketch'
                dead=directory/'live-stale.sock'
                sock=socket.socket(socket.AF_UNIX);sock.bind(str(dead));sock.close()
                preview=Path(str(dead)+'.preview.png');preview.write_bytes(b'temporary preview')
                fresh=directory/'live-fresh.sock'
                sock=socket.socket(socket.AF_UNIX);sock.bind(str(fresh));sock.close()
                timestamp=time.time()-120;os.utime(dead,(timestamp,timestamp));os.utime(active.path,(timestamp,timestamp))
                second=RunningApp(runtime)
                self.assertFalse(dead.exists());self.assertFalse(preview.exists());self.assertTrue(fresh.exists());self.assertTrue(active.path.exists())
                result=subprocess.run([BIN,'bridge','state','--compact','--session',active.session[:8]],capture_output=True,text=True,env=active.env,timeout=10)
                self.assertEqual(result.returncode,0,result.stderr);self.assertEqual(json.loads(result.stdout)['session'],active.session)
                result=subprocess.run([BIN,'bridge','state','--session','Untitled'],capture_output=True,text=True,env=active.env,timeout=10)
                self.assertNotEqual(result.returncode,0);self.assertIn('Multiple sessions',result.stderr)
            finally:
                if second is not None:second.close()
                active.close()

    def test_19_region_search_uses_live_connector_geometry(self):
        commands=[{'op':'create','shape':{'id':'region-'+name,'type':'rectangle','x':x,'y':400,'w':100,'h':100}} for name,x in [('a',10),('b',300)]]
        commands.append({'op':'create','shape':{'id':'region-edge','type':'arrow','from':'region-a','to':'region-b','x':110,'y':450,'w':190,'h':0}})
        self.assertTrue(self.app.apply(commands)['ok'])
        objects={o['id']:o for o in self.app.state()['objects']}
        self.assertTrue(self.app.apply([{'op':'move','id':'region-'+name,'dy':500,'expected_revision':objects['region-'+name]['revision']} for name in ['a','b']])['ok'])
        result=self.app.cli('find','--type','arrow','--region','0','850','500','200')
        self.assertEqual(result.returncode,0,result.stderr)
        self.assertIn('region-edge',[o['id'] for o in json.loads(result.stdout)['result']])
        result=self.app.cli('find','--type','arrow','--region','0','350','500','200')
        self.assertNotIn('region-edge',[o['id'] for o in json.loads(result.stdout)['result']])

    def test_21_frozen_slow_clients(self):
        ids=[f'frozen-{i}' for i in range(240)]
        label='quoted " [ ] } \\ snow ☃ '+('x'*2000)
        for start in range(0,len(ids),40):
            commands=[{'op':'create','shape':{'id':id,'type':'rounded','label':label}} for id in ids[start:start+40]]
            self.assertTrue(self.app.apply(commands,compact=True)['ok'])
        slow=Connection(self.app.path)
        slow.socket.setsockopt(socket.SOL_SOCKET,socket.SO_RCVBUF,4096)
        try:
            before=self.app.state()
            slow.file.write((json.dumps({'id':'slow','method':'watch'})+'\n').encode());slow.file.flush()
            # A separate request is handled after the frozen response is queued.
            current=next(o for o in before['objects'] if o['id']==ids[0])
            changed=self.app.apply([{'op':'update','id':current['id'],'expected_revision':current['revision'],'changes':{'label':'new value'}}],compact=True)
            self.assertTrue(changed['ok'],changed)
            captured=slow.read()
            self.assertTrue(captured['ok'],captured)
            self.assertEqual(captured['result']['revision'],before['revision'])
            self.assertEqual(next(o['label'] for o in captured['result']['objects'] if o['id']==ids[0]),label)
            event=slow.read()
            self.assertEqual(event['event'],'changed')
            self.assertEqual(next(o['label'] for o in event['updated'] if o['id']==ids[0]),'new value')
        finally:slow.close()
        for _ in range(6):
            client=Connection(self.app.path)
            client.file.write(b'{"id":"drop","method":"state"}\n');client.file.flush();client.close()
        self.assertEqual(self.app.cli('state','--compact').returncode,0)
        state=self.app.state()
        self.assertTrue(self.app.apply([{'op':'delete','id':o['id'],'expected_revision':o['revision']} for o in state['objects'] if o['id'] in ids],compact=True)['ok'])

    def test_22_frames_agent_scope(self):
        def call(tool, **fields):
            state = self.app.state()
            canvas = dict(session=state['session'], document=state['id'],
                          generation=state['generation'], revision=state['revision'])
            result = self.app.connection.request(method='agent', tool=tool,
                                                  arguments=dict(canvas=canvas, **fields))
            self.assertTrue(result['ok'], result)
            return result['result']
        call('apply_edits', commands=[dict(op='create', shape=dict(
            id='agent-screen', type='frame', x=20000, y=0, w=500, h=900))])
        call('compose', items=[dict(id='agent-button', kind='button',
                                   screen='agent-screen', x=20020, y=20, label='Next')])
        result = call('inspect_canvas', scope=dict(kind='frame', id='agent-screen'), limit=200)
        self.assertEqual({s['id'] for s in result['objects']}, {'agent-screen', 'agent-button'})
        call('apply_edits', commands=[dict(op='update', id='agent-button', changes=dict(
            interaction=dict(action='navigate', target='agent-screen')))])
        call('apply_edits', commands=[dict(op='move', id='agent-screen', dx=40)])
        self.assertEqual(next(s for s in self.app.state()['objects'] if s['id']=='agent-button')['x'], 20060)
        call('apply_edits', commands=[
            dict(op='create', shape=dict(id='agent-overlap', type='frame', x=20040, y=0, w=500, h=900)),
            dict(op='create', shape=dict(id='overlap-label', type='text', screen='agent-overlap',
                                        x=20060, y=20, w=200, h=40, label='NONSCOPE'))])
        exported = self.app.root / 'frame-scope.txt'
        call('export_canvas', scope=dict(kind='frame', id='agent-screen'),
             format='text', output=str(exported))
        self.assertIn('Next', exported.read_text())
        self.assertNotIn('NONSCOPE', exported.read_text())
        call('save_canvas')
        offline = self.app.root / 'offline-frame.txt'
        offline_source = self.app.root / 'offline-source.ldv.json'
        shutil.copyfile(self.app.state()['path'], offline_source)
        subprocess.run([BIN, 'export', str(offline_source), '--id', 'agent-screen',
                        '--format', 'text', '--output', str(offline)], check=True, capture_output=True)
        self.assertIn('Next', offline.read_text())
        self.assertNotIn('NONSCOPE', offline.read_text())
        call('apply_edits', commands=[dict(op='unframe', id='agent-screen')])
        state=self.app.state()
        button=next(s for s in state['objects'] if s['id']=='agent-button')
        self.assertNotIn('screen', button)
        self.assertNotIn('interaction', button)

    def test_98_export_source_aliases(self):
        self.assertEqual(self.app.cli('save','--compact').returncode,0)
        source=Path(self.app.state()['path'])
        before=source.read_bytes()
        alias=self.app.root/'export-source-alias'
        alias.symlink_to(source.parent,target_is_directory=True)
        destination=alias/source.name
        for format in ('svg','png','text'):
            result=self.app.cli('export','--output',str(destination),'--format',format)
            self.assertNotEqual(result.returncode,0)
            self.assertIn('editable drawing',result.stdout+result.stderr)
            state=self.app.state()
            args={'canvas':{'session':state['session'],'document':state['id'],
                            'generation':state['generation'],'revision':state['revision']},
                  'output':str(destination),'format':format}
            result=subprocess.run([self.app.binary,'bridge','agent','export_canvas'],
                                  input=json.dumps(args),text=True,capture_output=True,
                                  env=self.app.env,timeout=5)
            self.assertNotEqual(result.returncode,0)
            self.assertIn('editable drawing',result.stdout+result.stderr)
            self.assertEqual(source.read_bytes(),before)
        offline=self.app.root/'offline-source.ldv.json'
        offline.write_bytes(before)
        offline_alias=self.app.root/'offline-alias'
        offline_alias.symlink_to(self.app.root,target_is_directory=True)
        for format in ('svg','png','text'):
            result=subprocess.run([self.app.binary,'export',str(offline),
                                   '--output',str(offline_alias/offline.name),'--format',format],
                                  text=True,capture_output=True,env=self.app.env,timeout=5)
            self.assertNotEqual(result.returncode,0)
            self.assertIn('editable drawing',result.stdout+result.stderr)
            self.assertEqual(offline.read_bytes(),before)

    def test_99_deep_zoom_and_scoped_focus(self):
        state=self.app.state()
        try:
            result=self.app.cli('viewport','--zoom','0.00001','--compact')
            self.assertEqual(result.returncode,0,result.stderr)
            self.assertEqual(json.loads(result.stdout)['result']['zoom'],0.00001)
            current=self.app.state()
            ref={'session':current['session'],'document':current['id'],
                 'generation':current['generation'],'revision':current['revision']}
            args={'canvas':ref,'scope':{'kind':'region','x':-900000,'y':-900000,'w':1800100,'h':1800100}}
            result=subprocess.run([self.app.binary,'bridge','agent','focus_canvas'],
                                  input=json.dumps(args),text=True,capture_output=True,
                                  env=self.app.env,timeout=5)
            self.assertEqual(result.returncode,0,result.stderr)
            focused=self.app.state()
            self.assertGreaterEqual(focused['zoom'],0.00001)
            self.assertLess(focused['zoom'],0.001)
            self.assertEqual(focused['revision'],state['revision'])
        finally:
            self.app.cli('viewport','--zoom',str(state['zoom']),
                         '--x',str(state['viewport']['x']),
                         '--y',str(state['viewport']['y']),'--compact')

class HomeBridgeTests(unittest.TestCase):
    def test_01_read_only_and_rejected_stay_on_home_then_apply_reveals(self):
        app=RunningApp(editor=False)
        try:
            self.assertTrue(app.initial['start_screen'])
            self.assertTrue(app.cli('capabilities').returncode==0)
            self.assertTrue(app.cli('find').returncode==0)
            out_svg=app.root/'home-ro.svg'
            self.assertEqual(app.cli('export','--output',str(out_svg),'--format','svg').returncode,0)
            self.assertTrue(out_svg.exists())
            self.assertTrue(app.state()['start_screen'])

            bad=app.apply([{'op':'move','id':'missing','dx':10,'expected_revision':1}])
            self.assertFalse(bad['ok'])
            self.assertTrue(app.state()['start_screen'])

            st=app.state()
            dry=app.connection.request(method='apply',document=st['id'],generation=st['generation'],
                                       commands=[{'op':'create','shape':{'id':'dry','type':'rectangle','x':10,'y':10,'w':80,'h':50}}],
                                       dry_run=True)
            self.assertTrue(dry['ok'],dry)
            self.assertTrue(app.state()['start_screen'])

            good=app.apply([{'op':'create','shape':{'id':'reveal1','type':'rectangle','x':40,'y':40,'w':180,'h':90,'label':'Home Reveal'}}])
            self.assertTrue(good['ok'],good)
            after=app.state()
            self.assertFalse(after['start_screen'])
            self.assertIn('reveal1',[s['id'] for s in after['objects']])
        finally:
            app.close()

    def test_02_focus_canvas_and_html_reveal_editor(self):
        app=RunningApp(editor=False)
        try:
            st=app.state()
            self.assertTrue(st['start_screen'])
            ref={'session':st['session'],'document':st['id'],'generation':st['generation'],'revision':st['revision']}
            dry_html={'canvas':ref,'page_id':'home-html','x':40,'y':40,'width':320,'dry_run':True,
                      'html':'<!doctype html><html><body><div>Dry</div></body></html>'}
            r=subprocess.run([app.binary,'bridge','agent','compose_html'],
                             input=json.dumps(dry_html),text=True,capture_output=True,env=app.env,timeout=10)
            self.assertEqual(r.returncode,0,r.stderr)
            self.assertTrue(app.state()['start_screen'])

            focus={'canvas':ref,'scope':{'kind':'region','x':0,'y':0,'w':400,'h':260}}
            r=subprocess.run([app.binary,'bridge','agent','focus_canvas'],
                             input=json.dumps(focus),text=True,capture_output=True,env=app.env,timeout=10)
            self.assertEqual(r.returncode,0,r.stderr)
            st2=app.state()
            self.assertFalse(st2['start_screen'])
            self.assertGreater(st2['zoom'],0.1)
        finally:
            app.close()

    def test_03_compose_html_and_detach_reveal_editor(self):
        app=RunningApp(editor=False)
        try:
            st=app.state()
            self.assertTrue(st['start_screen'])
            ref={'session':st['session'],'document':st['id'],'generation':st['generation'],'revision':st['revision']}
            real_html={'canvas':ref,'page_id':'home-html-live','x':40,'y':40,'width':320,
                       'html':'<!doctype html><html><body><div style="width:200px;height:60px;background:#335577">Live</div></body></html>'}
            r=subprocess.run([app.binary,'bridge','agent','compose_html'],
                             input=json.dumps(real_html),text=True,capture_output=True,env=app.env,timeout=10)
            self.assertEqual(r.returncode,0,r.stderr)
            self.assertFalse(app.state()['start_screen'])
        finally:
            app.close()

if __name__=='__main__':unittest.main(verbosity=2)
