#!/usr/bin/env python3
"""The RAD's FTP server against Python's ftplib and by hand.
ftpd_test.py FTPD_TEST_EXE CURL   a server on this PC
ftpd_test.py HOST[:PORT] PASSWORD   a RAD: only in /Temp/ftpdtest"""
import sys,os,ftplib,io,socket,subprocess,tempfile,time,random,threading,shutil
r=random.Random(1); bad=0; pc=os.path.exists(sys.argv[1]); sys.argv[1]=os.path.abspath(sys.argv[1]) if pc else sys.argv[1]; PW='pass word'
def check(n,ok,what=''):
    global bad; print(('ok   ' if ok else 'BAD  ')+n+('' if ok else '  %r'%(what,)),flush=True); bad+=not ok
if pc:
    root=tempfile.mkdtemp(); [os.makedirs(root+'/'+d) for d in ('SD/flash/config','Temp','USB0')]
    open(root+'/SD/secret.txt','w').write('x'); open(root+'/SD/a.prg','wb').write(b'\1\x08')
    H,P='127.0.0.1',2521; srv=subprocess.Popen([sys.argv[1],root,str(P),PW],stdout=open(root+'/log','w')); time.sleep(.6)
else: H,_,P=sys.argv[1].partition(':'); P=int(P or 21); PW=sys.argv[2]
def login(pasv=True,pw=None):
    f=ftplib.FTP(timeout=15); f.encoding='utf-8'; f.connect(H,P); f.login('me',PW if pw is None else pw); f.set_pasv(pasv); return f
def err(fn,code=''):
    try: x=fn(); return 'no error: %s'%x
    except ftplib.all_errors as e: return True if str(e).startswith(code) else str(e)
