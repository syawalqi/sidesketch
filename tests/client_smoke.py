"""Use installed hosts to discover SideSketch tools, without model generation."""
import json
import os
import re
from pathlib import Path
import select
import shutil
import subprocess
import tempfile
import time

BIN=str(Path(os.environ.get('SIDESKETCH_TEST_BIN','build/sidesketch')).resolve())
results={}
catalog=json.loads(subprocess.check_output([BIN,'bridge','tools'],text=True))
required_tools={tool['name'] for tool in catalog}
if shutil.which('codex'):
    override='mcp_servers={sidesketch={command='+json.dumps(BIN)+',args=["mcp"]}}'
    with tempfile.TemporaryFile() as errors:
        p=subprocess.Popen(['codex','-c',override,'app-server','--listen','stdio://'],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=errors)
        buffer=b''
        def response(id,timeout=30):
            global buffer
            deadline=time.monotonic()+timeout
            while True:
                while b'\n' not in buffer:
                    wait=deadline-time.monotonic()
                    if wait<=0 or not select.select([p.stdout],[],[],max(wait,0))[0]:raise TimeoutError('Codex MCP discovery timeout')
                    data=os.read(p.stdout.fileno(),65536)
                    if not data:raise EOFError('Codex app-server exited')
                    buffer+=data
                line,buffer=buffer.split(b'\n',1);message=json.loads(line)
                if message.get('id')==id:return message
        def send(body):p.stdin.write((json.dumps(body)+'\n').encode());p.stdin.flush()
        try:
            send({'id':1,'method':'initialize','params':{'clientInfo':{'name':'sidesketch_validation','version':'1'},'capabilities':{'experimentalApi':True}}})
            init=response(1);assert 'error' not in init,init
            send({'method':'initialized'})
            send({'id':2,'method':'mcpServerStatus/list','params':{'serverName':'sidesketch','detail':'full'}})
            r=response(2);assert 'error' not in r,r
            entries=r['result'].get('data',r['result'].get('servers',[]))
            found=next(item for item in entries if item['name']=='sidesketch')
            tools=found.get('tools',{})
            assert required_tools.issubset(set(tools)),{'missing_tools':sorted(required_tools-set(tools)),'status':found.get('connectionStatus')}
            results['codex']={'tools':len(tools),'server_info':found.get('serverInfo'),'status':found.get('connectionStatus')}
        finally:
            p.stdin.close()
            try:p.wait(timeout=8)
            except subprocess.TimeoutExpired:p.terminate();p.wait(timeout=5)
            p.stdout.close()
    print(f'Codex: discovered {results["codex"]["tools"]} native tools',flush=True)
with tempfile.TemporaryDirectory(prefix='ss-host-smoke-') as directory:
    root=Path(directory)
    if shutil.which('hermes'):
        home=root/'hermes';home.mkdir()
        # JSON is valid YAML, avoiding a development-only YAML dependency.
        (home/'config.yaml').write_text(json.dumps({'mcp_servers':{'sidesketch':{'command':BIN,'args':['mcp']}}}))
        r=subprocess.run(['hermes','mcp','test','sidesketch'],env=os.environ|{'HERMES_HOME':str(home)},capture_output=True,text=True,timeout=45)
        Path('build/mcp-hermes-smoke.log').write_text(r.stdout+r.stderr)
        assert r.returncode==0,('Hermes connection failed; see build/mcp-hermes-smoke.log',r.returncode)
        results['hermes']={'exit_code':r.returncode,'output':r.stdout.strip()}
        print('Hermes: native MCP connection test passed',flush=True)
    if shutil.which('opencode'):
        # OpenCode v2's CLI talks to its existing service; verify the registered
        # server after setup rather than assuming CLI environment overrides it.
        r=subprocess.run(['opencode','mcp','list'],capture_output=True,text=True,timeout=45)
        Path('build/mcp-opencode-smoke.log').write_text(r.stdout+r.stderr)
        assert r.returncode==0,('OpenCode discovery failed; see build/mcp-opencode-smoke.log',r.returncode)
        assert 'sidesketch' in r.stdout,'Connect SideSketch with opencode mcp add --global first'
        assert any('sidesketch' in line and re.search(r'\bconnected\b',line.lower()) for line in r.stdout.splitlines()),r.stdout
        results['opencode']={'exit_code':r.returncode,'output':r.stdout.strip()}
        print('OpenCode: native MCP discovery passed',flush=True)
Path('build/mcp-clients.json').write_text(json.dumps(results,indent=2)+'\n')
