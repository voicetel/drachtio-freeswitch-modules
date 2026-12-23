#!/usr/bin/env python3
# Drives mod_deepgram_transcribe in a real FreeSWITCH with loopback calls, against
# a stand-in for Deepgram's /v1/listen and /v2/listen on 127.0.0.1:443. Started by
# container.sh. Standard library only: the FreeSWITCH image has no websockets.
#
# The mock's behaviour is selected by the request: keyterm=REFUSE answers the
# upgrade with 400, keyterm=DROP closes after five frames.
import base64, hashlib, json, os, re, socket, ssl, struct, subprocess, sys, threading, time

MOD = '/usr/local/freeswitch/lib/freeswitch/mod'
conns = []

def rd(s, n):
    b = b''
    while len(b) < n:
        c = s.recv(n - len(b))
        if not c: raise EOFError
        b += c
    return b

def send(s, obj):
    p = json.dumps(obj).encode()
    h = b'\x81' + (bytes([len(p)]) if len(p) < 126 else b'\x7e' + struct.pack('>H', len(p)))
    s.sendall(h + p)

def turn(ev, text, **kw):
    return dict(type='TurnInfo', event=ev, turn_index=0, transcript=text, words=[], **kw)

def serve(s):
    try:
        s = ctx.wrap_socket(s, server_side=True)
        req = b''
        while b'\r\n\r\n' not in req: req += s.recv(4096)
        req = req.decode()
        c = dict(path=req.split()[1], req=req, frames=[])
        conns.append(c)
        if 'keyterm=REFUSE' in c['path']:
            s.sendall(b'HTTP/1.1 400 Bad Request\r\ndg-error: mock refusal\r\nContent-Length: 0\r\n\r\n'); s.close(); return
        key = re.search(r'Sec-WebSocket-Key: *(\S+)', req, re.I).group(1)
        acc = base64.b64encode(hashlib.sha1((key + '258EAFA5-E914-47DA-95CA-C5AB0DC85B11').encode()).digest()).decode()
        s.sendall(('HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: %s\r\n\r\n' % acc).encode())
        while True:
            a, b = rd(s, 2)
            n = b & 127
            if n == 126: n = struct.unpack('>H', rd(s, 2))[0]
            elif n == 127: n = struct.unpack('>Q', rd(s, 8))[0]
            m = rd(s, 4); p = bytes(x ^ m[i % 4] for i, x in enumerate(rd(s, n)))
            op = a & 15
            c['frames'].append(('bin', n) if op == 2 else ('txt', p.decode()) if op == 1 else ('ctl', op))
            if op == 2 and len(c['frames']) == 1 and '/v2/' in c['path']:
                send(s, dict(type='Connected', sequence_id=0))
                for t in (turn('Update', ''), turn('StartOfTurn', 'Hi'), turn('Update', 'Hi I'), turn('EagerEndOfTurn', 'Hi I'),
                          turn('TurnResumed', ''), turn('EndOfTurn', 'Hi I am', trigger='model')): send(s, t)
                send(s, dict(type='Warning', code='MOCK', description='w'))
            if op == 2 and len(c['frames']) == 1 and '/v1/' in c['path']:
                for t in ('', 'nova text'):
                    send(s, dict(type='Results', is_final=True, channel=dict(alternatives=[dict(transcript=t)])))
            if 'keyterm=DROP' in c['path'] and len(c['frames']) == 5: s.close(); return
            if op == 1 and b'CloseStream' in p:
                s.close(); return
    except Exception as e:
        if not isinstance(e, EOFError): print('mock:', repr(e))

os.makedirs('/t', exist_ok=True); os.chdir('/t')
subprocess.run('openssl req -x509 -newkey rsa:2048 -nodes -keyout k.pem -out c.pem -days 2 -subj /CN=api.deepgram.com '
               '-addext subjectAltName=DNS:api.deepgram.com', shell=True, check=True, stderr=subprocess.DEVNULL)
ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER); ctx.load_cert_chain('c.pem', 'k.pem')
ls = socket.create_server(('127.0.0.1', 443))
def acc():
    while True: threading.Thread(target=serve, args=(ls.accept()[0],), daemon=True).start()
threading.Thread(target=acc, daemon=True).start()

os.makedirs('conf', exist_ok=True); os.makedirs('log', exist_ok=True); os.makedirs('db', exist_ok=True)
mods = 'mod_commands mod_event_socket mod_loopback mod_dptools mod_dialplan_xml mod_tone_stream mod_logfile mod_deepgram_transcribe'.split()
open('conf/freeswitch.xml', 'w').write('''<document type="freeswitch/xml"><section name="configuration">
<configuration name="modules.conf"><modules>%s</modules></configuration>
<configuration name="switch.conf"><settings><param name="loglevel" value="debug"/></settings></configuration>
<configuration name="logfile.conf"><settings/><profiles><profile name="default"><settings><param name="logfile" value="/t/log/fs.log"/></settings><mappings><map name="all" value="debug,info,notice,warning,err,crit,alert"/></mappings></profile></profiles></configuration>
<configuration name="event_socket.conf"><settings><param name="listen-ip" value="127.0.0.1"/><param name="listen-port" value="8021"/><param name="password" value="x"/></settings></configuration>
</section><section name="dialplan"><context name="default"><extension name="t"><condition field="destination_number" expression="^9$"><action application="answer"/><action application="playback" data="tone_stream://%%(1000,0,440);loops=-1"/></condition></extension></context></section></document>'''
 % ''.join('<load module="%s"/>' % m for m in mods))
