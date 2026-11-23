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

EXPECTED_TOOLS={
    'compose_html','inspect_html','detach_html',
    'list_canvases','create_canvas','open_canvas',
    'inspect_canvas','apply_edits','compose','arrange','style',
    'get_history','undo','redo','save_canvas','export_canvas','focus_canvas',
    'start_preview','activate_preview_control','preview_back','exit_preview',
}

class ProtocolTests(unittest.TestCase):
    def test_01_versions_and_discovery_without_gui(self):
        with tempfile.TemporaryDirectory() as root:
            env=os.environ|{'XDG_RUNTIME_DIR':root,'DISPLAY':'','WAYLAND_DISPLAY':''}
            for version in ('2025-06-18','2025-11-25','2026-07-28'):
                client=MCP(env,version)
                try:
                    catalog=client.rpc('tools/list',{})['result']['tools']
                    self.assertEqual({t['name'] for t in catalog},EXPECTED_TOOLS)
                    self.assertEqual(len(catalog),len(EXPECTED_TOOLS))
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
                        self.assertEqual({t['name'] for t in client.rpc('tools/list',{})['result']['tools']},EXPECTED_TOOLS)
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
    def test_11_native_preview_tools_mcp_and_cli(self):
        # Build scratch A -> B -> C prototype with Back control on C and passive text on A
        self.client.data('apply_edits',canvas=self.ref(),commands=[
            {'op':'create','shape':{'id':'pv-a','type':'frame','label':'Screen A','x':5000,'y':0,'w':390,'h':844,'prototype_start':True}},
            {'op':'create','shape':{'id':'pv-b','type':'frame','label':'Screen B','x':5500,'y':0,'w':390,'h':1400}},
            {'op':'create','shape':{'id':'pv-c','type':'frame','label':'Screen C','x':6000,'y':0,'w':390,'h':844}},
            {'op':'create','shape':{'id':'pv-a-next','type':'rounded','label':'Go B','screen':'pv-a','x':5040,'y':120,'w':160,'h':44,'interaction':{'action':'navigate','target':'pv-b'}}},
            {'op':'create','shape':{'id':'pv-a-plain','type':'text','label':'Passive','screen':'pv-a','x':5040,'y':200,'w':160,'h':30}},
            {'op':'create','shape':{'id':'pv-b-next','type':'rounded','label':'Go C','screen':'pv-b','x':5540,'y':120,'w':160,'h':44,'interaction':{'action':'navigate','target':'pv-c'}}},
            {'op':'create','shape':{'id':'pv-c-back','type':'rounded','label':'Back','screen':'pv-c','x':6040,'y':120,'w':120,'h':44,'interaction':{'action':'back'}}},
        ],include_image=False)
        self.client.data('save_canvas',canvas=self.ref(),include_image=False)
        before_state=self.app.state()
        disk_before=Path(before_state['path']).read_bytes()
        history_before=self.client.data('get_history',canvas=self.ref())['items']
        viewport_before=before_state['viewport']
        rev_before=before_state['revision']
        prev_rev0=before_state['preview_revision']
        # Invalid explicit frame fails without entering preview
        bad_frame=self.client.call('start_preview',canvas=self.ref(),frame_id='no-such-frame',include_image=False)
        self.assertTrue(bad_frame['result']['isError'])
        self.assertEqual(self.app.state()['mode'],'editor')
        self.assertEqual(self.app.state()['preview_revision'],prev_rev0)
        # Actions outside Play fail cleanly
        not_playing=self.client.call('exit_preview',canvas=self.ref(),preview_revision=prev_rev0,include_image=False)
        self.assertTrue(not_playing['result']['isError'])
        self.assertEqual(not_playing['result']['structuredContent']['code'],'CONFLICT')
        # Start preview at default marked frame pv-a
        started=self.client.data('start_preview',canvas=self.ref(),include_image=True)
        self.assertEqual(started['mode'],'preview')
        self.assertEqual(started['active_screen'],'pv-a')
        self.assertFalse(started['can_go_back'])
        self.assertTrue(started['changed'])
        self.assertGreater(started['preview_revision'],prev_rev0)
        self.assertEqual(started['image_revision'],rev_before)
        p1=started['preview_revision']
        # Discovery and inspection expose preview state
        listed=self.client.data('list_canvases')['items']
        me=next(c for c in listed if c['session']==self.ref()['session'])
        self.assertEqual(me['mode'],'preview')
        self.assertEqual(me['active_screen'],'pv-a')
        self.assertEqual(me['preview_revision'],p1)
        self.assertFalse(me['can_go_back'])
        insp=self.client.data('inspect_canvas',canvas=self.ref(),scope={'kind':'frame','id':'pv-a'},include_image=False)
        self.assertEqual(insp['preview_revision'],p1)
        self.assertEqual(insp['active_screen'],'pv-a')
        # Repeated start fails cleanly without changing preview_revision
        rep=self.client.call('start_preview',canvas=self.ref(),frame_id='pv-b',include_image=False)
        self.assertTrue(rep['result']['isError'])
        self.assertEqual(rep['result']['structuredContent']['code'],'CONFLICT')
        self.assertEqual(self.app.state()['active_screen'],'pv-a')
        self.assertEqual(self.app.state()['preview_revision'],p1)
        # Existing Play edit & camera guards remain enforced
        for tool,kw in (('apply_edits',{'commands':[{'op':'move','id':'pv-a-plain','dx':5}]}),
                        ('focus_canvas',{'scope':{'kind':'document'}}),
                        ('undo',{})):
            r=self.client.call(tool,canvas=self.ref(),include_image=False,**kw)
            self.assertTrue(r['result']['isError'])
            self.assertEqual(r['result']['structuredContent']['code'],'BUSY')
        # Empty Back is a no-op with changed=False and unchanged preview_revision
        empty_back=self.client.data('preview_back',canvas=self.ref(),preview_revision=p1,include_image=False)
        self.assertFalse(empty_back['changed'])
        self.assertEqual(empty_back['active_screen'],'pv-a')
        self.assertEqual(empty_back['preview_revision'],p1)
        # Wrong-screen and missing-action controls rejected
        wrong=self.client.call('activate_preview_control',canvas=self.ref(),control_id='pv-b-next',preview_revision=p1,include_image=False)
        self.assertTrue(wrong['result']['isError'])
        no_act=self.client.call('activate_preview_control',canvas=self.ref(),control_id='pv-a-plain',preview_revision=p1,include_image=False)
        self.assertTrue(no_act['result']['isError'])
        # Stale document revision rejected
        stale_doc=copy.deepcopy(self.ref());stale_doc['revision']-=1
        st_doc=self.client.call('activate_preview_control',canvas=stale_doc,control_id='pv-a-next',preview_revision=p1,include_image=False)
        self.assertTrue(st_doc['result']['isError'])
        self.assertEqual(st_doc['result']['structuredContent']['code'],'CONFLICT')
        # Navigate A -> B via MCP
        to_b=self.client.data('activate_preview_control',canvas=self.ref(),control_id='pv-a-next',preview_revision=p1,include_image=False)
        self.assertEqual(to_b['active_screen'],'pv-b')
        self.assertTrue(to_b['can_go_back'])
        self.assertTrue(to_b['changed'])
        p2=to_b['preview_revision']
        self.assertGreater(p2,p1)
        # Stale preview_revision rejected
        stale_pv=self.client.call('preview_back',canvas=self.ref(),preview_revision=p1,include_image=False)
        self.assertTrue(stale_pv['result']['isError'])
        self.assertEqual(stale_pv['result']['structuredContent']['code'],'CONFLICT')
        # Navigate B -> C via CLI `bridge agent`
        cli_c=subprocess.run([BIN,'bridge','agent','activate_preview_control'],
                             input=json.dumps({'canvas':self.ref(),'control_id':'pv-b-next','preview_revision':p2,'include_image':False}),
                             text=True,capture_output=True,env=self.app.env,timeout=15)
        self.assertEqual(cli_c.returncode,0,cli_c.stderr)
        to_c=json.loads(cli_c.stdout)
        self.assertEqual(to_c['active_screen'],'pv-c')
        self.assertTrue(to_c['can_go_back'])
        p3=to_c['preview_revision']
        self.assertGreater(p3,p2)
        # Activate Back control on C -> B via MCP
        back_b=self.client.data('activate_preview_control',canvas=self.ref(),control_id='pv-c-back',preview_revision=p3,include_image=False)
        self.assertEqual(back_b['active_screen'],'pv-b')
        self.assertTrue(back_b['can_go_back'])
        self.assertTrue(back_b['changed'])
        p4=back_b['preview_revision']
        self.assertGreater(p4,p3)
        # preview_back B -> A via CLI `bridge agent`
        cli_a=subprocess.run([BIN,'bridge','agent','preview_back'],
                             input=json.dumps({'canvas':self.ref(),'preview_revision':p4,'include_image':False}),
                             text=True,capture_output=True,env=self.app.env,timeout=15)
        self.assertEqual(cli_a.returncode,0,cli_a.stderr)
        back_a=json.loads(cli_a.stdout)
        self.assertEqual(back_a['active_screen'],'pv-a')
        self.assertFalse(back_a['can_go_back'])
        p5=back_a['preview_revision']
        self.assertGreater(p5,p4)
        # exit_preview via CLI `bridge agent`
        cli_exit=subprocess.run([BIN,'bridge','agent','exit_preview'],
                                input=json.dumps({'canvas':self.ref(),'preview_revision':p5,'include_image':False}),
                                text=True,capture_output=True,env=self.app.env,timeout=15)
        self.assertEqual(cli_exit.returncode,0,cli_exit.stderr)
        exited=json.loads(cli_exit.stdout)
        self.assertEqual(exited['mode'],'editor')
        self.assertEqual(exited['active_screen'],'')
        self.assertFalse(exited['can_go_back'])
        self.assertTrue(exited['changed'])
        self.assertGreater(exited['preview_revision'],p5)
        # Editor camera, document revision, history, and disk bytes survived intact
        after_state=self.app.state()
        self.assertEqual(after_state['revision'],rev_before)
        self.assertEqual(after_state['viewport'],viewport_before)
        self.assertFalse(after_state['dirty'])
        self.assertEqual(self.client.data('get_history',canvas=self.ref())['items'],history_before)
        self.assertEqual(Path(after_state['path']).read_bytes(),disk_before)

if __name__=='__main__':unittest.main(verbosity=2)
