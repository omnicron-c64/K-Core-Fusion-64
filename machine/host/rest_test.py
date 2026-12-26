# SPDX-License-Identifier: GPL-2.0-or-later
# rest_test.py EXE: the REST API's calls against rest_test.exe (rest_test.cpp).
import http.client,json,os,subprocess,sys,tempfile,time,pathlib
exe=sys.argv[1]; root=pathlib.Path(tempfile.mkdtemp(prefix='rest')); [ (root/d).mkdir() for d in ('SD','Temp','USB0') ]
bad=0; n=0
def start(port,*a):
    f=open(root/f'log{port}','w+'); p=subprocess.Popen([exe,str(port),str(root),*a],stdout=f); time.sleep(.5); return p,f,port
def call(s,m,uri,body=None,h={}):
    c=http.client.HTTPConnection('127.0.0.1',s[2],timeout=5); c.request(m,uri,body,h); r=c.getresponse(); d=r.read(); c.close()
    try: j=json.loads(d)
    except Exception: j=None
    return r.status,j,d,r
pos=0
def acts(s):
    global pos
    t=open(root/f'log{s[2]}',encoding='latin1').read(); x=t[pos:]; pos=len(t); return x.split('\n')[:-1]
def check(what,ok,info=''):
    global bad,n
    n+=1
    if not ok: bad+=1; print('WRONG:',what,info)
def t(m,uri,status,err=None,log=None,body=None,h={},**want):
    acts(s); r=call(s,m,uri,body,h); a=acts(s); j=r[1] or {}
    check(f'{m} {uri}',r[0]==status,f'status {r[0]} {r[2][:200]}')
    if err is not None: check(f'{m} {uri} errors',j.get('errors')==([err] if isinstance(err,str) and err else err or []),j.get('errors'))
    if log is not None: check(f'{m} {uri} action',a==([log] if isinstance(log,str) else log),a)
    for k,v in want.items(): check(f'{m} {uri} {k}',j.get(k)==v,j.get(k))
    return r
J={'Content-Type':'application/json'}
def form(*files):
    b=b''
    for name,data in files: b+=b'--XyZ\r\nContent-Disposition: form-data; name="file"; filename="'+name.encode()+b'"\r\nContent-Type: application/octet-stream\r\n\r\n'+data+b'\r\n'
    return b+b'--XyZ--\r\n',{'Content-Type':'multipart/form-data; boundary=XyZ'}