def got(f,n,rest=None): b=io.BytesIO(); f.retrbinary('RETR '+n,b.write,rest=rest); return b.getvalue()
def main():
    f=login(); names=f.nlst('/'); check('drives','SD' in names and 'Temp' in names,names)
    if PW: check('wrong password',err(lambda:login(pw='no'),'530') is True)
    T='/Temp/ftpdtest'
    def wipe(d):
        try: L=list(f.mlsd(d))
        except ftplib.all_errors: return
        for n,x in L: wipe(d+'/'+n) if x['type']=='dir' else f.delete(d+'/'+n)
        f.rmd(d)
    wipe(T); f.mkd(T); f.cwd(T); check('pwd',f.pwd()==T,f.pwd())
    big=r.randbytes(3000001)
    for n,b in (('big.bin',big),('empty.bin',b''),('one',b'x'),('with space & "q.txt',b'q'*16384),('\u00e4\u00d6\u00e9.prg',b'umlaut'),('ck.bin',big[:32768])):
        if '"' in n: n=n.replace('"','')
        t=time.time(); f.storbinary('STOR '+n,io.BytesIO(b)); u=time.time()-t; t=time.time(); g=got(f,n); d=time.time()-t
        check('up and down '+ascii(n)+(' %.1f / %.1f MB/s'%(len(b)/1e6/u,len(b)/1e6/d) if len(b)>1e6 else ''),g==b,len(g))
    check('size',f.size('big.bin')==len(big)); L=dict(f.mlsd()); check('mlsd',L['big.bin']['size']==str(len(big)) and '\u00e4\u00d6\u00e9.prg' in L and len(L)==6,list(L))
    if not pc:
        x=L['big.bin']['modify']; import calendar
        dt=abs(calendar.timegm(time.strptime(x,'%Y%m%d%H%M%S'))-time.time()); check('time of a new file (UTC)',dt<200,x)
    o=[]; f.retrlines('LIST -la',o.append); check('list',len(o)==6 and any(l.startswith('-rw') and l.endswith(' big.bin') and ' 3000001 ' in l for l in o),o)
    o=[]; f.retrlines('LIST',o.append); check('list again',len(o)==6)
    check('wildcard',sorted(f.nlst('*.bin'))==['big.bin','ck.bin','empty.bin'],f.nlst('*.bin'))
    check('one file',f.nlst('one')==['one'])
    check('go on down',got(f,'big.bin',2999000)==big[2999000:]); check('go on at the end',got(f,'big.bin',len(big))==b'')
    f.storbinary('STOR part.bin',io.BytesIO(big[:50000])); f.storbinary('STOR part.bin',io.BytesIO(big[40000:]),rest=40000); check('go on up',got(f,'part.bin')==big)
    f.storbinary('STOR part.bin',io.BytesIO(big[:50000])); f.storbinary('APPE part.bin',io.BytesIO(big[50000:])); check('append',got(f,'part.bin')==big)
    f.storbinary('STOR part.bin',io.BytesIO(b'new')); check('replace',got(f,'part.bin')==b'new')
    a=login(False); a.cwd(T); a.storbinary('STOR act.bin',io.BytesIO(big)); check('active mode',got(a,'act.bin')==big and len(list(a.mlsd()))==8)
    check('active mode to others',err(lambda:a.sendcmd('PORT 10,1,2,3,40,5'),'501') is True); a.quit()
    f.mkd('sub'); f.cwd('sub'); f.storbinary('STOR in.prg',io.BytesIO(b'1')); f.cwd('..'); check('cdup',f.pwd()==T)
    check('rmd not empty',err(lambda:f.rmd('sub'),'550') is True); check('mkd twice',err(lambda:f.mkd('sub'),'550') is True)
    f.rename('sub/in.prg','moved.prg'); f.rmd('sub'); check('move, rmd','moved.prg' in f.nlst() and 'sub' not in f.nlst())
    check('rename over',err(lambda:f.rename('moved.prg','one'),'553') is True); check('rename to a drive',err(lambda:f.rename('moved.prg','/SD/flash/x.prg'),'553') is True)
    f.rename('moved.prg','MOVED.prg'); check('rename case','MOVED.prg' in f.nlst())
    for n in ('nothing','a\\b','c:d','../../../../../etc','x'*300): check('no such '+n[:9],err(lambda:f.size(n),'550') is True)
    check('dele folder',err(lambda:f.delete(T),'550') is True); check('rmd drive',err(lambda:f.rmd('/Temp'),'550') is True)
    check('own files: write',err(lambda:f.storbinary('STOR /SD/ftpdtest.txt',io.BytesIO(b'')),'550') is True)
    if pc: check('own files: read',err(lambda:got(f,'/SD/secret.txt'),'550') is True)
    else:
        top=f.nlst('/SD'); check('own files are not shown',not [n for n in top if n.lower() in ('config.txt','rad-kawari.cfg','network-key.txt')],top)
        for n in ('rad-kawari.cfg','network-key.txt','RAD-KA~1.CFG','NETWOR~1.TXT','config.txt','flash/config/ftp.json','flash/config/ftp.json.','flash/config/FTP~1.JSO','flash/../rad-kawari.cfg'):
            check('own file '+n,err(lambda:got(f,'/SD/'+n),'550') is True)
    # at the same time
    res=[]
    def work(i):
        try:
            g=login(); g.cwd(T); b=big[i*1000:i*1000+900000]; g.storbinary('STOR p%d'%i,io.BytesIO(b)); res.append(got(g,'p%d'%i)==b); g.quit()
        except Exception as e: res.append(repr(e))
    th=[threading.Thread(target=work,args=(i,)) for i in range(4)]; [x.start() for x in th]; [x.join() for x in th]; check('four at once',res==[True]*4,res)
    # stopped, broken
    c=f.transfercmd('RETR big.bin'); c.recv(1000); c.close(); x=err(f.voidresp); check('download given up',x is True or '226' in str(x),x); check('and on',f.pwd()==T)
    c=f.transfercmd('RETR big.bin'); f.putline('ABOR'); z=0
    while 1:
        d=c.recv(65536); z+=len(d)
        if not d: break
    c.close(); x=f.getmultiline(); y=f.getmultiline(); check('abor',(x[:3],y[:3]) in (('426','226'),('226','226')) ,(x,y,z)); check('and on 2',f.pwd()==T)
    g=login(); g.cwd(T); c=g.transfercmd('STOR one'); c.sendall(b'y'*20000); time.sleep(.3); check('in use',err(lambda:f.delete('one'),'450') is True)
    g.sock.close(); g.file.close(); time.sleep(.7); c.close(); time.sleep(.3); check('broken upload leaves the old file',got(f,'one')==b'x' and 'one.part' not in f.nlst(),f.nlst())
    # by hand: pieces, two commands at once, what Telnet adds, a long line, nobody comes for the data
    s=socket.create_connection((H,P),10); q=s.makefile('rb'); q.readline()
    for ch in b'USER x\r\n': s.sendall(bytes([ch]))
    s.sendall(b'PASS '+PW.encode()+b'\r\nPWD\r\nNOOP\r\n\xff\xf4\xff\xf2ABOR\r\n'+b'Z'*5000+b'\r\nSYST\r\nLIST\r\nEPSV\r\nMLST /Temp\r\n'); a=[q.readline()[:3] for _ in range(12)]
    check('by hand',a[:9]==[b'331',b'230',b'257',b'200',b'226',b'500',b'215',b'425',b'229'] and a[9]==b'250' and a[11]==b'250',a); s.close()
    # more than there is room for
    m=[]
    for i in range(9):
        try: m.append(socket.create_connection((H,P),3))
        except OSError: break
    [x.close() for x in m]; time.sleep(1.5); g=login(); check('after many connections',g.pwd()=='/'); g.quit()
    wipe(T); check('clean','ftpdtest' not in f.nlst('/Temp')); f.quit()
    if pc:
        time.sleep(.5); check('all files closed',open(root+'/log').read().split()[-1]=='0',open(root+'/log').read())
        cu=[sys.argv[2],'-s','-S','--max-time','15','-u','me:'+PW,'ftp://%s:%d/Temp/'%(H,P)]; fn=root+'/x y.bin'; open(fn,'wb').write(big)
        for o in ([],['--disable-epsv'],['--ftp-port','-']):
            a=subprocess.run(cu[:-1]+o+['-T',fn,cu[-1]],capture_output=True); b=subprocess.run(cu[:-1]+o+[cu[-1]+'x%20y.bin'],capture_output=True); l=subprocess.run(cu+o,capture_output=True); check('curl '+' '.join(o),b.stdout==big and b'x y.bin' in l.stdout,(a.stderr,b.stderr,l.stderr))
try: main()
finally:
    if pc: srv.kill(); srv.wait(); shutil.rmtree(root,ignore_errors=True)
print('all right' if not bad else '%d BAD'%bad); sys.exit(bad!=0)
