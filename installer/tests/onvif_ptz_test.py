"""Run the patched ONVIF server natively against an imitated motor module. No camera needed.

  python3 installer/onvif_build.py --output DIR --cache DIR --zig ZIG
  python3 installer/tests/onvif_ptz_test.py DIR

Needs a C compiler and json-c with headers. The HTTP front end, the CGI, its patches and the
config conversion are the real ones; only the motor module is imitated.
"""
import base64,hashlib,http.client,os,re,shutil,socket,struct,subprocess,sys,tempfile,threading,time
from pathlib import Path
import xml.etree.ElementTree as ET

INSTALLER=Path(__file__).resolve().parent.parent
sys.path.insert(0,str(INSTALLER))
from onvif import configuration

USER,PASSWORD='tester','secret1234'
MAX_X,MAX_Y=3900,750


class Motor(threading.Thread):
    """The module's answers: clamped targets, mirrored pictures, parked and busy lenses."""
    def __init__(self,path):
        super().__init__(daemon=True)
        self.sock=socket.socket(socket.AF_UNIX,socket.SOCK_DGRAM);self.sock.bind(path)
        self.reset()
    def reset(self,x=1950,y=375,flipped=0,result=0,silent=False,moving=0):
        self.x,self.y,self.flipped,self.result,self.silent,self.moving=x,y,flipped,result,silent,moving;self.seen=[]
    def run(self):
        while True:
            data,peer=self.sock.recvfrom(64)
            magic,op,x,y=struct.unpack('<IIii',data);assert magic==0x315a5450
            self.seen.append((op,x,y))
            if self.silent:continue
            if self.result==0 and op in (1,2):
                sign=-1 if self.flipped else 1
                if op==1:x,y=self.x+sign*x,self.y+sign*y
                self.x,self.y=min(max(x,0),MAX_X),min(max(y,0),MAX_Y)
            self.sock.sendto(struct.pack('<IIiiiiII',magic,self.result,self.x,self.y,self.x,self.y,self.moving,self.flipped),peer)


def native_build(work,out,path,positions):
    source=next(work.glob('onvif_simple_server-*'));tom=next(work.glob('libtomcrypt-*'))
    (out/'shim/sys').mkdir(parents=True)
    for name in ('sys/reboot.h','sys/prctl.h'):(out/'shim'/name).write_text('#include <unistd.h>\n')
    include=next(p for p in map(Path,('/opt/homebrew','/usr/local','/usr')) if (p/'include/json-c/json.h').is_file())
    extra=[]
    if sys.platform=='darwin':
        # Linux names that the unused parts of upstream need; the test machine is never restarted.
        (out/'shim/mac.h').write_text('#include <unistd.h>\n#include <pthread.h>\n#include <sys/ioctl.h>\n#include <net/if.h>\n'
            '#define RB_AUTOBOOT 0\n#define reboot(x) (-1)\n#define ifr_hwaddr ifr_addr\n#define SIOCGIFHWADDR SIOCGIFADDR\n'
            '#define pthread_condattr_setclock(a,c) 0\n#define sem_timedwait(s,t) sem_wait(s)\n')
        extra=['-include',out/'shim/mac.h']
    files=['onvif_simple_server.c','device_service.c','media_service.c','media2_service.c','ptz_service.c','events_service.c',
           'deviceio_service.c','fault.c','conf.c','utils.c','log.c','ezxml_wrapper.c','ezxml/ezxml.c']
    subprocess.run(['cc','-w','-g','-fsanitize=address,undefined','-D_GNU_SOURCE','-D_DARWIN_C_SOURCE','-DEUFY_PTZ_HOST_TEST',*extra,
        f'-DEUFY_PTZ_SOCKET="{path}"',f'-DEUFY_PTZ_POSITIONS="{positions}"','-I',out/'shim','-I',tom/'src/headers','-I',include/'include',
        '-DLTC_NOTHING','-DLTC_SHA1','-DLTC_BASE64','-DLTC_NO_TEST','-DARGTYPE=4',*[source/f for f in files],
        *[tom/f for f in ('src/hashes/sha1.c','src/misc/base64/base64_encode.c','src/misc/base64/base64_decode.c')],
        '-L',include/'lib','-ljson-c','-lm','-o',out/'onvif_simple_server'],check=True,cwd=source)
    subprocess.run(['cc','-w','-g','-DEUFY_HTTP_HOST_TEST',INSTALLER/'assets/onvif_http.c','-o',out/'onvif-http'],check=True)
    for folder in source.glob('*_files'):shutil.copytree(folder,out/folder.name)


def tag(e):return e.tag.rsplit('}',1)[-1]
def first(root,name):return next((e for e in root.iter() if tag(e)==name),None)


