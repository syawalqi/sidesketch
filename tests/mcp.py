"""Exercise the native MCP server with JSON-RPC over real subprocess pipes."""
import base64
import copy
import json
import os
from pathlib import Path
import select
import signal
import socket
import struct
import subprocess
import tempfile
import threading
import time
import unittest
from integration import BIN, RunningApp

META={'io.modelcontextprotocol/protocolVersion':'2026-07-28',
      'io.modelcontextprotocol/clientInfo':{'name':'sidesketch-tests','version':'1'},
      'io.modelcontextprotocol/clientCapabilities':{}}

class MCP:
    def __init__(self,env=None,version='2025-11-25',observe_start=None):
        self.temp=tempfile.TemporaryDirectory(prefix='ss-mcp-')
        self.log=open(Path(self.temp.name)/'stderr','w+')
        self.process=subprocess.Popen([BIN,'mcp'],env=env,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=self.log)
        if observe_start:observe_start(self)
        self.buffer=b'';self.sequence=0;self.modern=version=='2026-07-28'
        if self.modern:
            result=self.rpc('server/discover',{})
            assert version in result['result']['supportedVersions'],result
        else:
            result=self.rpc('initialize',{'protocolVersion':version,'clientInfo':{'name':'tests','version':'1'},'capabilities':{}})
            assert result['result']['protocolVersion']==version,result
            self.write({'jsonrpc':'2.0','method':'notifications/initialized'})
    def write(self,body):
        self.process.stdin.write((json.dumps(body,ensure_ascii=False)+'\n').encode());self.process.stdin.flush()
    def read(self,timeout=15):
        deadline=time.monotonic()+timeout
        while b'\n' not in self.buffer:
            remaining=deadline-time.monotonic()
            if remaining<=0 or not select.select([self.process.stdout],[],[],max(0,remaining))[0]:
                raise TimeoutError('MCP response timed out')
            data=os.read(self.process.stdout.fileno(),65536)
            if not data:
                self.log.seek(0);raise EOFError(self.log.read())
            self.buffer+=data
            assert len(self.buffer)<=8*1024*1024
        line,self.buffer=self.buffer.split(b'\n',1)
        return json.loads(line)
    def rpc(self,method,params):
        self.sequence+=1;params=copy.deepcopy(params)
        if self.modern:params['_meta']=META
        self.write({'jsonrpc':'2.0','id':self.sequence,'method':method,'params':params})
        reply=self.read();assert reply['id']==self.sequence,reply
        return reply
    def call(self,tool,**args):return self.rpc('tools/call',{'name':tool,'arguments':args})
    def data(self,tool,**args):
        reply=self.call(tool,**args)
        assert 'error' not in reply,reply
        assert not reply['result']['isError'],reply
        return reply['result']['structuredContent']
    def close(self):
        if self.process.poll() is None:
            self.process.stdin.close()
            try:self.process.wait(timeout=5)
            except subprocess.TimeoutExpired:self.process.kill();self.process.wait();raise
        self.process.stdout.close()
        if self.process.stdin and not self.process.stdin.closed:self.process.stdin.close()
        self.log.seek(0);errors=self.log.read();self.log.close();self.temp.cleanup()
        assert not errors.strip(),errors

