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
    def test_12_mutation_outcomes_frame_rules_and_byte_preflight(self):
        # 1. Mutation outcomes: dry-run, empty, edit-no-op, real create, create+delete net delta, rejected create
        self.client.data('save_canvas',canvas=self.ref(),include_image=False)
        rev0=self.app.state()['revision']
        hist0=len(self.client.data('get_history',canvas=self.ref())['items'])
        dry=self.client.data('apply_edits',canvas=self.ref(),commands=[
            {'op':'create','shape':{'id':'cp2-dry','type':'rectangle','x':10,'y':10,'w':80,'h':40}}],
            dry_run=True,include_image=False)
        self.assertEqual(dry['outcome'],'validated')
        self.assertFalse(dry['committed']);self.assertFalse(dry['changed']);self.assertTrue(dry['dry_run'])
        self.assertEqual((dry['created_count'],dry['updated_count'],dry['deleted_count']),(0,0,0))
        self.assertGreater(dry['expanded_bytes'],0)
        self.assertEqual(dry['expanded_bytes_limit'],262144)
        self.assertEqual(dry['command_count'],1)
        self.assertEqual(dry['command_count_limit'],1000)
        self.assertEqual(self.app.state()['revision'],rev0)
        self.assertFalse(self.app.state()['dirty'])
        # Empty batch -> no_change
        empty=self.client.data('apply_edits',canvas=self.ref(),commands=[],include_image=False)
        self.assertEqual(empty['outcome'],'no_change')
        self.assertTrue(empty['committed']);self.assertFalse(empty['changed'])
        self.assertEqual((empty['created_count'],empty['updated_count'],empty['deleted_count']),(0,0,0))
        self.assertEqual(self.app.state()['revision'],rev0)
        self.assertEqual(len(self.client.data('get_history',canvas=self.ref())['items']),hist0)
        # Create then delete same ID in one batch -> net delta is zero (no_change)
        cancel=self.client.data('apply_edits',canvas=self.ref(),commands=[
            {'op':'create','shape':{'id':'cp2-temp','type':'rectangle','x':0,'y':0,'w':50,'h':50}},
            {'op':'delete','id':'cp2-temp'}],include_image=False)
        self.assertEqual(cancel['outcome'],'no_change')
        self.assertFalse(cancel['changed'])
        self.assertEqual((cancel['created_count'],cancel['updated_count'],cancel['deleted_count']),(0,0,0))
        # Real create -> applied with created_count=2
        created=self.client.data('apply_edits',canvas=self.ref(),commands=[
            {'op':'create','shape':{'id':'cp2-a','type':'rectangle','x':10,'y':10,'w':80,'h':40,'label':'A'}},
            {'op':'create','shape':{'id':'cp2-b','type':'rectangle','x':110,'y':10,'w':80,'h':40,'label':'B'}}],
            include_image=False)
        self.assertEqual(created['outcome'],'applied')
        self.assertTrue(created['committed']);self.assertTrue(created['changed'])
        self.assertEqual((created['created_count'],created['updated_count'],created['deleted_count']),(2,0,0))
        self.assertFalse(created['metadata_only'])
        # Edit no-op (setting same label) -> no_change
        noop=self.client.data('apply_edits',canvas=self.ref(),commands=[
            {'op':'update','id':'cp2-a','changes':{'label':'A'}}],include_image=False)
        self.assertEqual(noop['outcome'],'no_change')
        self.assertEqual((noop['created_count'],noop['updated_count'],noop['deleted_count']),(0,0,0))
        # Mixed create + update + delete -> exact final delta counts
        mixed=self.client.data('apply_edits',canvas=self.ref(),commands=[
            {'op':'create','shape':{'id':'cp2-c','type':'rectangle','x':210,'y':10,'w':80,'h':40}},
            {'op':'update','id':'cp2-a','changes':{'label':'A2'}},
            {'op':'delete','id':'cp2-b'}],include_image=False)
        self.assertEqual(mixed['outcome'],'applied')
        self.assertEqual((mixed['created_count'],mixed['updated_count'],mixed['deleted_count']),(1,1,1))
        # 2. Frame rules: minimal & styled frames succeed; forbidden fields fail with precise errors
        styled=self.client.data('apply_edits',canvas=self.ref(),commands=[
            {'op':'create','shape':{'id':'cp2-fr-min','type':'frame','label':'Min','x':7000,'y':0,'w':390,'h':844}},
            {'op':'create','shape':{'id':'cp2-fr-sty','type':'frame','label':'Styled','x':7500,'y':0,'w':390,'h':844,
                                    'fill':'#f8fafc','fill_opacity':1,'stroke':'#cbd5e1','stroke_opacity':0.8,'width':2,
                                    'screen':'','parent':'','interaction':None}}],
            include_image=False)
        self.assertEqual(styled['created_count'],2)
        # Schema rejects corner_radius, parent, screen, interaction on frame create, and prototype_start on non-frame
        for bad_shape,needle in (
            ({'id':'bad-f1','type':'frame','w':390,'h':844,'corner_radius':12},'corner_radius'),
            ({'id':'bad-f2','type':'frame','w':390,'h':844,'parent':'grp'},'parent'),
            ({'id':'bad-f3','type':'frame','w':390,'h':844,'screen':'cp2-fr-min'},'screen'),
            ({'id':'bad-f4','type':'frame','w':390,'h':844,'interaction':{'action':'back'}},'interaction'),
            ({'id':'bad-r1','type':'rectangle','w':80,'h':40,'prototype_start':True},'prototype_start'),
            ({'id':'bad-r2','type':'rectangle','w':80,'h':40,'width':0.1},'width'),
            ({'id':'bad-r3','type':'rectangle','w':80,'h':40,'stroke':'red'},'stroke'),
            ({'id':'bad-r4','type':'rectangle','w':80,'h':40,'extra_helper':1},'extra_helper'),
        ):
            r=self.client.call('apply_edits',canvas=self.ref(),commands=[{'op':'create','shape':bad_shape}],include_image=False)
            self.assertTrue(r['result']['isError'],bad_shape)
            self.assertIn(needle,r['result']['structuredContent']['message'],r)
        # Runtime rejects update to live frame with corner_radius or parent, naming object ID & field & command index
        r_upd=self.client.call('apply_edits',canvas=self.ref(),commands=[
            {'op':'update','id':'cp2-fr-sty','changes':{'corner_radius':12}}],include_image=False)
        self.assertTrue(r_upd['result']['isError'])
        msg=r_upd['result']['structuredContent']['message']
        self.assertIn('cp2-fr-sty',msg);self.assertIn('corner_radius',msg)
        self.assertEqual(r_upd['result']['structuredContent']['command_index'],0)
        # 3. Byte preflight around 262,144 UTF-8 bytes using multi-byte UTF-8 labels below 1000-item cap
        # 'é' is 2 bytes in UTF-8; each card expands to 3 shapes so raw request stays < 256 KiB while expanded crosses 256 KiB.
        rev_pre=self.app.state()['revision']
        small_items=[{'id':f'mb-ok-{i}','kind':'card','label':'Café 日本語','body':'é'*300} for i in range(100)]
        ok_dry=self.client.data('compose',canvas=self.ref(),items=small_items,dry_run=True,include_image=False)
        self.assertEqual(ok_dry['outcome'],'validated')
        self.assertGreater(ok_dry['expanded_bytes'],100000)
        self.assertLessEqual(ok_dry['expanded_bytes'],262144)
        self.assertEqual(ok_dry['command_count'],300)
        big_items=[{'id':f'mb-big-{i}','kind':'card','label':'Café 日本語','body':'é'*500} for i in range(150)]
        over=self.client.call('compose',canvas=self.ref(),items=big_items,include_image=False)
        self.assertTrue(over['result']['isError'])
        sc=over['result']['structuredContent']
        self.assertEqual(sc['code'],'EXPANDED_SIZE_LIMIT')
        self.assertGreater(sc['expanded_bytes'],262144)
        self.assertEqual(sc['expanded_bytes_limit'],262144)
        self.assertEqual(sc['command_count'],450)
        self.assertIn('split',sc['message'].lower())
        self.assertEqual(self.app.state()['revision'],rev_pre)
        # Same expanded-size error available on CLI `bridge agent compose`
        cli_over=subprocess.run([BIN,'bridge','agent','compose'],
                                input=json.dumps({'canvas':self.ref(),'items':big_items,'include_image':False},ensure_ascii=False),
                                text=True,capture_output=True,env=self.app.env,timeout=15)
        self.assertNotEqual(cli_over.returncode,0)
        self.assertIn('EXPANDED_SIZE_LIMIT',cli_over.stderr)
        self.assertIn('262144',cli_over.stderr)
    def test_13_frame_scope_crop_and_membership(self):
        import zlib
        def decode_png_rgba(png_bytes):
            assert png_bytes[:8]==b'\x89PNG\r\n\x1a\n'
            pos=8;idat=bytearray();w=h=0
            while pos<len(png_bytes):
                length=struct.unpack('>I',png_bytes[pos:pos+4])[0]
                ctype=png_bytes[pos+4:pos+8]
                data=png_bytes[pos+8:pos+8+length]
                pos+=12+length
                if ctype==b'IHDR': w,h=struct.unpack('>II',data[:8])
                elif ctype==b'IDAT': idat.extend(data)
            raw=zlib.decompress(bytes(idat))
            stride=w*4;prev=bytearray(stride);rows=[]
            for y in range(h):
                ft=raw[y*(stride+1)]
                row=bytearray(raw[y*(stride+1)+1:(y+1)*(stride+1)])
                if ft==1:
                    for i in range(4,stride): row[i]=(row[i]+row[i-4])&255
                elif ft==2:
                    for i in range(stride): row[i]=(row[i]+prev[i])&255
                elif ft==3:
                    for i in range(stride):
                        left=row[i-4] if i>=4 else 0
                        row[i]=(row[i]+((left+prev[i])>>1))&255
                elif ft==4:
                    for i in range(stride):
                        a=row[i-4] if i>=4 else 0;b=prev[i];c=prev[i-4] if i>=4 else 0
                        p=a+b-c;pa,pb,pc=abs(p-a),abs(p-b),abs(p-c)
                        pr=a if pa<=pb and pa<=pc else (b if pb<=pc else c)
                        row[i]=(row[i]+pr)&255
                rows.append(bytes(row));prev=row
            return w,h,rows
        def px(rows,x,y):
            row=rows[y];return (row[x*4],row[x*4+1],row[x*4+2])
        # Build target frame (#102030), nearby outside rect (#ff0000), overlapping second frame (#00ff00),
        # and a target-frame child (#0000ff) extending past the target right edge.
        self.client.data('apply_edits',canvas=self.ref(),commands=[
            {'op':'create','shape':{'id':'crop-target','type':'frame','label':'Target','x':9000,'y':100,'w':200,'h':160,'fill':'#102030','fill_opacity':1,'stroke':'#102030','width':1}},
            {'op':'create','shape':{'id':'crop-child','type':'rectangle','screen':'crop-target','x':9150,'y':140,'w':100,'h':60,'fill':'#0000ff','fill_opacity':1,'stroke':'#0000ff','width':1}},
            {'op':'create','shape':{'id':'crop-outside','type':'rectangle','x':9204,'y':110,'w':16,'h':16,'fill':'#ff0000','fill_opacity':1,'stroke':'#ff0000','width':1}},
            {'op':'create','shape':{'id':'crop-overlap','type':'frame','label':'Overlap','x':9020,'y':120,'w':80,'h':80,'fill':'#00ff00','fill_opacity':1,'stroke':'#00ff00','width':1}},
        ],include_image=False)
        vp_before=self.app.state()['viewport']
        rev_before=self.app.state()['revision']
        rep_frame=self.client.call('inspect_canvas',canvas=self.ref(),scope={'kind':'frame','id':'crop-target'},include_image=True)
        self.assertFalse(rep_frame['result']['isError'],rep_frame)
        sc_frame=rep_frame['result']['structuredContent']
        self.assertEqual({o['id'] for o in sc_frame['objects']},{'crop-target','crop-child'})
        self.assertEqual(sc_frame['image_revision'],rev_before)
        img_frame=next(c for c in rep_frame['result']['content'] if c['type']=='image')
        fw,fh,frows=decode_png_rgba(base64.b64decode(img_frame['data']))
        self.assertEqual((fw,fh),(248,208)) # 200+48, 160+48
        # Inside target frame where overlap frame sits (world 9040,140 -> image 24+40,24+40 = 64,64): must be target #102030, NOT overlap #00ff00
        self.assertEqual(px(frows,64,64),(0x10,0x20,0x30))
        # Inside target frame on child (world 9175,170 -> image 24+175,24+70 = 199,94): must be child #0000ff
        self.assertEqual(px(frows,199,94),(0x00,0x00,0xff))
        # Past target right edge where child extends (world 9212,170 -> image 24+212,24+70 = 236,94): clipped to canvas bg #191e26
        self.assertEqual(px(frows,236,94),(0x19,0x1e,0x26))
        # Outside red object (world 9210,118 -> image 24+210,24+18 = 234,42): excluded -> canvas bg #191e26
        self.assertEqual(px(frows,234,42),(0x19,0x1e,0x26))
        # CLI inspect matches MCP frame crop
        cli_fr=subprocess.run([BIN,'bridge','inspect'],
                              input=json.dumps({'canvas':self.ref(),'scope':{'kind':'frame','id':'crop-target'},'include_image':True}),
                              text=True,capture_output=True,env=self.app.env,timeout=15)
        self.assertEqual(cli_fr.returncode,0,cli_fr.stderr)
        cli_json=json.loads(cli_fr.stdout)
        cw,ch,crows=decode_png_rgba(base64.b64decode(cli_json['image']['data']))
        self.assertEqual((cw,ch),(fw,fh))
        self.assertEqual(px(crows,64,64),(0x10,0x20,0x30))
        # Matching region scope shows overlapping second frame (#00ff00) at (64,64) and outside red (#ff0000) at (234,42)
        rep_reg=self.client.call('inspect_canvas',canvas=self.ref(),scope={'kind':'region','x':9000,'y':100,'w':200,'h':160},include_image=True)
        img_reg=next(c for c in rep_reg['result']['content'] if c['type']=='image')
        rw,rh,rrows=decode_png_rgba(base64.b64decode(img_reg['data']))
        self.assertEqual((rw,rh),(248,208))
        self.assertEqual(px(rrows,64,64),(0x00,0xff,0x00))
        self.assertEqual(px(rrows,234,42),(0xff,0x00,0x00))
        # Camera preserved
        self.assertEqual(self.app.state()['viewport'],vp_before)
    def test_14_cp4_product_card_stack(self):
        ev_dir=os.environ.get('SIDESKETCH_CP4_EVIDENCE_DIR')
        # Build Doux Paradis product card inside a screen frame and attach persistent card_stack via MCP
        r_create=self.client.data('apply_edits',canvas=self.ref(),commands=[
            {'op':'create','shape':{'id':'dp-menu','type':'frame','label':'Doux Paradis Menu','x':10000,'y':100,'w':390,'h':560,'fill':'#faf7f2','fill_opacity':1,'stroke':'#d9c7b2','width':1}},
            {'op':'create','shape':{'id':'dp-card','type':'rounded','parent':'dp-grp','screen':'dp-menu','x':10024,'y':140,'w':220,'h':260,'fill':'#ffffff','fill_opacity':1,'stroke':'#e5ddd3','width':1,'corner_radius':12}},
            {'op':'create','shape':{'id':'dp-photo','type':'rounded','parent':'dp-grp','screen':'dp-menu','x':10036,'y':152,'w':196,'h':110,'fill':'#f2e6d8','fill_opacity':1,'stroke':'#d9c7b2','width':1,'corner_radius':8,'label':'Croissant Photo'}},
            {'op':'create','shape':{'id':'dp-title','type':'text','parent':'dp-grp','screen':'dp-menu','x':10036,'y':270,'w':196,'h':28,'fill':'none','stroke':'#2b2118','text_color':'#2b2118','font_size':15,'bold':True,'align':'left','fit':'wrap','label':'Croissant Mini'}},
            {'op':'create','shape':{'id':'dp-price','type':'text','parent':'dp-grp','screen':'dp-menu','x':10036,'y':306,'w':196,'h':24,'fill':'none','stroke':'#8a5a2b','text_color':'#8a5a2b','font_size':13,'align':'left','label':'Rp 18.000'}},
            {'op':'create','shape':{'id':'dp-qty','type':'rounded','parent':'dp-grp','screen':'dp-menu','x':10036,'y':338,'w':196,'h':36,'fill':'#f5efe6','fill_opacity':1,'stroke':'#d9c7b2','width':1,'corner_radius':8,'label':'-   1   +'}},
            {'op':'create','shape':{'id':'dp-badge','type':'rounded','parent':'dp-grp','screen':'dp-menu','x':10176,'y':160,'w':48,'h':22,'fill':'#c86d3b','fill_opacity':1,'stroke':'#c86d3b','width':1,'corner_radius':11,'text_color':'#ffffff','font_size':11,'label':'Best'}},
            {'op':'layout','action':'attach','kind':'card_stack','id':'dp-card','padding':12,'gap':8,'badge_offset_x':8,'badge_offset_y':8,'members':{'photo':'dp-photo','title':'dp-title','price':'dp-price','quantity':'dp-qty','badge':'dp-badge'}},
        ],include_image=False)
        self.assertEqual(r_create['outcome'],'applied')
        def by_id(objs): return {o['id']:o for o in objs}
        before_rep=self.client.call('inspect_canvas',canvas=self.ref(),scope={'kind':'frame','id':'dp-menu'},include_image=bool(ev_dir))
        self.assertFalse(before_rep['result']['isError'],before_rep)
        bmap=by_id(before_rep['result']['structuredContent']['objects'])
        self.assertEqual(bmap['dp-card']['layout']['kind'],'card_stack')
        self.assertAlmostEqual(bmap['dp-price']['y'],bmap['dp-title']['y']+bmap['dp-title']['h']+8,places=4)
        self.assertAlmostEqual(bmap['dp-badge']['x'],bmap['dp-photo']['x']+bmap['dp-photo']['w']-bmap['dp-badge']['w']-8,places=4)
        if ev_dir:
            os.makedirs(ev_dir,exist_ok=True)
            img=next(c for c in before_rep['result']['content'] if c['type']=='image')
            with open(os.path.join(ev_dir,'card-before.png'),'wb') as f:
                f.write(base64.b64decode(img['data']))
        # Edit 1: Replace title with 2-line wrapping title WITHOUT setting child y
        self.client.data('apply_edits',canvas=self.ref(),commands=[
            {'op':'update','id':'dp-title','changes':{'label':'Croissant Mini Butter Almond Premium'}},
        ],include_image=False)
        mid_map=by_id(self.client.data('inspect_canvas',canvas=self.ref(),scope={'kind':'frame','id':'dp-menu'},include_image=False)['objects'])
        self.assertGreater(mid_map['dp-title']['h'],bmap['dp-title']['h'])
        self.assertAlmostEqual(mid_map['dp-price']['y'],mid_map['dp-title']['y']+mid_map['dp-title']['h']+8,places=4)
        self.assertAlmostEqual(mid_map['dp-qty']['y'],mid_map['dp-price']['y']+mid_map['dp-price']['h']+8,places=4)
        self.assertGreater(mid_map['dp-card']['h'],bmap['dp-card']['h'])
        # Single undo restores both label and geometry; redo reapplies
        self.client.data('undo',canvas=self.ref(),include_image=False)
        undone=by_id(self.client.data('inspect_canvas',canvas=self.ref(),scope={'kind':'frame','id':'dp-menu'},include_image=False)['objects'])
        self.assertEqual(undone['dp-title']['label'],'Croissant Mini')
        self.assertAlmostEqual(undone['dp-card']['h'],bmap['dp-card']['h'],places=4)
        self.client.data('redo',canvas=self.ref(),include_image=False)
        # Edit 2: Resize photo height (+40) via CLI `bridge agent apply_edits`
        cli_res=subprocess.run([BIN,'bridge','agent','apply_edits'],
                               input=json.dumps({'canvas':self.ref(),'commands':[{'op':'resize','id':'dp-photo','changes':{'h':150}}],'include_image':False}),
                               text=True,capture_output=True,env=self.app.env,timeout=15)
        self.assertEqual(cli_res.returncode,0,cli_res.stderr)
        after_rep=self.client.call('inspect_canvas',canvas=self.ref(),scope={'kind':'frame','id':'dp-menu'},include_image=bool(ev_dir))
        amap=by_id(after_rep['result']['structuredContent']['objects'])
        self.assertAlmostEqual(amap['dp-photo']['h'],150,places=4)
        self.assertAlmostEqual(amap['dp-title']['y'],amap['dp-photo']['y']+150+8,places=4)
        self.assertAlmostEqual(amap['dp-price']['y'],amap['dp-title']['y']+amap['dp-title']['h']+8,places=4)
        self.assertAlmostEqual(amap['dp-qty']['y'],amap['dp-price']['y']+amap['dp-price']['h']+8,places=4)
        self.assertAlmostEqual(amap['dp-card']['h'],(amap['dp-qty']['y']+amap['dp-qty']['h']+12)-amap['dp-card']['y'],places=4)
        self.assertAlmostEqual(amap['dp-badge']['x'],amap['dp-photo']['x']+amap['dp-photo']['w']-amap['dp-badge']['w']-8,places=4)
        self.assertAlmostEqual(amap['dp-badge']['y'],amap['dp-photo']['y']+8,places=4)
        if ev_dir:
            img=next(c for c in after_rep['result']['content'] if c['type']=='image')
            with open(os.path.join(ev_dir,'card-after.png'),'wb') as f:
                f.write(base64.b64decode(img['data']))
        # Axis protection rejects direct move on price with detach hint
        bad=self.client.call('apply_edits',canvas=self.ref(),commands=[{'op':'move','id':'dp-price','dy':10}],include_image=False)
        self.assertTrue(bad['result']['isError'])
        self.assertIn('detach',bad['result']['structuredContent']['message'])
        # Save format-6 document cleanly and copy editable scratch fixture if evidence dir requested
        self.client.data('save_canvas',canvas=self.ref())
        doc_path=self.app.state()['path']
        with open(doc_path,'r',encoding='utf-8') as f:
            saved_json=json.loads(f.read())
        self.assertEqual(saved_json['version'],6)
        if ev_dir:
            with open(os.path.join(ev_dir,'doux-paradis-card.ldv.json'),'w',encoding='utf-8') as f:
                f.write(json.dumps(saved_json,indent=2))
    def test_15_cp5_spacing_metrics_and_proposed_preview(self):
        ev_dir=os.environ.get('SIDESKETCH_CP5_EVIDENCE_DIR')
        # Create a screen with tight label-to-input spacing (0-2 px ink gap, no overflow),
        # a button with valid contained label, an empty box, a non-ASCII fallback text, and an outside box.
        self.client.data('apply_edits',canvas=self.ref(),commands=[
            {'op':'create','shape':{'id':'sp-frame','type':'frame','label':'Spacing Form','x':11000,'y':100,'w':390,'h':420,'fill':'#faf7f2','fill_opacity':1,'stroke':'#d9c7b2','width':1}},
            {'op':'create','shape':{'id':'sp-label','type':'text','screen':'sp-frame','x':11024,'y':140,'w':260,'h':32,'padding':4,'fill':'none','stroke':'#2b2118','text_color':'#2b2118','font_size':14,'align':'left','label':'Nama Pelanggan'}},
            {'op':'create','shape':{'id':'sp-input','type':'rounded','screen':'sp-frame','x':11024,'y':160,'w':260,'h':40,'fill':'#ffffff','fill_opacity':1,'stroke':'#cbb9a6','width':1,'corner_radius':8,'label':''}},
            {'op':'create','shape':{'id':'sp-btn','type':'rounded','screen':'sp-frame','x':11024,'y':220,'w':140,'h':42,'fill':'#c86d3b','fill_opacity':1,'stroke':'#c86d3b','width':1,'corner_radius':10,'text_color':'#ffffff','label':'Simpan'}},
            {'op':'create','shape':{'id':'sp-empty','type':'rectangle','screen':'sp-frame','x':11200,'y':220,'w':60,'h':42,'fill':'#f2e6d8','fill_opacity':1,'stroke':'#cbb9a6','width':1,'label':''}},
            {'op':'create','shape':{'id':'sp-i18n','type':'text','screen':'sp-frame','x':11024,'y':284,'w':280,'h':36,'fill':'none','stroke':'#2b2118','text_color':'#2b2118','font':'NonExistentFallbackFont','font_size':14,'fit':'wrap','label':'Café 日本語 — Rp 18.000'}},
            {'op':'create','shape':{'id':'sp-outside','type':'rectangle','x':11500,'y':100,'w':40,'h':40,'fill':'#83baff','fill_opacity':1}},
        ],include_image=False)
        # Inspect text ink first and align sp-input to create a deterministic ~1.5 px gap from text ink bottom
        probe=self.client.data('inspect_canvas',canvas=self.ref(),scope={'kind':'frame','id':'sp-frame'},include_text_metrics=True,include_image=False)
        pmap={o['id']:o for o in probe['objects']}
        lbl_ink=pmap['sp-label']['render']['text_ink']
        self.assertIsNotNone(lbl_ink)
        self.assertFalse(pmap['sp-label']['render']['overflow'])
        tight_y=round(lbl_ink['y']+lbl_ink['h']+1.5,2)
        self.client.data('apply_edits',canvas=self.ref(),commands=[
            {'op':'update','id':'sp-input','changes':{'y':tight_y}},
        ],include_image=False)
        # Run spacing_checks + include_text_metrics on sp-frame
        ins_before=self.client.call('inspect_canvas',canvas=self.ref(),scope={'kind':'frame','id':'sp-frame'},
            include_text_metrics=True,include_image=bool(ev_dir),
            spacing_checks=[
                {'from_id':'sp-label','to_id':'sp-input','from_box':'text_ink','to_box':'object_bounds','axis':'y','min_gap':8},
                {'from_id':'sp-empty','to_id':'sp-input','from_box':'text_ink','to_box':'object_bounds','axis':'y','min_gap':8},
            ])
        self.assertFalse(ins_before['result']['isError'],ins_before)
        sc_b=ins_before['result']['structuredContent']
        bmap={o['id']:o for o in sc_b['objects']}
        self.assertFalse(bmap['sp-label']['render']['overflow'])
        self.assertFalse(bmap['sp-btn']['render']['overflow'])
        self.assertEqual(bmap['sp-i18n']['render']['requested_font'],'NonExistentFallbackFont')
        self.assertGreaterEqual(len(bmap['sp-i18n']['render']['resolved_fonts']),1)
        self.assertGreaterEqual(len(bmap['sp-i18n']['render']['font_runs']),1)
        self.assertGreaterEqual(bmap['sp-i18n']['render']['line_count'],1)
        sres=sc_b['spacing_results']
        self.assertEqual(len(sres),2)
        self.assertEqual(sres[0]['status'],'ok')
        self.assertAlmostEqual(sres[0]['gap'],1.5,delta=0.2)
        self.assertTrue(sres[0]['below_min_gap'])
        self.assertEqual(sres[1]['status'],'missing_ink')
        self.assertEqual(sres[1]['missing_ink_ids'],['sp-empty'])
        # Out-of-scope target in spacing_checks must be rejected
        bad_scope=self.client.call('inspect_canvas',canvas=self.ref(),scope={'kind':'frame','id':'sp-frame'},include_image=False,
            spacing_checks=[{'from_id':'sp-label','to_id':'sp-outside','axis':'x','min_gap':4}])
        self.assertTrue(bad_scope['result']['isError'])
        # preview_changes without dry_run must be rejected
        bad_prev=self.client.call('apply_edits',canvas=self.ref(),commands=[{'op':'move','id':'sp-input','dy':8}],preview_changes=True,include_image=False)
        self.assertTrue(bad_prev['result']['isError'])
        # Plain dry_run preserves current semantics (no preview_status)
        rev_before=self.app.state()['revision']
        hist_before=len(self.client.data('get_history',canvas=self.ref(),include_image=False)['items'])
        plain_dry=self.client.data('apply_edits',canvas=self.ref(),commands=[{'op':'move','id':'sp-input','dy':8}],dry_run=True,include_image=False)
        self.assertEqual(plain_dry['outcome'],'validated')
        self.assertNotIn('preview_status',plain_dry)
        # Opt-in staged preview_changes with dry_run=true for +8 unit spacing fix
        fix_cmds=[{'op':'move','id':'sp-input','dy':8}]
        prev_rep=self.client.call('apply_edits',canvas=self.ref(),commands=fix_cmds,dry_run=True,preview_changes=True,
            scope={'kind':'frame','id':'sp-frame'},include_image=True)
        self.assertFalse(prev_rep['result']['isError'],prev_rep)
        sc_p=prev_rep['result']['structuredContent']
        self.assertEqual(sc_p['outcome'],'validated')
        self.assertFalse(sc_p['committed'])
        self.assertFalse(sc_p['changed'])
        self.assertEqual(sc_p['preview_status'],'proposed')
        self.assertEqual(sc_p['base_revision'],rev_before)
        self.assertEqual(sc_p['image_preview_status'],'proposed')
        self.assertEqual(sc_p['image_base_revision'],rev_before)
        self.assertFalse(sc_p['proposed_changes_truncated'])
        self.assertEqual(sc_p['proposed_change_count'],1)
        prop_input=sc_p['proposed_changes'][0]
        self.assertEqual(prop_input['id'],'sp-input')
        self.assertAlmostEqual(prop_input['y'],tight_y+8,places=4)
        # Verify live revision, history, and input y were NOT mutated by staged preview
        self.assertEqual(self.app.state()['revision'],rev_before)
        self.assertEqual(len(self.client.data('get_history',canvas=self.ref(),include_image=False)['items']),hist_before)
        live_after_prev={o['id']:o for o in self.client.data('inspect_canvas',canvas=self.ref(),scope={'kind':'frame','id':'sp-frame'},include_image=False)['objects']}
        self.assertAlmostEqual(live_after_prev['sp-input']['y'],tight_y,places=4)
        # Commit exact same +8 spacing edit and verify committed geometry matches proposed geometry
        self.client.data('apply_edits',canvas=self.ref(),commands=fix_cmds,include_image=False)
        ins_after=self.client.call('inspect_canvas',canvas=self.ref(),scope={'kind':'frame','id':'sp-frame'},
            include_text_metrics=True,include_image=bool(ev_dir),
            spacing_checks=[
                {'from_id':'sp-label','to_id':'sp-input','from_box':'text_ink','to_box':'object_bounds','axis':'y','min_gap':8},
            ])
        sc_a=ins_after['result']['structuredContent']
        amap={o['id']:o for o in sc_a['objects']}
        for k in ('x','y','w','h'):
            self.assertAlmostEqual(amap['sp-input'][k],prop_input[k],places=4)
        self.assertAlmostEqual(sc_a['spacing_results'][0]['gap'],9.5,delta=0.2)
        self.assertFalse(sc_a['spacing_results'][0]['below_min_gap'])
        if ev_dir:
            os.makedirs(ev_dir,exist_ok=True)
            for name,rep in (('spacing-before.png',ins_before),('spacing-proposed.png',prev_rep),('spacing-committed.png',ins_after)):
                im=next(c for c in rep['result']['content'] if c['type']=='image')
                with open(os.path.join(ev_dir,name),'wb') as f:
                    f.write(base64.b64decode(im['data']))
            with open(os.path.join(ev_dir,'cp5-report.json'),'w',encoding='utf-8') as f:
                f.write(json.dumps({
                    'revision_before':rev_before,
                    'revision_after':sc_a['canvas']['revision'],
                    'before_spacing':sres,
                    'after_spacing':sc_a['spacing_results'],
                    'proposed_input':prop_input,
                    'committed_input':{k:amap['sp-input'][k] for k in ('x','y','w','h','bounds')},
                    'fallback_text_render':bmap['sp-i18n']['render'],
                },indent=2))
    def test_16_cp6_roles_and_shared_header(self):
        ev_dir=os.environ.get('SIDESKETCH_CP6_EVIDENCE_DIR')
        # 1. Roles (S1119): Paket B frame with two drink labels ("Air Mineral", "Teh Botol")
        self.client.data('apply_edits',canvas=self.ref(),commands=[
            {'op':'create','shape':{'id':'paket-b','type':'frame','label':'Paket B','x':12000,'y':100,'w':390,'h':320,'fill':'#faf7f2','fill_opacity':1,'stroke':'#d9c7b2','width':1}},
            {'op':'create','shape':{'id':'pb-heading','type':'text','screen':'paket-b','role':'section-title','x':12024,'y':124,'w':200,'h':28,'fill':'none','stroke':'#2b2118','label':'Minuman Paket B'}},
            {'op':'create','shape':{'id':'pb-d1','type':'text','screen':'paket-b','role':'drink-label','x':12024,'y':170,'w':140,'h':28,'fill':'none','stroke':'#2b2118','align':'left','label':'Air Mineral'}},
            {'op':'create','shape':{'id':'pb-d2','type':'text','screen':'paket-b','role':'drink-label','x':12190,'y':170,'w':140,'h':28,'fill':'none','stroke':'#2b2118','align':'left','label':'Teh Botol'}},
            {'op':'create','shape':{'id':'pb-next','type':'rounded','screen':'paket-b','x':12024,'y':230,'w':160,'h':40,'fill':'#c86d3b','fill_opacity':1,'label':'Lanjut','interaction':{'action':'back'}}},
        ],include_image=False)
        found=self.client.data('inspect_canvas',canvas=self.ref(),scope={'kind':'frame','id':'paket-b'},role='drink-label',include_image=False)
        self.assertEqual([o['id'] for o in found['objects']],['pb-d1','pb-d2'])
        self.assertEqual(found['scope_object_count'],2)
        # Single undoable edit centers both drink labels and renames one while preserving roles & surrounding interaction
        self.client.data('apply_edits',canvas=self.ref(),commands=[
            {'op':'update','id':'pb-d1','changes':{'align':'center','label':'Air Mineral 600ml'}},
            {'op':'update','id':'pb-d2','changes':{'align':'center'}},
        ],include_image=False)
        after_role={o['id']:o for o in self.client.data('inspect_canvas',canvas=self.ref(),scope={'kind':'frame','id':'paket-b'},include_image=False)['objects']}
        self.assertEqual(after_role['pb-d1']['role'],'drink-label')
        self.assertEqual(after_role['pb-d1']['align'],'center')
        self.assertEqual(after_role['pb-d1']['label'],'Air Mineral 600ml')
        self.assertEqual(after_role['pb-d2']['role'],'drink-label')
        self.assertEqual(after_role['pb-d2']['align'],'center')
        self.assertEqual(after_role['pb-next']['interaction']['action'],'back')
        self.client.data('undo',canvas=self.ref(),include_image=False)
        undone_role={o['id']:o for o in self.client.data('inspect_canvas',canvas=self.ref(),scope={'kind':'frame','id':'paket-b'},role='drink-label',include_image=False)['objects']}
        self.assertEqual(undone_role['pb-d1'].get('align','left'),'left')
        self.assertEqual(undone_role['pb-d2'].get('align','left'),'left')

        # 2. Shared header geometry across 2 screens with distinct active buttons and Play routes (S1120-S1121)
        self.client.data('apply_edits',canvas=self.ref(),commands=[
            {'op':'create','shape':{'id':'sh-s1','type':'frame','label':'Daftar Pesanan','x':13000,'y':100,'w':600,'h':300,'fill':'#faf7f2','fill_opacity':1,'stroke':'#d9c7b2','width':1}},
            {'op':'create','shape':{'id':'sh-s2','type':'frame','label':'Pesanan Baru','x':13660,'y':100,'w':600,'h':300,'fill':'#faf7f2','fill_opacity':1,'stroke':'#d9c7b2','width':1}},
            {'op':'create','shape':{'id':'sh-h1','type':'rectangle','parent':'sh-g1','screen':'sh-s1','x':13020,'y':120,'w':560,'h':56,'fill':'#ffffff','fill_opacity':1,'stroke':'#e5ddd3','width':1}},
            {'op':'create','shape':{'id':'sh-h1-brand','type':'text','parent':'sh-g1','screen':'sh-s1','role':'brand','x':13036,'y':134,'w':160,'h':28,'fill':'none','stroke':'#2b2118','text_color':'#2b2118','bold':True,'label':'Doux Paradis'}},
            {'op':'create','shape':{'id':'sh-h1-list','type':'rounded','parent':'sh-g1','screen':'sh-s1','role':'nav-list','x':13280,'y':130,'w':128,'h':36,'fill':'#c86d3b','fill_opacity':1,'stroke':'#c86d3b','text_color':'#ffffff','label':'Daftar Pesanan'}},
            {'op':'create','shape':{'id':'sh-h1-new','type':'rounded','parent':'sh-g1','screen':'sh-s1','role':'nav-new','x':13416,'y':130,'w':140,'h':36,'fill':'#f5efe6','fill_opacity':1,'stroke':'#d9c7b2','text_color':'#2b2118','label':'+ Pesanan Baru','interaction':{'action':'navigate','target':'sh-s2'}}},
            {'op':'create','shape':{'id':'sh-h2','type':'rectangle','parent':'sh-g2','screen':'sh-s2','x':13680,'y':120,'w':500,'h':56,'fill':'#ffffff','fill_opacity':1,'stroke':'#e5ddd3','width':1}},
            {'op':'create','shape':{'id':'sh-h2-brand','type':'text','parent':'sh-g2','screen':'sh-s2','role':'brand','x':13696,'y':134,'w':140,'h':28,'fill':'none','stroke':'#2b2118','text_color':'#2b2118','bold':True,'label':'Doux Paradis'}},
            {'op':'create','shape':{'id':'sh-h2-list','type':'rounded','parent':'sh-g2','screen':'sh-s2','role':'nav-list','x':13900,'y':130,'w':100,'h':36,'fill':'#f5efe6','fill_opacity':1,'stroke':'#d9c7b2','text_color':'#2b2118','label':'Daftar Pesanan','interaction':{'action':'navigate','target':'sh-s1'}}},
            {'op':'create','shape':{'id':'sh-h2-new','type':'rounded','parent':'sh-g2','screen':'sh-s2','role':'nav-new','x':14010,'y':130,'w':100,'h':36,'fill':'#c86d3b','fill_opacity':1,'stroke':'#c86d3b','text_color':'#ffffff','label':'+ Pesanan Baru'}},
            {'op':'layout','action':'link','kind':'shared_instance','id':'sh-h2','template_id':'sh-h1'},
        ],include_image=False)
        before_hdr=self.client.call('inspect_canvas',canvas=self.ref(),scope={'kind':'region','x':13000,'y':100,'w':1260,'h':300},include_image=bool(ev_dir))
        bhmap={o['id']:o for o in before_hdr['result']['structuredContent']['objects']}
        self.assertEqual(bhmap['sh-h2']['inherited_geometry']['template_id'],'sh-h1')
        self.assertEqual(bhmap['sh-h2-new']['inherited_geometry']['template_id'],'sh-h1')
        # Shared width & 24px gap edit on template updates both screens atomically
        self.client.data('apply_edits',canvas=self.ref(),commands=[
            {'op':'resize','id':'sh-h1','changes':{'w':576}},
            {'op':'update','id':'sh-h1-list','changes':{'x':13268,'w':132}},
            {'op':'update','id':'sh-h1-new','changes':{'x':13424,'w':144}},
        ],include_image=False)
        after_hdr=self.client.call('inspect_canvas',canvas=self.ref(),scope={'kind':'region','x':13000,'y':100,'w':1260,'h':300},include_image=bool(ev_dir))
        ahmap={o['id']:o for o in after_hdr['result']['structuredContent']['objects']}
        self.assertAlmostEqual(ahmap['sh-h2']['w'],576,places=4)
        self.assertAlmostEqual(ahmap['sh-h2-new']['x']-(ahmap['sh-h2-list']['x']+ahmap['sh-h2-list']['w']),24,places=4)
        self.assertEqual(ahmap['sh-h1-list']['fill'],'#c86d3b')
        self.assertEqual(ahmap['sh-h2-new']['fill'],'#c86d3b')
        # Native Play routes work across both screens after shared geometry edit
        p1=self.client.data('start_preview',canvas=self.ref(),frame_id='sh-s1',include_image=False)
        self.assertEqual(p1['active_screen'],'sh-s1')
        p2=self.client.data('activate_preview_control',canvas=self.ref(),control_id='sh-h1-new',preview_revision=p1['preview_revision'],include_image=False)
        self.assertEqual(p2['active_screen'],'sh-s2')
        p3=self.client.data('activate_preview_control',canvas=self.ref(),control_id='sh-h2-list',preview_revision=p2['preview_revision'],include_image=False)
        self.assertEqual(p3['active_screen'],'sh-s1')
        p4=self.client.data('exit_preview',canvas=self.ref(),preview_revision=p3['preview_revision'],include_image=False)
        self.assertEqual(p4['mode'],'editor')
        # Save format-6 fixture & screenshots for CP6 evidence
        self.client.data('save_canvas',canvas=self.ref())
        if ev_dir:
            os.makedirs(ev_dir,exist_ok=True)
            for name,rep in (('headers-before.png',before_hdr),('headers-after.png',after_hdr)):
                im=next(c for c in rep['result']['content'] if c['type']=='image')
                with open(os.path.join(ev_dir,name),'wb') as f:
                    f.write(base64.b64decode(im['data']))
            with open(self.app.state()['path'],'r',encoding='utf-8') as f:
                saved=f.read()
            with open(os.path.join(ev_dir,'shared-headers.ldv.json'),'w',encoding='utf-8') as f:
                f.write(saved)
    def test_17_r1_html_layout_invariants(self):
        # Create card + HTML-owned photo, test compatible resume reflow & incompatible resume atomic rejection
        self.client.data('apply_edits',canvas=self.ref(),commands=[
            {'op':'create','shape':{'id':'r1-fr','type':'frame','label':'R1','x':15000,'y':100,'w':390,'h':500,'fill':'#faf7f2','fill_opacity':1}},
            {'op':'create','shape':{'id':'r1-card','type':'rounded','parent':'r1-grp','screen':'r1-fr','x':15024,'y':140,'w':220,'h':260,'fill':'#ffffff','fill_opacity':1}},
            {'op':'create','shape':{'id':'r1-title','type':'text','parent':'r1-grp','screen':'r1-fr','x':15036,'y':220,'w':196,'h':28,'fill':'none','stroke':'#2b2118','fit':'wrap','label':'Croissant'}},
            {'op':'create','shape':{'id':'r1-price','type':'text','parent':'r1-grp','screen':'r1-fr','x':15036,'y':256,'w':196,'h':24,'fill':'none','stroke':'#8a5a2b','label':'Rp 18.000'}},
            {'op':'create','shape':{'id':'r1-qty','type':'rounded','parent':'r1-grp','screen':'r1-fr','x':15036,'y':288,'w':196,'h':36,'fill':'#f5efe6','fill_opacity':1,'label':'- 1 +'}},
        ],include_image=False)
        self.client.data('compose_html',canvas=self.ref(),page_id='r1-photo-page',x=15036,y=152,width=196,include_image=False,
            html='<html><body><div id="photo" style="width:196px;height:60px;background:#f2e6d8"></div></body></html>')
        pg=self.client.data('inspect_html',canvas=self.ref(),page_id='r1-photo-page')
        photo_id=next(k for k,v in pg['html_page']['members'].items() if v=='#photo')
        self.client.data('apply_edits',canvas=self.ref(),commands=[
            {'op':'update','id':photo_id,'changes':{'parent':'r1-grp','screen':'r1-fr'}},
            {'op':'layout','action':'attach','kind':'card_stack','id':'r1-card','padding':12,'gap':8,
             'members':{'photo':photo_id,'title':'r1-title','price':'r1-price','quantity':'r1-qty'}},
        ],include_image=False)
        before_h={o['id']:o for o in self.client.data('inspect_canvas',canvas=self.ref(),scope={'kind':'frame','id':'r1-fr'},include_image=False)['objects']}['r1-card']['h']
        # Compatible resume grows #photo 60 -> 110 and reflows r1-card by +50
        self.client.data('compose_html',canvas=self.ref(),page_id='r1-photo-page',resume=True,include_image=False,
            html='<html><body><div id="photo" style="width:196px;height:110px;background:#e8d4bc"></div></body></html>')
        after_h={o['id']:o for o in self.client.data('inspect_canvas',canvas=self.ref(),scope={'kind':'frame','id':'r1-fr'},include_image=False)['objects']}['r1-card']['h']
        self.assertAlmostEqual(after_h,before_h+50,places=4)
        # Incompatible resume removing #photo rejects atomically on dry_run and commit without changing revision/history
        rev_pre=self.app.state()['revision']
        hist_pre=len(self.client.data('get_history',canvas=self.ref(),include_image=False)['items'])
        for dry in (True,False):
            bad=self.client.call('compose_html',canvas=self.ref(),page_id='r1-photo-page',resume=True,dry_run=dry,include_image=False,
                html='<html><body><p id="cap">Photo removed</p></body></html>')
            self.assertTrue(bad['result']['isError'],bad)
        self.assertEqual(self.app.state()['revision'],rev_pre)
        self.assertEqual(len(self.client.data('get_history',canvas=self.ref(),include_image=False)['items']),hist_pre)
        # Save and verify offline export reopens cleanly
        self.client.data('save_canvas',canvas=self.ref())
        with tempfile.TemporaryDirectory(prefix='ss-r1-reopen-') as td:
            copy_f=os.path.join(td,'reopen.ldv.json')
            out_svg=os.path.join(td,'out.svg')
            with open(self.app.state()['path'],'rb') as src, open(copy_f,'wb') as dst:
                dst.write(src.read())
            ex=subprocess.run([BIN,'export',copy_f,'--format','svg','--output',out_svg],text=True,capture_output=True,timeout=15)
            self.assertEqual(ex.returncode,0,ex.stderr)
    def test_18_r3_layout_geometry_boundaries(self):
        # Reject pen and arrow in shared_instance link and card_stack attach; accept box-driven vector icon
        self.client.data('apply_edits',canvas=self.ref(),commands=[
            {'op':'create','shape':{'id':'r3-pt','type':'rectangle','parent':'r3-pg1','x':16000,'y':100,'w':200,'h':60}},
            {'op':'create','shape':{'id':'r3-pm1','type':'pen','parent':'r3-pg1','role':'mark','x':16010,'y':110,'w':100,'h':20,'points':[[16010,110],[16110,130]]}},
            {'op':'create','shape':{'id':'r3-pi','type':'rectangle','parent':'r3-pg2','x':16300,'y':100,'w':200,'h':60}},
            {'op':'create','shape':{'id':'r3-pm2','type':'pen','parent':'r3-pg2','role':'mark','x':16310,'y':110,'w':20,'h':20,'points':[[16310,110],[16330,130]]}},
            {'op':'create','shape':{'id':'r3-at','type':'rectangle','parent':'r3-ag1','x':16000,'y':220,'w':200,'h':60}},
            {'op':'create','shape':{'id':'r3-am1','type':'arrow','parent':'r3-ag1','role':'dir','x':16010,'y':230,'w':80,'h':10}},
            {'op':'create','shape':{'id':'r3-ai','type':'rectangle','parent':'r3-ag2','x':16300,'y':220,'w':200,'h':60}},
            {'op':'create','shape':{'id':'r3-am2','type':'arrow','parent':'r3-ag2','role':'dir','x':16310,'y':230,'w':40,'h':10}},
        ],include_image=False)
        bad_pen=self.client.call('apply_edits',canvas=self.ref(),commands=[
            {'op':'layout','action':'link','kind':'shared_instance','id':'r3-pi','template_id':'r3-pt'},
        ],include_image=False)
        self.assertTrue(bad_pen['result']['isError'],bad_pen)
        bad_arr=self.client.call('apply_edits',canvas=self.ref(),commands=[
            {'op':'layout','action':'link','kind':'shared_instance','id':'r3-ai','template_id':'r3-at'},
        ],include_image=False)
        self.assertTrue(bad_arr['result']['isError'],bad_arr)
        # Supported box-driven shapes (ellipse + vector) link and inherit geometry cleanly
        self.client.data('apply_edits',canvas=self.ref(),commands=[
            {'op':'create','shape':{'id':'r3-vt','type':'rectangle','parent':'r3-vg1','x':16000,'y':340,'w':220,'h':64}},
            {'op':'create','shape':{'id':'r3-ve1','type':'ellipse','parent':'r3-vg1','role':'dot','x':16140,'y':352,'w':40,'h':40,'fill':'#c86d3b','fill_opacity':1}},
            {'op':'create','shape':{'id':'r3-vi','type':'rectangle','parent':'r3-vg2','x':16300,'y':340,'w':160,'h':48}},
            {'op':'create','shape':{'id':'r3-ve2','type':'ellipse','parent':'r3-vg2','role':'dot','x':16310,'y':350,'w':20,'h':20,'fill':'#2b6cb0','fill_opacity':1}},
            {'op':'layout','action':'link','kind':'shared_instance','id':'r3-vi','template_id':'r3-vt'},
        ],include_image=False)
        objs={o['id']:o for o in self.client.data('inspect_canvas',canvas=self.ref(),scope={'kind':'group','id':'r3-vg2'},include_image=False)['objects']}
        self.assertAlmostEqual(objs['r3-vi']['w'],220,places=4)
        self.assertAlmostEqual(objs['r3-ve2']['x'],16440,places=4)
        self.assertAlmostEqual(objs['r3-ve2']['w'],40,places=4)

if __name__=='__main__':unittest.main(verbosity=2)