s=start(8098)
try:
    prg=b'\x01\x08'+bytes(100); (root/'USB0/dir').mkdir(); (root/'USB0/dir/a b.prg').write_bytes(prg); (root/'USB0/d.d64').write_bytes(bytes(174848)); (root/'SD/network-key.txt').write_bytes(b'x'*32)
    # programs
    t('PUT','/v1/runners:run_prg?file=/Usb0/dir/a%20b.prg',200,'',"run 1 102 bytes 0108 'USB0:/dir/a b.prg' song 0")
    t('PUT','/v1/runners:load_prg?file=usb0/dir/a+b.prg',200,'',"run 0 102 bytes 0108 'USB0:/dir/a b.prg' song 0")
    t('PUT','/v1/runners:run_prg?file=/SD/network-key.txt',404,'Cannot open file',[])
    t('PUT','/v1/runners:run_prg?file=/Usb0/../SD/x',404,'Cannot open file',[])
    t('PUT','/v1/runners:run_prg?file=/Usb0/dir',404,'Cannot open file',[])
    t('POST','/v1/runners:run_prg',200,'',"run 1 102 bytes 0108 '' song 0",prg,{'Content-Type':'application/x-www-form-urlencoded'})
    t('POST','/v1/runners:run_prg',200,'',"run 1 102 bytes 0108 'x.prg' song 0",prg,{'Content-Disposition':'attachment; filename="x.prg"'})
    b,h=form(('g.sid',b'PSID'+bytes(200)),('g.ssl',b'\x01\x02'))
    t('POST','/v1/runners:sidplay?songnr=3',200,'',"run 3 204 bytes 5053 'g.sid' song 3",b,h)
    t('POST','/v1/runners:run_crt',200,'',"run 2 5 bytes 4336 '' song 0",b'C64 C')
    t('POST','/v1/runners:run_prg',415,['Error detected in file format','This is not a program.'],None,b'ab')
    for i,w in enumerate(('video','audio','palette')):
        t('PUT',f'/v1/streams/{w}:start?ip=192.168.1.20:12000',200,'',f'stream {i} 192.168.1.20:12000'); t('PUT',f'/v1/streams/{w}:stop',200,'',f'stream {i} off')
    t('PUT','/v1/streams/debug:start?ip=1.2.3.4',501,None,[]); t('PUT','/v1/streams/video:start?ip=bad:',400,'The address is not valid.')
    r=call(s,'PUT','/v1/streams/video:start'); check('stream without ip',r[0]==400 and not acts(s),r)
    t('POST','/v1/runners:modplay',200,'',"run 4 5 bytes 6162 '' song 0",b'abcde')
    # machine
    for c,k in (('reset',0),('reboot',1),('pause',2),('resume',3),('menu_button',4)): t('PUT','/v1/machine:'+c,200,'',f'machine {k}')
    r=t('GET','/v1/machine:menu_screen',200); check('menu size',len(r[2])==2000)
    t('PUT','/v1/machine:menu_button',200); t('GET','/v1/machine:menu_screen',404,'Menu screen unavailable.')
    t('PUT','/v1/machine:poweroff',501); t('GET','/v1/machine:debugreg',200,'',value='A5')
    t('PUT','/v1/machine:writemem?address=d020&data=0506',200,'',address='d020-d021')
    r=t('GET','/v1/machine:readmem?address=D01F&length=4',200); check('memory',r[2]==b'\0\5\6\0'); check('header',r[3].getheader('Content-Disposition')=='attachment')
    whole=bytes(i*7&255 for i in range(65536)); t('POST','/v1/machine:writemem?address=0',200,'',address='0000-ffff',body=whole)
    r=t('GET','/v1/machine:readmem?address=0000&length=65536',200); check('64 KB',r[2]==whole)
    r=t('GET','/v1/machine:readmem?address=100',200); check('256 bytes',r[2]==whole[256:512])
    t('POST','/v1/machine:writemem?address=1',400,'Memory write exceeds location $FFFF',body=whole)
    t('PUT','/v1/machine:writemem?address=c000&data='+'11'*128,200,''); t('PUT','/v1/machine:writemem?address=c000&data='+'11'*129,400)
    t('GET','/v1/machine:readmem?address=12345',400,'Invalid address'); t('GET','/v1/machine:readmem?address=0&length=99999999999',400,'Invalid length')
    # drives
    t('PUT','/v1/drives/a:mount?image=/Usb0/d.d64&mode=readonly',200,'',"mount 0 174848 bytes 'USB0:/d.d64' mode 1",file='/Usb0/d.d64')
    d=t('GET','/v1/drives',200,'')[1]['drives']; check('image',(d[0]['a']['image_file'],d[0]['a']['image_path'])==('d.d64','/Usb0/'),d)
    t('POST','/v1/drives/B:mount?type=d64',200,'',"mount 1 1000 bytes 'Temp:/upload/disk.d64' mode 100",bytes(1000),file='/Temp/upload/disk.d64')
    b,h=form(('..\\e/v:il?.d81',bytes(2000))); t('POST','/v1/drives/a:mount?mode=unlinked',200,'',"mount 0 2000 bytes 'Temp:/upload/v_il_.d81' mode 102",b,h,file='/Temp/upload/v_il_.d81',Ftype=1581)
    t('POST','/v1/drives/a:mount?type=d64',415,['Error detected in file format','This is not a disk.'],None,b'zz')
    t('PUT','/v1/drives/a:mount?image=/Usb0/d.d71',501)
    for c,k in (('remove',0),('reset',1),('on',2),('off',3),('unlink',4)): t('PUT','/v1/drives/b:'+c,200,'',f'drive 1 do {k}')
    t('PUT','/v1/drives/softiec:reset',400,"Invalid Drive 'softiec'"); t('PUT','/v1/drives:reset',400,"Invalid Drive ''"); t('PUT','/v1/drives/a:set_mode?mode=1541',200,'',mode=1541); t('PUT','/v1/drives/b:set_mode?mode=1571',501)
    # files
    t('GET','/v1/files/Usb0/dir/a%20b.prg:info',200,'',files={'path':'Usb0/dir/a b.prg','filename':'a b.prg','size':102,'extension':'PRG'})
    t('PUT','/v1/files/Temp/new.d64:create_d64?tracks=40&diskname=MY+DISK',200,'',['blank 0 MY DISK','write Temp:/new.d64 196608'],bytes_written=196608,diskname='MY DISK')
    t('PUT','/v1/files/Temp/new.d64:create_d64',500,'FILE EXISTS'); t('PUT','/v1/files/Temp/n.d81:create_d81',200,'',diskname='n',bytes_written=819200)
    t('PUT','/v1/files/Nowhere/new.d64:create_d64',500); t('PUT','/v1/files/Temp/x.dnp:create_dnp?tracks=5',501)
    t('PUT','/v1/files/Temp/%C3%A4.d64:create_d64',200,'',path='Temp/ä.d64')
    # settings
    def put(c,i,v,st=200,e='',**k): return t('PUT','/v1/configs/'+c.replace(' ','%20')+'/'+i.replace(' ','%20').replace('$','%24')+'?value='+v.replace(' ','%20').replace('+','%2B').replace('$','%24'),st,e,**k)
    def get(c,i): return call(s,'GET','/v1/configs/'+c.replace(' ','%20')+'/'+i.replace(' ','%20'))[1][c][i]['current']
    for c in [k for k in call(s,'GET','/v1/configs')[1]['categories']]:
        for i,v in call(s,'GET','/v1/configs/'+c.replace(' ','%20')+'/*')[1][c].items():
            if 'values' in v: vals=v['values']
            else: vals=[str(x) for x in range(v['min'],v['max']+1)]
            check(f'{c}/{i} current',v['current'] in v.get('values',range(8,12)),v)
            check(f'{c}/{i} default',v['default'] in v.get('values',range(8,12)),v)
            for x in vals+[str(v['default'])]:
                put(c,i,x); g=get(c,i); check(f'{c}/{i}={x}',str(g)==x,g)
    U='U64 Specific Settings'
    put(U,'CPU Speed','8'); check('8',get(U,'CPU Speed')==' 8'); t('PUT','/v1/configs/u64*/cpu*/64',200,''); check('64',get(U,'CPU Speed')=='64')
    put('Drive B Settings','Drive Bus ID','9'); put('Drive A Settings','Drive Bus ID','8'); check('two numbers',get('Drive B Settings','Drive Bus ID')==9)
    put('Drive A Settings','Drive Bus ID','12',400,'Value 12 is outside of the allowable range (8-11)'); put('Drive A Settings','Drive Bus ID','9'); check('swapped',get('Drive B Settings','Drive Bus ID')==8)
    put('SID Addressing','UltiSID 1 Address','$D500',400,"Value '$D500' is not a valid choice for item UltiSID 1 Address")
    put('C64 and Cartridge Settings','REU Size','8 MB'); check('REU stays off',get('C64 and Cartridge Settings','RAM Expansion Unit')=='Disabled'); put('C64 and Cartridge Settings','RAM Expansion Unit','Enabled'); check('REU size',get('C64 and Cartridge Settings','REU Size')=='8 MB')
    t('PUT','/v1/configs:save_to_flash',200,'','save')
    t('POST','/v1/configs',200,'',body=json.dumps({U:{'CPU Speed':'20','Turbo Control':'Off'},'Drive A Settings':{'Drive Bus ID':10}}),h=J); check('posted',(get(U,'CPU Speed'),get('Drive A Settings','Drive Bus ID'))==('20',10))
    t('POST','/v1/configs',400,["'Nix' is not a valid configuration category name.","'Nix' is not a valid item name in category 'U64 Specific Settings'.","Value given for 'Turbo Control' cannot be of type boolean.","Element 'Audio Mixer' should be an object."],body=json.dumps({'Nix':{},U:{'Nix':1,'CPU Speed':'24','Turbo Control':True},'Audio Mixer':3}),h=J); check('the rest works',get(U,'CPU Speed')=='24')
    t('PUT','/v1/configs/U64*:load_from_flash',200,'',loaded=[U]); check('loaded',(get(U,'CPU Speed'),get('Drive A Settings','Drive Bus ID'))==('64',10))
    t('PUT','/v1/configs:load_from_flash',200,''); check('loaded all',get('Drive A Settings','Drive Bus ID')==9)
    t('PUT','/v1/configs:reset_to_default',200,''); check('reset',(get(U,'CPU Speed'),get('Drive A Settings','Drive Bus ID'))==(' 1',8)); t('PUT','/v1/configs/a/b:save_to_flash',400,'Path depth exceeds 1.')
    # JSON that is wrong
    for x,e in (('',412),('{',400),('{"a"',400),('{"a":}',400),('[1,2',400),('{"a":1,}',400),('{"a":"\\u12',400),('nonsense',400),('['*50,400),('{}x',400),('"'+'x'*30000,400),('['+'1,'*2000+'1]',400)): t('POST','/v1/configs',e,body=x,h=J)
    t('POST','/v1/configs',400,"Content type should be 'application/json'.",body='{}'); t('POST','/v1/configs',400,'Root is not an object.',body='[]',h=J)
    # keys
    def ev(*e,st=200,err='',log=None): return t('POST','/v1/machine:input',st,err,log,json.dumps({'events':list(e)}),J)
    K=lambda how,*i:{'kind':'keyboard','transition':how,'inputs':list(i)}
    r=ev(K('press','left_shift'),K('tap','a'),K('release','left_shift'),log=['hold 0000000000008000 0 0','hold 0000000000008400 0 0','hold 0000000000008000 0 0','hold 0000000000000000 0 0']); check('tapped',r[1]['keyboard']['inputs']==['a'],r[1])
    r=ev({'kind':'joystick','port':2,'transition':'press','inputs':['up','fire']}); check('joy',r[1]['joysticks'][1]['inputs']==['up','fire']); ev({'kind':'release_all'},log='hold 0000000000000000 0 0')
    r=ev(K('tap','restore')); check('restore',r[1]['keyboard']['inputs']==['restore'])
    for e,m in ((K('press','restore'),'`restore` is only valid with transition `tap`.'),(K('tap','ä'),None),(K('tap','a','a'),'`a` appears more than once in `inputs`.'),(K('tap'),'`inputs` must contain 1..8 entries.'),(K('hit','a'),'`transition` must be one of `press`, `release`, or `tap`.'),({'kind':'joystick','transition':'tap','inputs':['up'],'port':3},'`port` must be 1 or 2.'),({**K('tap','a'),'x':1},'Unknown field `x`.'),({'kind':'x'},'`kind` must be one of `keyboard`, `joystick`, or `release_all`.'),(5,'Each event must be an object.')):
        ev(K('press','b'),e,st=400,err=m,log=[])
    t('POST','/v1/machine:input',400,'`events` must contain 1..64 entries.',body='{"events":[]}',h=J); t('POST','/v1/machine:input',400,'JSON body is too large.',body=' '*5000,h=J)
    ev(*[K('press','a')]*64)
    # long and odd addresses
    for u in ('/v1/'+'a/'*1000,'/v1/drives/'+'%41'*600+':reset','/v1/version?'+'a=b&'*400,'/v1/files/'+'x'*1900+':info','/v1/%','/v1/configs/%zz','/v1/:','/v1/::::','/v1/version?=','/v1/machine:readmem?address=&length='): check(u[:40],call(s,'GET',u)[0] in (400,404))
    # who may
    t('PUT','/v1/machine:reset',403,None,[],h={'Origin':'http://evil.example'}); t('PUT','/v1/machine:reset',200,h={'Origin':'http://127.0.0.1:8098'}); t('GET','/v1/version',403,h={'Host':'evil.example'}); t('GET','/v1/version',200,h={'Host':'kcore64.lan'}); t('GET','/v1/version',200,h={'Host':'kcore64'})
finally: s[0].kill()
s=start(8097,'Geheim'); pos=0
try:
    for h,c in (({},403),({'X-Password':'geheim'},403),({'X-Password':'Geheim!'},403),({'X-Password':'Gehei'},403),({'x-password':'Geheim'},200)): t('GET','/v1/version',c,'' if c==200 else 'Forbidden.',h=h)
    t('GET','/v1/nothing',404)
finally: s[0].kill()
print(f'{n} checks, {bad} wrong')
sys.exit(bad!=0)