class ProtocolTests(unittest.TestCase):
    def test_01_versions_and_discovery_without_gui(self):
        with tempfile.TemporaryDirectory() as root:
            env=os.environ|{'XDG_RUNTIME_DIR':root,'DISPLAY':'','WAYLAND_DISPLAY':''}
            for version in ('2025-06-18','2025-11-25','2026-07-28'):
                client=MCP(env,version)
                try:
                    catalog=client.rpc('tools/list',{})['result']['tools']
                    self.assertEqual(len(catalog),17)
                    self.assertEqual(len({t['name'] for t in catalog}),17)
                    for tool in catalog:
                        self.assertFalse(tool['inputSchema']['additionalProperties'])
                    self.assertEqual(client.data('list_canvases')['items'],[])
                    self.assertFalse(client.rpc('tools/call',{'name':'list_canvases'})['result']['isError'])
                    bad=client.call('compose',canvas={},items=[])
                    self.assertTrue(bad['result']['isError'])
                    self.assertIn('required',bad['result']['structuredContent']['message'])
                    self.assertEqual(client.call('not_a_tool')['error']['code'],-32602)
                    self.assertEqual(client.rpc('unknown',{})['error']['code'],-32601)
                    self.assertFalse(client.rpc('ping',{}).get('error'))
                finally:client.close()
    def test_02_malformed_and_framing(self):
        client=MCP()
        try:
            client.process.stdin.write(b'not JSON\n');client.process.stdin.flush()
            self.assertEqual(client.read()['error']['code'],-32700)
            client.process.stdin.write(b'[]\n');client.process.stdin.flush()
            self.assertEqual(client.read()['error']['code'],-32600)
            body=json.dumps({'jsonrpc':'2.0','id':'split','method':'ping'}).encode()
            client.process.stdin.write(body[:12]);client.process.stdin.flush();time.sleep(.02)
            client.process.stdin.write(body[12:]+b'\n');client.process.stdin.flush()
            self.assertEqual(client.read()['id'],'split')
            client.process.stdin.write(b'x'*(256*1024+1));client.process.stdin.flush()
            self.assertEqual(client.read()['error']['code'],-32600)
            client.process.wait(timeout=5)
        finally:client.close()
    def test_03_cancel_and_eof_while_waiting(self):
        for eof in (False,True):
            with tempfile.TemporaryDirectory() as root:
                runtime=Path(root)/'sidesketch';runtime.mkdir(mode=0o700)
                session='aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa'
                server=socket.socket(socket.AF_UNIX);server.bind(str(runtime/f'live-{session}.sock'));server.listen()
                entered=threading.Event();received=[]
                def stalled():
                    connection,_=server.accept()
                    with connection:
                        received.append(connection.recv(65536));entered.set()
                        while connection.recv(4096):pass
                thread=threading.Thread(target=stalled,daemon=True);thread.start()
                client=MCP(os.environ|{'XDG_RUNTIME_DIR':root})
                try:
                    client.write({'jsonrpc':'2.0','id':'slow','method':'tools/call','params':{'name':'inspect_canvas','arguments':{'canvas':{'session':session,'document':'fake','generation':0,'revision':0}}}})
                    self.assertTrue(entered.wait(3))
                    if eof:
                        client.process.stdin.close();client.process.wait(timeout=3)
                    else:
                        client.write({'jsonrpc':'2.0','method':'notifications/cancelled','params':{'requestId':'slow'}})
                        self.assertEqual(client.rpc('ping',{})['result'],{})
                        time.sleep(.1)
                        self.assertEqual(len(client.rpc('tools/list',{})['result']['tools']),17)
                    thread.join(timeout=3);self.assertFalse(thread.is_alive());self.assertEqual(len(received),1)
                finally:client.close();server.close()

class CanvasTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):cls.app=RunningApp();cls.client=MCP(cls.app.env)
    @classmethod
    def tearDownClass(cls):cls.client.close();cls.app.close()
    def ref(self):
        s=self.app.state();return {'session':s['session'],'document':s['id'],'generation':s['generation'],'revision':s['revision']}
    def test_01_recipes_and_image(self):
        viewport=self.app.state()['viewport']
        reply=self.client.call('compose',canvas=self.ref(),items=[
            {'id':'submit','kind':'button','label':'Sign in'},
            {'id':'email','kind':'input','label':'Email','placeholder':'you@example.com'},
            {'id':'card','kind':'card','label':'Workspace','body':'A place for your ideas.'}],layout={'mode':'row','gap':24})
        self.assertFalse(reply['result']['isError'],reply)
        data=reply['result']['structuredContent'];self.assertEqual(data['canvas']['revision'],self.app.state()['revision'])
        image=next(c for c in reply['result']['content'] if c['type']=='image')
        png=base64.b64decode(image['data']);w,h=struct.unpack('>II',png[16:24]);self.assertLessEqual(w*h,1000000)
        Path('build/mcp-recipes.png').write_bytes(png)
        self.assertEqual(self.app.state()['viewport'],viewport)
        objects=self.app.state()['objects'];self.assertEqual(len(objects),7)
        self.assertFalse(data['warnings'],data['warnings'])
        self.assertEqual({o['parent'] for o in objects},{'submit','email','card'})
    def test_02_group_layout_and_shared_styles(self):
        data=self.client.data('arrange',canvas=self.ref(),targets=[{'group':x} for x in ('submit','email','card')],layout={'mode':'column','x':100,'y':40,'gap':16},include_image=False)
        groups={g['id']:g for g in data['groups']}
        self.assertEqual(groups['submit']['x'],100);self.assertEqual(groups['submit']['y'],40)
        self.assertEqual(groups['email']['y'],100)
        self.assertEqual(groups['card']['y'],192)
        before=self.app.state()['revision']
        data=self.client.data('style',canvas=self.ref(),targets=[{'group':'card'}],changes={'fill':'#ffffff','text_color':'#191e26'},include_image=False)
        self.assertEqual(data['canvas']['revision'],before+1)
        self.assertEqual(len(data['result']['revisions']),3)
    def test_03_conflicts_atomic_failure_and_dry_run(self):
        stale=self.ref();self.client.data('style',canvas=stale,targets=[{'id':'submit'}],changes={'bold':False},include_image=False)
        r=self.client.call('style',canvas=stale,targets=[{'id':'submit'}],changes={'bold':True},include_image=False)
        self.assertTrue(r['result']['isError']);self.assertEqual(r['result']['structuredContent']['code'],'CONFLICT')
        before=self.app.state()
        r=self.client.call('compose',canvas=self.ref(),items=[{'id':'valid','kind':'button'},{'id':'bad','kind':'input','h':1}],include_image=False)
        self.assertTrue(r['result']['isError']);self.assertEqual(self.app.state()['revision'],before['revision'])
        data=self.client.data('compose',canvas=self.ref(),items=[{'id':'dry','kind':'button'}],dry_run=True,include_image=False)
        self.assertFalse(data['committed']);self.assertEqual(self.app.state()['objects'],before['objects'])
        bad=copy.deepcopy(self.ref());bad['generation']+=1
        r=self.client.call('inspect_canvas',canvas=bad,include_image=False)
        self.assertEqual(r['result']['structuredContent']['code'],'DRAWING_CHANGED')
    def test_04_diagram_connectors_undo_redo(self):
        before=len(self.app.state()['objects'])
        self.client.data('compose',canvas=self.ref(),items=[
            {'id':'start','kind':'primitive','shape':{'type':'rounded','label':'Start','w':140,'h':60}},
            {'id':'decision','kind':'primitive','shape':{'type':'diamond','label':'Ready?','w':140,'h':100}},
            {'id':'flow','kind':'primitive','shape':{'type':'arrow','from':'start','to':'decision'}}],layout={'mode':'row','gap':100},include_image=False)
        self.assertEqual(len(self.app.state()['objects']),before+3)
        edge=next(o for o in self.app.state()['objects'] if o['id']=='flow');self.assertEqual(edge['from'],'start')
        self.client.data('undo',canvas=self.ref(),include_image=False);self.assertEqual(len(self.app.state()['objects']),before)
        self.client.data('redo',canvas=self.ref(),include_image=False);self.assertEqual(len(self.app.state()['objects']),before+3)
        history=self.client.data('get_history',canvas=self.ref());self.assertTrue(history['items'])
    def test_05_scopes_pages_exports_and_cli(self):
        stale=self.ref()
        page=self.client.data('inspect_canvas',canvas=stale,limit=2,include_image=False)
        self.assertEqual(len(page['objects']),2);self.assertEqual(page['next_offset'],2)
        page2=self.client.data('inspect_canvas',canvas=page['canvas'],offset=2,limit=2,include_image=False)
        self.assertEqual(len(page2['objects']),2)
        group=self.client.data('inspect_canvas',canvas=self.ref(),scope={'kind':'group','id':'email'},include_image=False)
        self.assertEqual(len(group['objects']),3)
        self.client.data('focus_canvas',canvas=self.ref(),scope={'kind':'group','id':'email'},include_image=False)
        for format in ('png','svg','text'):
            path=self.app.root/f'mcp.{format}'
            self.client.data('export_canvas',canvas=self.ref(),output=str(path),format=format,include_image=False)
            self.assertTrue(path.exists())
        self.client.data('save_canvas',canvas=self.ref(),include_image=False)
        self.assertFalse(self.app.state()['dirty'])
        result=subprocess.run([BIN,'bridge','inspect'],input=json.dumps({'canvas':self.ref(),'include_image':False}),text=True,capture_output=True,env=self.app.env)
        self.assertEqual(result.returncode,0,result.stderr);self.assertEqual(json.loads(result.stdout)['canvas'],self.ref())
    def test_06_overflow_unsafe_targets_and_expansion(self):
        self.client.data('compose',canvas=self.ref(),items=[{'id':'tiny','kind':'button','label':'A very long label that cannot fit','w':20,'h':20}],include_image=False)
        inspected=self.client.data('inspect_canvas',canvas=self.ref(),scope={'kind':'object','id':'tiny'},include_image=False)
        self.assertTrue(inspected['warnings'])
        before=self.app.state()['revision']
        for targets in ([{'group':'email'},{'id':'email/value'}],[{'id':'flow'}]):
            r=self.client.call('arrange',canvas=self.ref(),targets=targets,layout={'mode':'row'},include_image=False)
            self.assertTrue(r['result']['isError']);self.assertEqual(self.app.state()['revision'],before)
        r=self.client.call('compose',canvas=self.ref(),items=[{'id':f'large-{i}','kind':'card'} for i in range(334)],include_image=False)
        self.assertTrue(r['result']['isError']);self.assertEqual(self.app.state()['revision'],before)
        r=self.client.call('compose',canvas=self.ref(),items=[{'id':f'bytes-{i}','kind':'card','body':'x'*1000} for i in range(150)],include_image=False)
        self.assertTrue(r['result']['isError']);self.assertIn('256 KiB',r['result']['structuredContent']['message']);self.assertEqual(self.app.state()['revision'],before)
    def test_07_grid_alignment_distribution_and_skin(self):
        self.client.data('compose',canvas=self.ref(),items=[
            {'id':'grid-a','kind':'primitive','shape':{'type':'rectangle','w':30,'h':40}},
            {'id':'grid-b','kind':'primitive','shape':{'type':'rectangle','w':40,'h':50}},
            {'id':'grid-c','kind':'primitive','shape':{'type':'rectangle','w':30,'h':40}}],layout={'mode':'grid','columns':2,'x':30,'y':40,'gap':10},include_image=False)
        def positions():return {o['id']:o for o in self.app.state()['objects'] if o['id'].startswith('grid-')}
        p=positions();self.assertEqual([(p[k]['x'],p[k]['y']) for k in ('grid-a','grid-b','grid-c')],[(30,40),(80,40),(30,100)])
        targets=[{'id':'grid-'+k} for k in 'abc']
        self.client.data('arrange',canvas=self.ref(),targets=targets,layout={'mode':'align','axis':'x','alignment':'end'},include_image=False)
        p=positions();self.assertEqual({p[k]['x']+p[k]['w'] for k in p},{120})
        self.client.data('arrange',canvas=self.ref(),targets=targets,layout={'mode':'row','x':0,'y':0,'gap':20},include_image=False)
        self.client.data('apply_edits',canvas=self.ref(),commands=[{'op':'move','id':'grid-b','dx':5}],include_image=False)
        self.client.data('arrange',canvas=self.ref(),targets=targets,layout={'mode':'distribute','axis':'x'},include_image=False)
        p=positions();self.assertEqual([p['grid-'+k]['x'] for k in 'abc'],[0,50,110])
        self.client.data('compose',canvas=self.ref(),items=[{'id':'white-card','kind':'card','style':{'fill':'#ffffff'}}],include_image=False)
        facts=self.client.data('inspect_canvas',canvas=self.ref(),scope={'kind':'group','id':'white-card'},include_image=False)
        text=[o for o in facts['objects'] if o['type']=='text']
        self.assertEqual({o['render']['text_color'] for o in text},{'#191e26'})
        self.assertFalse(facts['warnings'])
        self.client.data('compose',canvas=self.ref(),items=[{'id':'dark-button','kind':'button','style':{'fill':'#191e26'}}],include_image=False)
        facts=self.client.data('inspect_canvas',canvas=self.ref(),scope={'kind':'object','id':'dark-button'},include_image=False)
        self.assertEqual(facts['objects'][0]['render']['text_color'],'#edf2f8')
    def test_08_stale_pages_and_noop(self):
        old=self.ref()
        self.client.data('apply_edits',canvas=old,commands=[{'op':'move','id':'grid-a','dx':1}],include_image=False)
        result=self.client.call('inspect_canvas',canvas=old,offset=1,include_image=False)
        self.assertEqual(result['result']['structuredContent']['code'],'CONFLICT')
        refreshed=self.client.data('inspect_canvas',canvas=old,include_image=False)
        self.assertEqual(refreshed['canvas'],self.ref())
        result=self.client.data('apply_edits',canvas=self.ref(),commands=[],include_image=False)
        self.assertFalse(result['changed'])
    def test_09_create_separate_canvas(self):
        original=self.app.state()['id']
        created=self.client.data('create_canvas',name='MCP isolated canvas')
        try:
            self.assertNotEqual(created['canvas']['session'],self.ref()['session'])
            inspection=self.client.data('inspect_canvas',canvas=created['canvas'],include_image=False)
            self.assertEqual(inspection['object_count'],0)
            self.assertEqual(inspection['name'],'MCP isolated canvas')
            self.assertEqual(self.app.state()['id'],original)
        finally:os.kill(created['pid'],signal.SIGTERM)
    def test_10_revision_tracking_inside_batches(self):
        self.client.data('apply_edits',canvas=self.ref(),commands=[
            {'op':'create','shape':{'id':'batch-id','type':'rectangle','revision':5}},
            {'op':'move','id':'batch-id','dx':10}],include_image=False)
        self.assertEqual(next(o for o in self.app.state()['objects'] if o['id']=='batch-id')['x'],10)
        self.client.data('apply_edits',canvas=self.ref(),commands=[
            {'op':'delete','id':'batch-id'},
            {'op':'create','shape':{'id':'batch-id','type':'ellipse'}},
            {'op':'move','id':'batch-id','dx':20}],include_image=False)
        self.assertEqual(next(o for o in self.app.state()['objects'] if o['id']=='batch-id')['x'],20)

if __name__=='__main__':unittest.main(verbosity=2)