class Client:
    def __init__(self,port):self.port=port
    def __call__(self,service,body,password=PASSWORD,ns='http://www.onvif.org/ver20/ptz/wsdl'):
        nonce=os.urandom(20);created=time.strftime('%Y-%m-%dT%H:%M:%SZ',time.gmtime())
        digest=base64.b64encode(hashlib.sha1(nonce+created.encode()+password.encode()).digest()).decode()
        text=f'''<s:Envelope xmlns:s="http://www.w3.org/2003/05/soap-envelope" xmlns:n="{ns}" xmlns:tt="http://www.onvif.org/ver10/schema"><s:Header><Security xmlns="http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-wssecurity-secext-1.0.xsd"><UsernameToken><Username>{USER}</Username><Password>{digest}</Password><Nonce>{base64.b64encode(nonce).decode()}</Nonce><Created>{created}</Created></UsernameToken></Security></s:Header><s:Body>{body}</s:Body></s:Envelope>'''
        c=http.client.HTTPConnection('127.0.0.1',self.port,timeout=15)
        c.request('POST','/onvif/'+service,text,{'Content-Type':'application/soap+xml'})
        r=c.getresponse();data=r.read()
        if not data:return r.status,None
        # Content-Length must be exact, or strict clients hang or cut the answer.
        assert int(r.getheader('Content-Length'))==len(data),(r.getheader('Content-Length'),len(data))
        return r.status,ET.fromstring(data)


