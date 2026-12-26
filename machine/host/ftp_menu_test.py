#!/usr/bin/env python3
"""The menu's FTP client, by its keys, against ftp_server.py.
ftp_menu_test.py MENU_TEST CHARGEN WORKFOLDER"""
import sys,os,subprocess,shutil,json,hashlib,time,concurrent.futures as cf
exe,font,work=[os.path.abspath(x) for x in sys.argv[1:4]]; here=os.path.dirname(os.path.abspath(__file__))
def data(n,s=1):
    o=bytearray(); x=s
    while len(o)<n: x=(x*1103515245+12345)&0x7fffffff; o+=x.to_bytes(4,'little')
    return bytes(o[:n])
def tree(p):
    o={}
    for d,ds,fs in os.walk(p):
        for x in ds: o[os.path.relpath(os.path.join(d,x),p).replace('\\','/')+'/']=None
        for x in fs: o[os.path.relpath(os.path.join(d,x),p).replace('\\','/')]=hashlib.md5(open(os.path.join(d,x),'rb').read()).hexdigest()
    return o
SRV={'readme.txt':b'Hello\n','games/a b.prg':b'\1\x08'+data(5000),'games/big.d64':data(174848),'games/deep/x/y.bin':data(70000),'games/empty.bin':b'','games/Same.prg':b'1','games/\u00e4 \u20ac.prg':b'umlaut','up/keep.txt':b'old','locked/x':b'x','secret.prg':b'no'}
SD={'one.prg':b'\1\x08'+data(100000,3),'dir/a.prg':data(40000,4),'dir/sub/b.d64':data(174848,5),'dir/keep.txt':b'new','empty.prg':b''}
bad=0; port=[2300]
def fill(d,files):
    shutil.rmtree(d,ignore_errors=True); os.makedirs(d)
    for n,b in files.items(): os.makedirs(os.path.dirname(os.path.join(d,n)),exist_ok=True); open(os.path.join(d,n),'wb').write(b)
def run(name,words,keys,env={},srv=SRV,site={},p=[0]):
    p[0]+=1; no=2300+p[0]; d=os.path.join(work,name); fill(d+'/srv',srv); fill(d+'/sd',SD)
    os.makedirs(d+'/sd/flash/config',exist_ok=True)
    if site is not None: json.dump({'ftp':[dict({'name':'Test','host':'127.0.0.1','port':no,'user':'test','password':'secret'},**site)]},open(d+'/sd/flash/config/ftp.json','w'))
    log=open(d+'/log','w',encoding='utf-8')
    s=subprocess.Popen([sys.executable,here+'/ftp_server.py',d+'/srv',str(no)]+words,stdout=log,stderr=log,env=dict(os.environ,PYTHONIOENCODING='utf-8'))
    try:
        for _ in range(100):
            time.sleep(.05)
            if 'ready' in open(d+'/log',encoding='utf-8').read(): break
        r=subprocess.run([exe,font,d+'/sd',d+'/s']+keys.split(),capture_output=True,timeout=50,env=dict(os.environ,**env))
        out=r.stdout.decode('latin1')
        if r.returncode: out+='\nCRASH %d'%r.returncode
    except subprocess.TimeoutExpired as e: out=(e.stdout or b'').decode('latin1')+'\nHANG'
    finally: s.kill(); s.wait(); log.close()
    open(d+'/out','w',encoding='latin1').write(out)
    return out,tree(d+'/srv'),tree(d+'/sd'),open(d+'/log',encoding='utf-8').read()
def check(name,ok,what=''):
    global bad
    print(('ok   ' if ok else 'BAD  ')+name+('' if ok else '  '+what)); bad+=not ok