env = dict(os.environ, **({'LD_PRELOAD': os.environ['FS_PRELOAD'], 'ASAN_OPTIONS': 'detect_leaks=1:halt_on_error=0:detect_odr_violation=0'} if os.environ.get('FS_PRELOAD') else {}), SSL_CERT_FILE='/t/c.pem', DEEPGRAM_API_KEY='mock-key')
fs = subprocess.Popen(['/usr/local/freeswitch/bin/freeswitch', '-nf', '-nc', '-nonat', '-conf', '/t/conf', '-log', '/t/log', '-db', '/t/db', '-mod', MOD],
                      env=env, stdin=subprocess.DEVNULL, stdout=open('/t/out.log', 'w'), stderr=subprocess.STDOUT)

class Esl:
    def __init__(self):
        for _ in range(60):
            try: self.s = socket.create_connection(('127.0.0.1', 8021)); break
            except OSError: time.sleep(.5)
        self.f = self.s.makefile('rb'); self.msg(); self.cmd('auth x')
    def msg(self):
        h = {}
        while True:
            l = self.f.readline().decode()
            if not l: raise EOFError
            l = l.strip()
            if not l:
                if h: break
                continue
            k, _, v = l.partition(': '); h[k] = v
        return h, self.f.read(int(h.get('Content-Length', 0))).decode()
    def cmd(self, c):
        self.s.sendall((c + '\n\n').encode()); return self.msg()
    def api(self, c): return self.cmd('api ' + c)[1].strip()

api = Esl(); ev = Esl(); events = []
time.sleep(2)
ev.cmd('event json CUSTOM deepgram_transcribe::transcription deepgram_transcribe::connect deepgram_transcribe::connect_failed deepgram_transcribe::disconnect deepgram_transcribe::buffer_overrun')
def pump():
    try:
        while True:
            _, b = ev.msg(); events.append(json.loads(b))
    except Exception: pass
threading.Thread(target=pump, daemon=True).start()

def scenario(name, vars, args, secs=1.53, hangup=False, orig='loopback/9/default &park()'):
    del events[:]; n = len(conns)
    r = api.api('originate ' + orig); uuid = r.split()[-1]
    for k, v in vars.items(): api.api('uuid_setvar %s %s %s' % (uuid, k, v))
    start = api.api('uuid_deepgram_transcribe %s start %s' % (uuid, args))
    time.sleep(secs)
    if hangup: api.api('uuid_kill ' + uuid)
    elif start.startswith('+OK'): api.api('uuid_deepgram_transcribe %s stop' % uuid)
    time.sleep(.6)
    api.api('hupall'); time.sleep(.3)
    c = conns[n] if len(conns) > n else None
    got = []
    for e in events:
        sub = e['Event-Subclass'].split('::')[1]; b = json.loads(e.get('_body') or '{}')
        got.append(sub if sub != 'transcription' else b.get('event') or b.get('type'))
        if sub == 'connect_failed': got.append(b)
    print('\n##', name, '->', start); print('path  ', c and c['path']); print('events', got)
    if c:
        sizes = [f[1] for f in c['frames'] if f[0] == 'bin']
        print('chunks', {x: sizes.count(x) for x in sorted(set(sizes))}, 'last3', c['frames'][-3:])
    return start, c, got

fails = []
def check(what, ok):
    print('  ', 'PASS' if ok else 'FAIL', what)
    if not ok: fails.append(what)

F = dict(DEEPGRAM_SPEECH_MODEL='flux-general-en')
print('module:', api.api('module_exists mod_deepgram_transcribe'), api.api('version'))
st, c, g = scenario('flux interim', dict(F, DEEPGRAM_SPEECH_EAGER_EOT_THRESHOLD='0.5', DEEPGRAM_SPEECH_KEYTERMS='VoiceML,Free SWITCH', DEEPGRAM_SPEECH_ENDPOINTING='300'), 'en-US interim mono')
check('path', c['path'] == '/v2/listen?model=flux-general-en&encoding=linear16&sample_rate=8000&eager_eot_threshold=0.5&keyterm=VoiceML&keyterm=Free%20SWITCH')
check('auth', 'token mock-key' in c['req'].lower())
check('events', g == ['connect', 'Connected', 'StartOfTurn', 'Update', 'EagerEndOfTurn', 'TurnResumed', 'EndOfTurn', 'Warning'])
b = [f[1] for f in c['frames'] if f[0] == 'bin']
check('80ms chunks', len(b) > 10 and all(x == 1280 for x in b[:-1]))
check('CloseStream last', c['frames'][-1] == ('txt', '{"type": "CloseStream"}'))
_, c, g = scenario('flux without interim, redacted', dict(F, DEEPGRAM_SPEECH_REDACT='numbers'), 'en-US')
check('redact sent', c['path'].endswith('&redact=numbers'))
check('same events without interim', g == ['connect', 'Connected', 'StartOfTurn', 'Update', 'EagerEndOfTurn', 'TurnResumed', 'EndOfTurn', 'Warning'])
partial = 0
for i in range(4):
    _, c, g = scenario('flux hangup %d' % i, F, 'en-US interim', secs=1.0 + i * .02, hangup=True)
    b = [f for f in c['frames'] if f[0] == 'bin']; partial += b[-1][1] < 1280
    check('CloseStream after all audio', c['frames'][-1][0] == 'txt')