def main(output):
    run=Path(tempfile.mkdtemp(prefix='ptz',dir='/tmp'));run.chmod(0o700)
    checks=0
    def check(name,ok,detail=''):
        nonlocal checks
        if not ok:raise SystemExit(f'FAILED: {name} {detail}')
        checks+=1;print('ok  '+name,flush=True)
    server=None
    try:
        positions=run/'config';native_build(Path(output).resolve()/'work',run,run/'control',positions)
        motor=Motor(str(run/'control'));motor.start()
        # The camera's own conversion from the stored template, with and without the module.
        native=run/'record.ini';native.write_text(f'[recordinfo]\nnas_enable=1\nnas_auth_mode=2\nnas_auth_user={USER}\nnas_auth_passwd={PASSWORD}\n')
        template=run/'template';template.write_text(configuration('T8410P','lo0' if sys.platform=='darwin' else 'lo','user','password1'))
        def convert(ptz):
            return subprocess.run(['awk','-v','codec=h264','-v',f'ptz={ptz}','-f',INSTALLER/'assets/onvif_config.awk',native,template],capture_output=True,text=True)
        on,off=convert('1'),convert('0')
        check('config conversion',on.returncode==off.returncode==0 and '\nptz=1\nmin_step_x=-1\n' in on.stdout and '\nptz=0\n' in off.stdout and 'step_x' not in off.stdout)
        check('config conversion refuses other values',convert('2').returncode!=0)
        check('same settings from the trial',configuration('T8410P','lo0','user','password1',ptz=True).count('ptz=1\nmin_step_x=-1\nmax_step_x=1\nmin_step_y=-1\nmax_step_y=1\n')==1)
        config=run/'live.conf';os.umask(0o077)
        with socket.socket() as s:s.bind(('127.0.0.1',0));port=s.getsockname()[1]
        def start(text):
            nonlocal server
            if server:server.terminate();server.wait()
            shutil.rmtree(run/'rt',ignore_errors=True);(run/'rt').mkdir(mode=0o700);config.unlink(missing_ok=True);config.write_text(text)
            server=subprocess.Popen(['./onvif-http','127.0.0.1',str(port),'300',str(config),str(run/'rt')],cwd=run,stderr=open(run/'err','ab'),env={**os.environ,'ASAN_OPTIONS':'detect_leaks=0'})
            for _ in range(100):
                if (run/'rt/http-ready').exists():return
                time.sleep(.05)
            raise SystemExit('The server did not start.')
        start(on.stdout);ask=Client(port)
        device,media='http://www.onvif.org/ver10/device/wsdl','http://www.onvif.org/ver10/media/wsdl'
        status,r=ask('device_service','<n:GetCapabilities><n:Category>All</n:Category></n:GetCapabilities>',ns=device)
        ptz=first(r,'PTZ');check('capabilities offer pan and tilt',ptz is not None and first(ptz,'XAddr').text.endswith('/onvif/ptz_service'))
        status,r=ask('device_service','<n:GetServices><n:IncludeCapability>false</n:IncludeCapability></n:GetServices>',ns=device)
        check('services list pan and tilt',any((e.text or '').endswith('/onvif/ptz_service') for e in r.iter()))
        status,r=ask('media_service','<n:GetProfiles/>',ns=media);conf=first(r,'PTZConfiguration')
        profile=first(r,'Profiles').get('token')
        check('profile has every move Home Assistant asks for',conf is not None and all(first(conf,n) is not None for n in
            ('DefaultContinuousPanTiltVelocitySpace','DefaultRelativePanTiltTranslationSpace','DefaultAbsolutePantTiltPositionSpace')))
        P=f'<n:ProfileToken>{profile}</n:ProfileToken>'
        def move(kind,part,x,y,space='',zoom=True):
            return ask('ptz_service',f'<n:{kind}>{P}<n:{part}><tt:PanTilt x="{x}" y="{y}"{space}/>'+('<tt:Zoom x="0.0"/>' if zoom else '')+f'</n:{part}></n:{kind}>')
        for name in ('GetNodes','GetConfigurations','GetServiceCapabilities'):
            status,r=ask('ptz_service',f'<n:{name}/>');check(name,status==200 and first(r,'Fault') is None)
            if name=='GetNodes':
                text=ET.tostring(r,encoding='unicode')
                check('only implemented spaces',text.count('TranslationSpaceFov')==0 and 'Zoom' not in text and first(r,'HomeSupported').text=='false')
                check('node ranges',[e.text for e in first(r,'AbsolutePanTiltPositionSpace').iter() if tag(e) in ('Min','Max')]==['-1.0','1.0','-1.0','1.0'])
        # Relative moves
        motor.reset();status,r=move('RelativeMove','Translation','0.1','0')
        check('right',status==200 and motor.seen==[(1,390,0)],motor.seen)
        motor.reset();move('RelativeMove','Translation','-0.1','0');check('left',motor.seen==[(1,-390,0)],motor.seen)
        motor.reset();move('RelativeMove','Translation','0','0.2');check('up',motor.seen==[(1,0,150)],motor.seen)
        motor.reset();move('RelativeMove','Translation','0','-0.2');check('down',motor.seen==[(1,0,-150)],motor.seen)
        motor.reset();status,r=move('RelativeMove','Translation','0.0','0.0');check('no distance moves nothing',status==200 and motor.seen==[])
        motor.reset();status,r=move('RelativeMove','Translation','0.1','0',' space="http://www.onvif.org/ver10/tptz/PanTiltSpaces/TranslationGenericSpace"');check('named space',status==200 and motor.seen==[(1,390,0)])
        bad=['1.01','-1.01','nan','inf','1e99','0.1;reboot','$(id)','','0x','9'*40]
        for value in bad:
            motor.reset();status,r=move('RelativeMove','Translation',value,'0');check(f'refuses {value[:12]!r}',status==500 and first(r,'Fault') is not None and motor.seen==[],motor.seen)
        motor.reset();status,r=move('RelativeMove','Translation','0.1','0',' space="http://www.onvif.org/ver10/tptz/PanTiltSpaces/TranslationSpaceFov"');check('refuses another space',status==500 and motor.seen==[])
        # Absolute moves
        for flipped,x,y,want in ((0,'-1','-1',(2,0,0)),(0,'1','1',(2,3900,750)),(0,'0','0',(2,1950,375)),(1,'1','1',(2,0,0)),(1,'-0.5','0',(2,2925,375))):
            motor.reset(flipped=flipped);status,r=move('AbsoluteMove','Position',x,y);check(f'absolute {x},{y} mirrored={flipped}',status==200 and motor.seen==[(0,0,0),want],motor.seen)
        # Continuous moves and Stop
        motor.reset();move('ContinuousMove','Velocity','0.1','0',zoom=False);check('continuous right',motor.seen==[(1,3900,0)],motor.seen)
        motor.reset();move('ContinuousMove','Velocity','0','-0.5',zoom=False);check('continuous down',motor.seen==[(1,0,-750)],motor.seen)
        motor.reset();move('ContinuousMove','Velocity','0','0',zoom=False);check('zero velocity stops',motor.seen==[(3,0,0)],motor.seen)
        motor.reset();status,r=ask('ptz_service',f'<n:Stop>{P}<n:PanTilt>true</n:PanTilt><n:Zoom>false</n:Zoom></n:Stop>');check('stop',status==200 and motor.seen==[(3,0,0)])
        motor.reset();status,r=ask('ptz_service',f'<n:Stop>{P}</n:Stop>');check('bare stop',status==200 and motor.seen==[(3,0,0)])
        motor.reset();status,r=ask('ptz_service',f'<n:Stop>{P}<n:PanTilt>false</n:PanTilt></n:Stop>');check('zoom-only stop leaves the lens alone',status==200 and motor.seen==[])
        # Status
        for flipped,x,y,want in ((0,0,750,('-1.0000','1.0000')),(1,0,750,('1.0000','-1.0000')),(1,1950,375,('0.0000','0.0000')),(0,1950,1100,('0.0000','1.0000'))):
            motor.reset(x=x,y=y,flipped=flipped,moving=1,result=1 if y>750 else 0);status,r=ask('ptz_service',f'<n:GetStatus>{P}</n:GetStatus>')
            place=first(first(r,'Position'),'PanTilt');check(f'status {x},{y} mirrored={flipped}',(place.get('x'),place.get('y'))==want and first(first(r,'MoveStatus'),'PanTilt').text=='MOVING')
        # Saved positions
        motor.reset();status,r=ask('ptz_service',f'<n:GetPresets>{P}</n:GetPresets>');check('no saved positions',status==200 and first(r,'Preset') is None)
        positions.write_text('name=Kamera\ncode=123-45-678\nsetup_id=AB12\npreset=1,0,0,Tür & <Flur>\npreset=12,3900,750,Bett, links\n')
        status,r=ask('ptz_service',f'<n:GetPresets>{P}</n:GetPresets>');got=[(e.get('token'),first(e,'Name').text,first(e,'PanTilt').get('x')) for e in r.iter() if tag(e)=='Preset']
        check('saved positions',got==[('1','Tür & <Flur>','-1.0000'),('12','Bett, links','1.0000')],got)
        check('setup code stays private','123-45-678' not in ET.tostring(r,encoding='unicode'))
        motor.reset();status,r=ask('ptz_service',f'<n:GotoPreset>{P}<n:PresetToken>12</n:PresetToken></n:GotoPreset>');check('go to position',status==200 and motor.seen==[(2,3900,750)],motor.seen)
        for token in ('2','012','1;id',''):
            motor.reset();status,r=ask('ptz_service',f'<n:GotoPreset>{P}<n:PresetToken>{token}</n:PresetToken></n:GotoPreset>');check(f'refuses position {token!r}',status==500 and motor.seen==[])
        good=positions.read_text()
        for label,text in (('out of range','preset=1,3901,0,A\n'),('duplicate','preset=1,0,0,A\npreset=1,0,0,B\n'),('unnamed','preset=1,0,0,\n'),('too many',''.join(f'preset={i},0,0,A\n' for i in range(9))),('too long','x'*3000)):
            positions.write_text(text);status,r=ask('ptz_service',f'<n:GetPresets>{P}</n:GetPresets>');check('ignores a file that is '+label,status==200 and first(r,'Preset') is None)
        positions.write_text(good);positions.chmod(0o644);status,r=ask('ptz_service',f'<n:GetPresets>{P}</n:GetPresets>');check('ignores a file others can read',first(r,'Preset') is None)
        # Refusals
        for code,reason in ((1,'Lens parked'),(2,'Lens busy'),(3,'Motor failed'),(99,'Motor failed')):
            motor.reset(result=code);status,r=move('RelativeMove','Translation','0.1','0');check('fault: '+reason,status==500 and reason in ET.tostring(r,encoding='unicode'))
        motor.reset(result=1);status,r=ask('ptz_service',f'<n:Stop>{P}</n:Stop>');check('stopping a parked lens is fine',status==200)
        motor.reset(silent=True);t=time.time();status,r=move('RelativeMove','Translation','0.1','0');check('silent module',status==500 and time.time()-t<4)
        motor.reset();status,r=ask('ptz_service','<n:Stop><n:ProfileToken>Other</n:ProfileToken></n:Stop>');check('unknown profile',status==500 and motor.seen==[])
        for method in ('SetPreset','RemovePreset','SetHomePosition','GotoHomePosition','SetConfiguration'):
            motor.reset();status,r=ask('ptz_service',f'<n:{method}>{P}</n:{method}>');check('blocks '+method,status==500 and motor.seen==[])
        motor.reset();status,r=ask('ptz_service',f'<n:RelativeMove>{P}<n:Translation><tt:PanTilt x="0.1" y="0"/></n:Translation></n:RelativeMove>',password='wrong12345');check('wrong password moves nothing',motor.seen==[] and first(r,'Fault') is not None)
        status,r=ask('device_service','<n:SystemReboot/>',ns=device);check('other control methods stay blocked',status==500)
        # Without the module the service is exactly as before.
        start(off.stdout);motor.reset()
        status,r=ask('device_service','<n:GetCapabilities><n:Category>All</n:Category></n:GetCapabilities>',ns=device);check('off: not advertised',first(r,'PTZ') is None)
        status,r=ask('media_service','<n:GetProfiles/>',ns=media);check('off: not in the profile',first(r,'PTZConfiguration') is None)
        status,r=move('RelativeMove','Translation','0.1','0');check('off: blocked',status==500 and motor.seen==[])
        errors=(run/'err').read_text(errors='replace');check('no memory errors','Sanitizer' not in errors and 'runtime error' not in errors,errors[:1500])
        print(f'\n{checks} checks passed.')
    finally:
        if server:server.terminate()
        shutil.rmtree(run,ignore_errors=True)


if __name__=='__main__':
    if len(sys.argv)!=2:raise SystemExit(__doc__)
    main(sys.argv[1])