h=lambda b:hashlib.md5(b).hexdigest()
# the drive list has Temp Flash SD USB0 FTP; the menu starts on SD
OPEN='left up up up up up up down down down down right '     # to FTP
SITE=OPEN+'right '
J=[]
def job(name,words,keys,test,**k): J.append((name,words,keys,test,k))
def games(o,s,d,l): return all(d.get('games/'+n)==h(b) for n,b in (('a b.prg',SRV['games/a b.prg']),('big.d64',SRV['games/big.d64']),('deep/x/y.bin',SRV['games/deep/x/y.bin']),('empty.bin',b''),('a _.prg',b'umlaut'))) and 'Copied to' in o
def down(name,words,**k): job(name,words,SITE+'ret up ret down down ret ret down ret text',games,**k)
for n,w in (('mlsd',[]),('list',['nomlsd']),('dos',['nomlsd','dos']),('epsv',['nopasv']),('wrongip',['wrongip']),('nofeat',['nofeat','nomlsd','nosize']),('early',['early'])): down('down-'+n,w)
def clean(t): return not any(x.endswith('.part') for x in t)
def up(o,s,d,l): return clean(s) and s.get('one.prg')==h(SD['one.prg'])
UP='type:o ret up ret down down down down ret ret type:g ret down ret text '  # one.prg: Copy to..., FTP, Test, into the server's top
for n,w in (('plain',[]),('norename',['norename']),('nosize',['nosize','nomlsd'])): job('up-'+n,w,UP,up)
DIR='type:d ret up ret down down down down ret ret down down ret ret text '     # dir -> up/
job('up-tree',[],DIR,lambda o,s,d,l: s.get('up/dir/a.prg')==h(SD['dir/a.prg']) and s.get('up/dir/sub/b.d64')==h(SD['dir/sub/b.d64']) and clean(s))
OLD=dict(SRV); OLD['up/dir/keep.txt']=b'old'
job('up-tree-keep',[],DIR+'ret text',lambda o,s,d,l: s.get('up/dir/keep.txt')==h(b'old') and s.get('up/dir/a.prg')==h(SD['dir/a.prg']),srv=OLD)
job('up-tree-replace',[],DIR+'right ret text',lambda o,s,d,l: s.get('up/dir/keep.txt')==h(b'new') and s.get('up/dir/a.prg')==h(SD['dir/a.prg']) and clean(s),srv=OLD)
job('up-tree-norename',['norename'],DIR+'right ret text',lambda o,s,d,l: s.get('up/dir/keep.txt')==h(b'new') and clean(s),srv=OLD)
ONE=dict(SRV); ONE['one.prg']=b'old one'
job('up-ask-no',[],UP+'ret text',lambda o,s,d,l: s.get('one.prg')==h(b'old one'),srv=ONE)
job('up-ask-yes',[],UP+'right ret text',up,srv=ONE)
for n,w in (('full',['full']),('cutup',['cutup']),('short',['short'])): job('up-'+n,w,UP+'right ret text',lambda o,s,d,l: s.get('one.prg')==h(b'old one') and clean(s) and 'WHY' in o,srv=ONE)
job('up-stop',['slow'],UP+'right ret text',lambda o,s,d,l: s.get('one.prg')==h(b'old one') and clean(s) and 'Stopped' in o,srv=ONE,env={'STOPAT':'30000'})
job('down-cut',['cutdown'],SITE+'ret up ret down down ret ret down ret text',lambda o,s,d,l: clean(d) and 'WHY' in o and 'aborted' in o)
job('down-stop',['slow'],SITE+'ret up ret down down ret ret down ret text',lambda o,s,d,l: clean(d) and 'Stopped' in o,env={'STOPAT':'60000'})
job('down-diskfull',[],SITE+'ret up ret down down ret ret down ret text',lambda o,s,d,l: clean(d) and 'drive is full' in o,env={'DISKFULL':'100000'})
job('run',[],SITE+'right down type:a ret ret text',lambda o,s,d,l: 'ACTION run Temp:/ftp/a b.prg' in o and d.get('ftp/a b.prg')==h(SRV['games/a b.prg']))
job('denied',[],SITE+'type:s ret ret text',lambda o,s,d,l: 'Permission denied' in o and 'ACTION run' not in o)
job('view',[],SITE+'type:r ret ret text',lambda o,s,d,l: '|Hello' in o)
job('locked',[],SITE+'down right text ret text',lambda o,s,d,l: 'Permission denied' in o and 'games' in o.split('text')[-1])
job('delete-tree',[],SITE+'ins right ret text',lambda o,s,d,l: not any(x.startswith('games') for x in s) and 'readme.txt' in s and 'up/keep.txt' in s)
job('delete-file',[],SITE+'type:r ins ret text',lambda o,s,d,l: 'readme.txt' not in s and len(s)==len(tree_srv)-1)
job('rename',[],SITE+'type:r ret up up up ret type:x ret text',lambda o,s,d,l: s.get('readmex.txt')==h(b'Hello\n') and 'readme.txt' not in s)
job('idle',['idle'],SITE+'right left text',lambda o,s,d,l: 'readme.txt' in o)
job('login',[],SITE+'text',lambda o,s,d,l: 'Login incorrect' in o and '< Add a Server >' in o,site={'password':'wrong'})
job('anonymous',[],SITE+'text',lambda o,s,d,l: 'readme.txt' in o,site={'user':'','password':''})
job('noserver',[],SITE+'text',lambda o,s,d,l: 'No connection' in o,site={'port':2999})
job('noname',[],SITE+'text',lambda o,s,d,l: 'not known' in o,site={'host':'no.such.host.invalid'})
job('path',[],SITE+'text',lambda o,s,d,l: 'big.d64' in o,site={'path':'games'})
job('path-abs',[],SITE+'text',lambda o,s,d,l: 'big.d64' in o,site={'path':'/games/'})
job('links',['links'],SITE+'text',lambda o,s,d,l: 'link to file' in o and 'link to games                 DIR' in o)
job('links-delete',['links'],SITE+'down ins right ret text',lambda o,s,d,l: 'games/big.d64' in s and 'ACTION delete' in o)
MANY=dict(('n%03d.prg'%i,b'x') for i in range(600)); MANY['L'*90+'.prg']=b'x'
job('many',[],SITE+'text',lambda o,s,d,l: 'more than this' in o,srv=MANY)
job('add',[],OPEN+'ret down ret type:10.0.0.7:2121/pub ret down ret type:me ret ret type:pw ret down ret text',lambda o,s,d,l: '"host": "10.0.0.7", "port": 2121' in open(d_('add'),'r').read(),site=None)
def d_(n): return os.path.join(work,n,'sd/flash/config/ftp.json')
fill(work+'/t',SRV); tree_srv=tree(work+'/t'); shutil.rmtree(work+'/t')
only=sys.argv[4:]
with cf.ThreadPoolExecutor(8) as ex:
    fs=[(j,ex.submit(run,j[0],j[1],j[2],**j[4])) for j in J if not only or j[0] in only]
    for j,f in fs:
        o,s,d,l=f.result()
        try: ok=j[3](o,s,d,l) and 'CRASH' not in o and 'HANG' not in o
        except Exception as e: ok=False; o+='\n%r'%e
        check(j[0],ok,'see '+j[0]+'/out')
print('all right' if not bad else '%d BAD'%bad); sys.exit(bad!=0)
