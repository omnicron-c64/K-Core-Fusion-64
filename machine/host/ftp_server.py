#!/usr/bin/env python3
"""A small FTP server to test the menu's FTP client with, with the faults of
real ones. ftp_server.py FOLDER PORT [BIND] [WORDS...]
user test, password secret (or anonymous).
  nomlsd   only LIST            dos      LIST as DOS's dir
  nopasv   only EPSV            wrongip  PASV tells an address that is not ours
  norename no RNFR              nosize   no SIZE
  nofeat   no FEAT              idle     closes after 1 s without a command
  cutdown  downloads break off  cutup    uploads break off
  full     uploads: disk full   short    stores only a part of an upload
  early    final reply before the data is all sent
  slow     about 200 KB/s       deny     no logins"""
import sys,os,socket,threading,time
root=os.path.abspath(sys.argv[1]); port=int(sys.argv[2]); rest=sys.argv[3:]
bind=rest.pop(0) if rest and rest[0][:1].isdigit() else '127.0.0.1'
W=set(rest)
LINKS={'link to games':'/games','link to file':'/readme.txt'} if 'links' in W else {}
def session(c):
    cwd='/'; user=''; ok=False; data=None; frm=None
    def say(t): c.sendall(t.encode('utf-8')+b'\r\n')
    def real(p):
        v=p if p.startswith('/') else cwd.rstrip('/')+'/'+p
        v=LINKS.get(v.strip('/'),v)
        parts=[]
        for x in v.split('/'):
            if x=='..': parts=parts[:-1]
            elif x not in ('','.'): parts.append(x)
        return os.path.join(root,*parts),'/'+'/'.join(parts)
    def conn():
        nonlocal data
        s,_=data.accept(); data.close(); data=None; return s
    f=c.makefile('rb')
    if 'idle' in W: c.settimeout(1)
    say('220-Welcome\r\n220 to the test server')
    try:
        while True:
            l=f.readline()
            if not l: return
            l=l.decode('utf-8','replace').rstrip('\r\n'); v,_,a=l.partition(' '); v=v.upper()
            print('<',v,'***' if v=='PASS' else a,flush=True)
            if v=='USER': user=a; say('331 Password please')
            elif v=='PASS':
                ok=(user=='anonymous' or (user,a)==('test','secret')) and 'deny' not in W
                say('230-Hello\r\n230-This\r\n 230 is not the end\r\n230 Logged in' if ok else '530 Login incorrect.')
            elif v=='QUIT': say('221 Bye'); return
            elif not ok: say('530 Please log in')
            elif v=='FEAT' and 'nofeat' not in W: say('211-Features:'+('' if 'nomlsd' in W else '\r\n MLST type*;size*;modify*;')+('' if 'nosize' in W else '\r\n SIZE')+'\r\n UTF8\r\n211 End')
            elif v in ('TYPE','NOOP'): say('200 ok')
            elif v=='OPTS': say('200 ok' if 'nofeat' not in W else '501 what?')
            elif v=='PWD': say('257 "%s" is where you are'%cwd.replace('"','""'))
            elif v=='CWD':
                p,q=real(a)
                if os.path.basename(p)=='locked': say('550 Permission denied.')
                elif os.path.isdir(p): cwd=q; say('250 ok')
                else: say('550 No such folder')
            elif v in ('PASV','EPSV'):
                if v=='PASV' and 'nopasv' in W: say('502 no'); continue
                if data: data.close()
                data=socket.socket(); data.bind((bind,0)); data.listen(1); n=data.getsockname()[1]
                ip='10.255.255.1' if 'wrongip' in W else bind
                say('227 Entering Passive Mode (%s,%d,%d).'%(ip.replace('.',','),n>>8,n&255) if v=='PASV' else '229 Extended (|||%d|)'%n)
            elif v in ('LIST','MLSD'):
                if v=='MLSD' and ('nomlsd' in W): say('500 unknown'); continue
                p,_=real('.'); names=sorted(os.listdir(p)); o=[]
                if v=='MLSD': o+=['type=cdir;modify=20260101000000; .','type=pdir; ..']
                elif 'dos' not in W: o+=['total 5','drwxr-xr-x 2 u g 0 Jan  1  2020 .']
                for x in names:
                    q=os.path.join(p,x); d=os.path.isdir(q); s=os.path.getsize(q)
                    if v=='MLSD': o.append('%smodify=20260101000000; %s'%('type=dir;' if d else 'type=file;size=%d;'%s,x))
                    elif 'dos' in W: o.append('02-14-26  03:22PM  %s %s'%('     <DIR>         ' if d else '%19d'%s,x))
                    else: o.append('%srw-r--r--   1 owner    group  %10d Jan %2d 12:30 %s'%('d' if d else '-',s,5,x))
                if cwd=='/': o+=[('type=OS.unix=slink:%s; %s' if v=='MLSD' else 'lrwxrwxrwx 1 u g 5 Jan 1 2020 %.0s%s -> x')%(t,n) for n,t in LINKS.items()]
                say('150 here it comes'); s=conn(); s.sendall(('\r\n'.join(o)+'\r\n').encode('utf-8') if o else b''); s.close(); say('226 done')
            elif v=='RETR':
                p,_=real(a)
                if not os.path.isfile(p) or 'secret' in a: say('550 %s: Permission denied'%a); data.close(); data=None; continue
                b=open(p,'rb').read(); say('150 sending'); s=conn()
                if 'early' in W: say('226 done')
                if 'cutdown' in W: s.sendall(b[:len(b)//2]); s.close(); say('426 Connection closed; transfer aborted.'); continue
                try:
                    for i in range(0,len(b),20000):
                        s.sendall(b[i:i+20000])
                        if 'slow' in W: time.sleep(.1)
                    s.close()
                    if 'early' not in W: say('226 done')
                except OSError: say('426 aborted')
            elif v=='STOR':
                p,_=real(a)
                if 'full' in W: say('452 Not enough space.'); data.close(); data=None; continue
                say('150 go on'); s=conn(); n=0
                with open(p,'wb') as o:
                    while True:
                        d=s.recv(65536)
                        if not d: break
                        n+=len(d); o.write(d[:len(d)//2] if 'short' in W else d)
                        if 'slow' in W: time.sleep(.1)
                        if 'cutup' in W and n>50000: break
                s.close()
                if 'cutup' in W: c.close(); return
                say('226 stored')
            elif v=='SIZE' and 'nosize' not in W: p,_=real(a); say('213 %d'%os.path.getsize(p) if os.path.isfile(p) else '550 no')
            elif v=='DELE':
                p,_=real(a)
                if os.path.isfile(p): os.remove(p); say('250 deleted')
                else: say('550 no such file')
            elif v in ('MKD','RMD'):
                p,q=real(a)
                try: (os.mkdir if v=='MKD' else os.rmdir)(p); say('257 "%s"'%q if v=='MKD' else '250 ok')
                except OSError as e: say('550 '+(e.strerror or 'no'))
            elif v=='RNFR' and 'norename' not in W: frm,_=real(a); say('350 and to?' if os.path.exists(frm) else '550 no such file')
            elif v=='RNTO' and frm:
                p,_=real(a)
                try: os.replace(frm,p); say('250 renamed')
                except OSError as e: say('553 '+(e.strerror or 'no'))
            else: say('502 Command not implemented')
    except (OSError,socket.timeout) as e: print('! ',e,flush=True)
    finally: c.close()
s=socket.socket(); s.setsockopt(socket.SOL_SOCKET,socket.SO_REUSEADDR,1); s.bind((bind,port)); s.listen(8); print('ready',flush=True)
while True: c,_=s.accept(); threading.Thread(target=session,args=(c,),daemon=True).start()