check('a partial tail chunk was flushed at least once', partial > 0)
st, c, g = scenario('flux stereo', F, 'en-US interim stereo', .3); check('refused', st.startswith('-ERR') and c is None)
st, c, g = scenario('flux bad eot', dict(F, DEEPGRAM_SPEECH_EOT_THRESHOLD='2'), 'en-US', .3); check('refused', st.startswith('-ERR') and c is None)
st, c, g = scenario('flux too long', dict(F, DEEPGRAM_SPEECH_KEYTERMS=','.join(['longkeyterm'] * 300)), 'en-US', .3); check('refused', st.startswith('-ERR') and c is None)
st, c, g = scenario('flux 400', dict(F, DEEPGRAM_SPEECH_KEYTERMS='REFUSE'), 'en-US', .5); check('status+detail', any(isinstance(x, dict) and x.get('status') == 400 and x.get('detail') == 'mock refusal' for x in g))
st, c, g = scenario('multi', dict(DEEPGRAM_SPEECH_MODEL='flux-general-multi', DEEPGRAM_SPEECH_LANGUAGE_HINTS='en,es'), 'multi'); check('hints', c['path'].endswith('&language_hint=en&language_hint=es'))
st, c, g = scenario('nova-3', dict(DEEPGRAM_SPEECH_MODEL='nova-3', DEEPGRAM_SPEECH_EOT_THRESHOLD='0.7'), 'en-US interim')
check('v1 path unchanged', c['path'] == '/v1/listen?model=nova-3&language=en-US&interim_results=true&encoding=linear16&sample_rate=8000')
check('20ms frames', [f[1] for f in c['frames'] if f[0] == 'bin'].count(320) > 50)
check('events', g == ['connect', 'Results'])
st, c, g = scenario('nova-3 stereo', dict(DEEPGRAM_SPEECH_MODEL='nova-3'), 'en-US stereo'); check('multichannel', 'multichannel=true&channels=2' in c['path'])
st, c, g = scenario('flux far-end drop', dict(F, DEEPGRAM_SPEECH_KEYTERMS='DROP'), 'en-US'); check('disconnect delivered', 'disconnect' in g)
st, c, g = scenario('nova stereo, two-sided', dict(DEEPGRAM_SPEECH_MODEL='nova-3'), 'en-US stereo', orig='loopback/9/default 9 XML default')
check('640-byte stereo frames', c and [f[1] for f in c['frames'] if f[0] == 'bin'].count(640) > 50)
api.api('global_setvar loopback_initial_codec=L16@16000h')
st, c, g = scenario('flux resampled 16k', F, 'en-US', orig='loopback/9/default &park()'); api.api('global_setvar loopback_initial_codec=')
b = [f[1] for f in c['frames'] if f[0] == 'bin']; check('chunks >= 80ms after resample', len(b) > 10 and all(x >= 1280 for x in b[:-1]))
check('resampler really ran', 'resampling from 16000 to 8000' in open('/t/log/fs.log', errors='replace').read())
n = len(conns); u = api.api('originate loopback/9/default &park()').split()[-1]; api.api('uuid_setvar %s DEEPGRAM_SPEECH_MODEL flux-general-en' % u)
ok = 0
for i in range(40):
    ok += api.api('uuid_deepgram_transcribe %s start en-US interim' % u).startswith('+OK'); time.sleep((i % 5) * .03)
    if i % 2: api.api('uuid_deepgram_transcribe %s stop' % u)
api.api('hupall'); time.sleep(2)
print('\n## churn', ok, 'starts', len(conns) - n, 'connections'); check('40 starts, 40 connections', ok == 40 and len(conns) - n == 40)
m = open('/proc/%d/maps' % fs.pid).read(); check('sanitizer runtime matches the request', ('libasan' in m) == bool(os.environ.get('FS_PRELOAD')))
print('unload:', api.api('unload mod_deepgram_transcribe'))
check('fs alive', fs.poll() is None and 'UP' in api.api('status'))
print('\n-- module ERR/WARNING log lines'); os.system("grep -E '\\[(ERR|WARNING|CRIT)\\]' /t/log/fs.log | grep -iE 'deepgram|dg_|audiopipe|flux' | cut -c1-230")
try: api.api('fsctl shutdown now')
except Exception: pass
try: print('fs exit', fs.wait(90))
except Exception: print('shutdown timed out'); fs.kill()
print('\nRESULT', 'PASS' if not fails else fails); sys.exit(bool(fails))
